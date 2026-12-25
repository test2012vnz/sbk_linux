"""Installed P3 production Runtime, CURVE/ZAP, Manager and authenticated HTTPS."""
import json
import os
from pathlib import Path
import signal
import ssl
import stat
import subprocess
import sys
import tempfile
import time
from urllib.error import URLError
from urllib.request import urlopen

from https_test import Gateway
from p3_ports_test import TOKEN_PATHS, deny_privileges, token

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "p3_bootstrap"))
from production_bootstrap_process import Daemon, command, create, ip, link, reject

API = "/api/v3/hardware/capabilities"


def setup_links():
    assert token(TOKEN_PATHS[0]) != os.environ["P3_OUTSIDE_NETNS"]
    assert {entry["ifname"] for entry in json.loads(ip("-j", "link", "show"))} == {"lo"}
    create(0)
    create(1)


def runtime_inputs(root, source, count, low_memory):
    data = json.loads((source / "tests/fixtures/config/site/lab-2eth.hardware.json").read_text())
    data.update(profile_id="p3-production-vmware", environment="production", rs485_ports=[
        {"id": "serial_optional", "required": False, "device": "/dev/null", "adapter": "linux_termios",
         "direction": {"backend": "kernel_rs485", "rts_active_high": True}},
    ])
    data["ethernet_ports"] = [
        {"id": "eth_primary", "required": True, "match": {"name": "booteth0"}},
        {"id": "eth_secondary", "required": True, "match": {"mac_address": link("booteth1")["address"]}},
    ][:count]
    if count == 2:
        data["ethernet_ports"].append({"id": "eth_optional", "required": False, "match": {"name": "missing42"}})
    hardware, endpoint = root / "hardware.json", root / "runtime-ipc.json"
    hardware.write_text(json.dumps(data))
    endpoint.write_text(json.dumps({
        "schema_version": 1,
        "endpoint_directory": str(root / "rpc"),
        "secret_key_file": str(root / "keys/server.secret"),
        "manager_public_key_file": str(root / "keys/allowed.public"),
        "resource_profile": "low_memory_256_mib" if low_memory else "standard",
    }))
    return hardware, endpoint


def wait_for(gateway, cookie, expected, timeout=8):
    began = time.monotonic()
    while time.monotonic() - began < timeout:
        status, headers, doc = gateway.request(API, cookie=cookie)
        assert headers["cache-control"] == "no-store" and doc["schema_version"] == 3
        if expected(status, doc):
            return doc["snapshot"], time.monotonic() - began
        time.sleep(0.51)
    raise AssertionError((status, doc))


def ports(snapshot):
    return {port["id"]: port for port in snapshot["ports"]}


def peer(lab, root, mode, name="allowed", pin="server", operation="snapshot"):
    result = subprocess.run(command(lab, mode, root / "rpc", root / "keys", name, operation, 350, pin),
                            capture_output=True, text=True, timeout=4)
    return json.loads(result.stdout)


