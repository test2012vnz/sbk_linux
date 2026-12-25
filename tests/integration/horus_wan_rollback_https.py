"""Check rollback from an isolated LAN after confirmed Horus boot and WAN startup."""

import argparse
import hashlib
import http.client
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import socket
import ssl
import time


WAN = "/api/v2/network/wan"
NETWORK = "/api/v2/network"
SESSION = "/api/v1/auth/session"


class LanClient:
    def __init__(self, address, ca):
        self.address = str(address)
        self.origin = f"https://{self.address}"
        self.context = ssl.create_default_context(cafile=ca)
        self.cookie = ""
        self.next_request = 0.0
        self.reauthentications = 0

    def request(self, path, method="GET", body=None, **headers):
        connection = http.client.HTTPSConnection(self.address, 443, timeout=3, context=self.context)
        if self.cookie:
            time.sleep(max(0.0, self.next_request - time.monotonic()))
            self.next_request = time.monotonic() + 0.55
            headers["Cookie"] = self.cookie
        if method == "POST":
            headers.update(Origin=self.origin)
            headers["Content-Type"] = "application/json"
            body = json.dumps(body)
        # The bench rootfs omits Unicode data. The argument is a parsed IPv4 literal.
        packed_host = self.address.encode("ascii")
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as stream:
            stream.settimeout(3)
            stream.connect((packed_host, 443))
            with self.context.wrap_socket(stream, server_hostname=packed_host) as tls:
                connection.sock = tls
                try:
                    connection.request(method, path, body, headers)
                    reply = connection.getresponse()
                    document = reply.read(64 * 1024)
                    return reply.status, {key.lower(): value for key, value in reply.getheaders()}, json.loads(document)
                finally:
                    connection.close()

    def login(self, credentials):
        self.cookie = ""
        status, headers, _ = self.request(SESSION, "POST", credentials)
        if status != 200:
            raise AssertionError(f"Horus login failed: HTTP {status}")
        self.cookie = headers["set-cookie"].split(";", 1)[0]

    def ready(self, path, accept, seconds, *, credentials=None):
        deadline = time.monotonic() + seconds
        latest = None
        while time.monotonic() < deadline:
            try:
                latest = self.request(path)
                if accept(*latest):
                    return latest
                if latest[0] == 401 and credentials is not None and self.reauthentications < 2:
                    self.login(credentials)
                    self.reauthentications += 1
                    print(json.dumps({"event": "horus_wan_https_reauthenticated"}), flush=True)
            except (OSError, http.client.RemoteDisconnected) as error:
                if isinstance(error, ssl.SSLCertVerificationError):
                    raise
                latest = type(error).__name__
            time.sleep(0.55)
        raise AssertionError(f"{path} did not reach the expected state: {latest}")


def identity(pid):
    value = Path(f"/proc/{pid}/ns/net").stat()
    return value.st_dev, value.st_ino


def measure(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def network_digest(binding):
    generation = json.loads(binding.read_bytes())["active"]["generation_id"]
    if not re.fullmatch("[0-9a-f]{32}", generation):
        raise ValueError("Unexpected binding generation")
    return measure(binding.parent.parent / "generations" / generation / "network.json")


def check(args):
    if os.geteuid() != 0 or identity("self") == identity(1):
        raise ValueError("The WAN fault test must use a disposable LAN client namespace")
    if args.active.samefile(args.fallback):
        raise ValueError("Expected independent active and fallback branch stores")
    selected_before = measure(args.active)
    fallback_before = measure(args.fallback)
    selected_network = network_digest(args.active)
    fallback_network = network_digest(args.fallback)
    client = LanClient(args.address, args.ca)
    client.ready(WAN, lambda code, _, body: code == 401, 10)
    secret = json.loads(args.admin_login.read_bytes())
    client.login(secret)
    _, headers, baseline = client.ready(WAN, lambda code, _, body: code == 200 and body.get("ipv4", {}).get("mode") == "static", 15)
    _, _, network_before = client.ready(NETWORK,
        lambda code, _, body: code == 200 and body["snapshot"]["observed_ipv4"]["state"] == "current", 10)
    revision = int(baseline["revision"])
    operation = secrets.token_hex(16)
    status, _, queued = client.request(WAN, "POST", {"port_id": args.wan_port, "ipv4": {"mode": "dhcp"}},
                                       **{"If-Match": headers["etag"], "Idempotency-Key": operation})
    if status != 202:
        raise AssertionError(f"WAN request was not queued: HTTP {status} {queued}")
    print(json.dumps({"event": "horus_wan_dhcp_queued", "operation": operation, "revision": revision,
        "active_network_sha256": selected_network, "fallback_binding_sha256": fallback_before,
        "fallback_network_sha256": fallback_network}), flush=True)

    def rolled_back(code, _, body):
        if code != 200:
            return False
        if body.get("state") in ("confirmed", "recovery_required", "rejected", "failed"):
            raise AssertionError(f"Unexpected DHCP operation state: {body}")
        return body.get("state") == "rolled_back"

    # A managed Web restart clears its login session. Query the existing WAN operation under a fresh login.
    _, _, finished = client.ready(f"{WAN}/operations/{operation}", rolled_back, 60, credentials=secret)
    assert (finished["candidate_revision"], finished["restored_revision"]) == (str(revision + 1), str(revision + 2)), finished
    _, _, restored = client.ready(WAN, lambda code, _, body: code == 200 and body.get("revision") == str(revision + 2),
                                  12, credentials=secret)
    assert restored["ipv4"] == baseline["ipv4"], restored
    _, _, network_after = client.ready(NETWORK, lambda code, _, body: code == 200 and
        body["snapshot"]["revision"] == str(revision + 2) and body["snapshot"]["observed_ipv4"]["state"] == "current",
        12, credentials=secret)
    old_actual = network_before["snapshot"]["observed_ipv4"]
    new_actual = network_after["snapshot"]["observed_ipv4"]
    assert old_actual["ports"] == new_actual["ports"], new_actual
    assert old_actual["dns"]["servers"] == new_actual["dns"]["servers"], new_actual
    assert measure(args.active) != selected_before and measure(args.fallback) == fallback_before
    assert network_digest(args.active) == selected_network and network_digest(args.fallback) == fallback_network
    print(json.dumps({"event": "horus_wan_https_rollback", "revision_before": revision,
        "candidate_revision": revision + 1, "restored_revision": revision + 2,
        "active_binding_sha256": measure(args.active), "fallback_binding_sha256": fallback_before,
        "active_network_sha256": selected_network, "fallback_network_sha256": fallback_network,
        "lan_ca_verified": True, "reauthentications": client.reauthentications}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--address", type=ipaddress.IPv4Address, required=True)
    for field in ("ca", "admin-login", "active", "fallback"):
        parser.add_argument("--" + field, type=Path, required=True)
    parser.add_argument("--wan-port", default="eth_wan")
    check(parser.parse_args())