def test_case(manager, runtime, lab, source, count, low_memory):
    with tempfile.TemporaryDirectory(prefix="p3p-") as directory:
        root = Path(directory)
        gateway = Gateway(root, manager, lab, source, "", low_memory=low_memory, ttl=70, idle=35,
                          host="127.0.0.1", start_runtime=False, production_ports=True,
                          shared_endpoint=low_memory, unprivileged=deny_privileges)
        try:
            assert gateway.request(API)[0] == 401
            cookie = gateway.login()
            assert gateway.request(API, cookie=gateway.login("denied"))[0] == 403
            assert gateway.request("/api/v2/hardware/capabilities", cookie=cookie)[2]["error"]["code"] == "source_unavailable"
            assert gateway.request(API, cookie=cookie)[0] == 503
            try:
                urlopen(gateway.origin + "/web.html", context=ssl.create_default_context(), timeout=3)
            except URLError as error:
                assert isinstance(error.reason, ssl.SSLCertVerificationError)
            else:
                raise AssertionError("Untrusted CA was accepted")
            hardware, endpoint = runtime_inputs(root, source, count, low_memory)
            with Daemon(runtime, hardware, "--ipc-config", endpoint) as daemon:
                ready = daemon.ready()
                snap, _ = wait_for(gateway, cookie, lambda status, _: status == 200)
                assert snap["source"] == "production_runtime"
                assert snap["identity"]["runtime_epoch"] == ready["runtime_epoch"]
                assert list(snap["provenance"].values()) == [False, False, False]
                rows = ports(snap)
                assert len(rows) == (2 if count == 1 else 4)
                assert rows["eth_primary"]["carrier"] == "up" and rows["eth_primary"]["identity_verified"]
                assert rows["serial_optional"]["status_reason"] == "adapter_not_supported"
                assert rows["serial_optional"]["admin_up"] is None
                assert "node_present" not in rows["serial_optional"]
                assert "/dev/" not in json.dumps(snap) and link("booteth0")["address"] not in json.dumps(snap)
                assert (root / "rpc/query.sock").is_socket() and not (root / "rpc/status.sock").exists()
                assert stat.S_IMODE((root / "rpc/query.sock").stat().st_mode) == (0o660 if low_memory else 0o600)
                if count == 1:
                    accepted = peer(lab, root, "query-production")
                    assert accepted["minor"] == 3 and accepted["production_ports"] is True
                    for mode in ("query", "query-linux"):
                        assert peer(lab, root, mode)["error"] == "unsupported_feature"
                    for principal, pin in (("unknown", "server"), ("allowed", "wrong-server")):
                        assert "failure" in peer(lab, root, "query-production", principal, pin)
                    assert peer(lab, root, "query-production", operation="service-status")["error"] == "unsupported_feature"
                else:
                    assert rows["eth_secondary"]["carrier"] == "up"
                    assert rows["eth_optional"]["status_reason"] == "resource_not_found"
                    ip("link", "set", "bootpeer0", "down")
                    down, elapsed = wait_for(gateway, cookie, lambda status, payload: status == 200 and
                        ports(payload["snapshot"])["eth_primary"]["carrier"] == "down", 3)
                    assert ports(down)["eth_primary"]["admin_up"] and ports(down)["eth_primary"]["identity_verified"]
                    assert ports(down)["eth_secondary"]["carrier"] == "up"
                    assert down["identity"] == snap["identity"]
                    print(f"production carrier at HTTPS {elapsed:.3f} s", flush=True)
                    ip("link", "set", "bootpeer0", "up")
                    wait_for(gateway, cookie, lambda status, _: status == 200)
                    original = link("booteth0")
                    ip("link", "del", "booteth0")
                    create(0, original["ifindex"], original["address"])
                    daemon.stop(sig=None, reason="worker_failed")
                if count == 1:
                    daemon.stop()
            assert not (root / "rpc/query.sock").exists()
            wait_for(gateway, cookie, lambda status, _: status == 503, 2)
            with Daemon(runtime, hardware, "--ipc-config", endpoint) as daemon:
                daemon.ready()
                recovered, elapsed = wait_for(gateway, cookie, lambda status, payload: status == 200 and
                    payload["snapshot"]["identity"]["runtime_epoch"] != snap["identity"]["runtime_epoch"])
                assert recovered["identity"]["profile_hash"] == snap["identity"]["profile_hash"]
                if low_memory:
                    # Suspending all Runtime threads also stops required
                    # heartbeat. Establish loss and expiry without assuming
                    # recovery within a process that missed its heartbeat.
                    daemon.process.send_signal(signal.SIGSTOP)
                    try:
                        time.sleep(1.05)
                        wait_for(gateway, cookie, lambda status, _: status == 503, 1.3)
                    finally:
                        daemon.process.kill()
                        daemon.process.wait(timeout=3)
                else:
                    daemon.stop()
                print(f"production HTTPS {count} Ethernet low_memory={low_memory} recovery_s={elapsed:.3f}", flush=True)
            serialized = endpoint.read_text()
            endpoint.write_text(serialized.replace("{", '{"schema_version":1,', 1))
            reject(runtime, "--hardware-config", hardware, "--ipc-config", endpoint, reason="startup_input_rejected")
        finally:
            gateway.close()


def main(manager, runtime, lab, source):
    setup_links()
    ip("link", "set", "lo", "up")
    test_case(manager, runtime, lab, source, 1, False)
    test_case(manager, runtime, lab, source, 2, True)


if __name__ == "__main__":
    os.umask(0o077)
    main(*map(Path, sys.argv[1:]))
