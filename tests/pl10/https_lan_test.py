"""Exercise PL10 over an isolated LAN with a separate WAN ingress."""

from contextlib import contextmanager
import json
import os
from pathlib import Path
import select
import socket
import ssl
import subprocess
import sys
import tempfile
import time
from urllib.error import URLError
from urllib.request import urlopen

from https_test import Gateway, openssl
from p3_ports_browser import Browser
from p3_production_ports_test import Daemon, ip, ports

LAN = "192.0.2.1"
WAN = "198.51.100.1"
API = "/api/v4/hardware/capabilities"
UID = 23101
DROP = ["setpriv", f"--reuid={UID}", f"--regid={UID}", "--clear-groups",
        "--bounding-set=-all", "--inh-caps=-all", "--ambient-caps=-all", "--no-new-privs"]


def net_id(path="/proc/self/ns/net"):
    info = Path(path).stat()
    return f"{info.st_dev}:{info.st_ino}"


@contextmanager
def network():
    with subprocess.Popen(["unshare", "--net", "sleep", "180"]) as child:
        ns = f"/proc/{child.pid}/ns/net"
        deadline = time.monotonic() + 3
        try:
            while net_id(ns) == net_id():
                assert child.poll() is None and time.monotonic() < deadline
                time.sleep(0.02)
            yield child.pid, ["nsenter", f"--net={ns}", "--"]
        finally:
            child.terminate()
            child.wait(timeout=4)


def run_ip(prefix, *args):
    return subprocess.check_output([*prefix, os.environ.get("P3_IP", "ip"), *args], text=True, timeout=5)


def link_pair(server, address, peer, peer_address, pid, enter, peer_enter=()):
    run_ip(peer_enter, "link", "add", peer, "type", "veth", "peer", "name", server)
    run_ip(peer_enter, "link", "set", server, "netns", str(pid))
    for prefix, name, ip_address in ((enter, server, address), (peer_enter, peer, peer_address)):
        run_ip(prefix, "addr", "add", ip_address + "/24", "dev", name)
        run_ip(prefix, "link", "set", name, "up")


class LanGateway(Gateway):
    def start_web(self):
        pass

    def start(self):
        super().start_web()


class LanDaemon(Daemon):
    def __init__(self, enter, runtime, hardware, endpoint, cwd):
        self.process = subprocess.Popen([*enter, *DROP, runtime, "--hardware-config", hardware,
                                         "--ipc-config", endpoint], cwd=cwd, stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.pending = b""
        self.events = []


def assert_rejected(gateway, replacements, stage="config"):
    gateway.config.write_text(json.dumps(gateway.settings | replacements))
    result = subprocess.run(gateway.manager_command, cwd=gateway.root, capture_output=True, text=True, timeout=5)
    assert result.returncode == 1 and not result.stdout and f"manager_web_failed:{stage}" in result.stderr, result


def check_startup(gateway, root, prefix):
    lan = gateway.settings["lan"]
    for invalid in (
        {"lan": lan | {"address": "0.0.0.0"}, "origin": f"https://0.0.0.0:{gateway.port}"},
        {"lan": lan | {"address": "127.0.0.1"}, "origin": f"https://127.0.0.1:{gateway.port}"},
        {"origin": f"https://localhost:{gateway.port}"},
        {"origin": gateway.origin + "/"},
        {"origin": gateway.origin + "0"},
    ):
        assert_rejected(gateway, invalid)
    for invalid in (
        {"lan": lan | {"interface": "pl10wan"}},
        {"lan": lan | {"interface": "missing42"}},
        {"lan": lan | {"address": "192.0.2.99"}, "origin": f"https://192.0.2.99:{gateway.port}"},
        {"lan": lan | {"address": "192.0.2.255"}, "origin": f"https://192.0.2.255:{gateway.port}"},
    ):
        assert_rejected(gateway, invalid, "lan_address")
    run_ip(prefix, "link", "set", "pl10lan", "down")
    try:
        assert_rejected(gateway, {}, "lan_address")
    finally:
        run_ip(prefix, "link", "set", "pl10lan", "up")
    wrong_ext = root / "wrong-cert.ext"
    wrong_cert = root / "wrong-cert.pem"
    wrong_ext.write_text("subjectAltName=IP:192.0.2.99\nextendedKeyUsage=serverAuth\n")
    openssl("x509", "-req", "-in", root / "tls.csr", "-CA", root / "ca.pem", "-CAkey", root / "ca.key",
            "-CAcreateserial", "-out", wrong_cert, "-days", "1", "-extfile", wrong_ext)
    os.chown(wrong_cert, UID, UID)
    wrong_cert.chmod(0o644)
    assert_rejected(gateway, {"tls_cert_file": str(wrong_cert)}, "tls_input")
    gateway.config.write_text(json.dumps(gateway.settings))
    print("LAN startup rejected invalid IP/interface/origin and wrong IP SAN (11/11)", flush=True)


def check_ingress(gateway, server_enter, wan_enter):
    # Prove the WAN peer can route to the LAN address independently of the HTTPS listener.
    with subprocess.Popen([*server_enter, sys.executable, "-B", "-c", """
import socket, sys
with socket.socket() as server:
    server.bind((sys.argv[1], 0))
    server.listen(1)
    server.settimeout(5)
    print(server.getsockname()[1], flush=True)
    peer, _ = server.accept()
    peer.close()
""", LAN], stdout=subprocess.PIPE, text=True) as control:
        try:
            assert select.select([control.stdout], [], [], 3)[0]
            port = int(control.stdout.readline())
            subprocess.run([*wan_enter, sys.executable, "-B", "-c",
                            "import socket,sys; socket.create_connection((sys.argv[1],int(sys.argv[2])), 1).close()",
                            LAN, str(port)], check=True, timeout=4)
            assert control.wait(timeout=4) == 0
        finally:
            if control.poll() is None:
                control.terminate()
    for target in (WAN, LAN):
        result = subprocess.run([*wan_enter, sys.executable, "-B", "-c", """
import socket, sys
try:
    with socket.create_connection((sys.argv[1], int(sys.argv[2])), timeout=1):
        sys.exit(1)
except (ConnectionRefusedError, TimeoutError):
    sys.exit(0)
""", target, str(gateway.port)], check=False, timeout=4)
        assert result.returncode == 0, target
    try:
        urlopen(gateway.origin + "/web.html", context=ssl.create_default_context(), timeout=3)
    except URLError as error:
        assert isinstance(error.reason, ssl.SSLCertVerificationError)
    else:
        raise AssertionError("untrusted CA accepted")
    print("WAN route to LAN IP proved; HTTPS blocked on WAN IP and routed LAN IP; LAN rejects unknown CA", flush=True)


def wait_for(gateway, cookie, expected, timeout=8):
    began = time.monotonic()
    while time.monotonic() - began < timeout:
        status, headers, data = gateway.request(API, cookie=cookie)
        assert data["schema_version"] == 4 and headers["cache-control"] == "no-store"
        if expected(status, data):
            return data["snapshot"], time.monotonic() - began
        time.sleep(0.51)
    raise AssertionError((status, data))


def online(gateway, runtime, source, prefix, wan_enter, root):
    hardware, endpoint = root / "hardware.json", root / "runtime-ipc.json"
    data = json.loads((source / "tests/fixtures/config/site/lab-2eth.hardware.json").read_text())
    data.update(profile_id="pl10-lan-vmware", environment="production", rs485_ports=[],
                ethernet_ports=[{"id": "eth_primary", "required": True, "match": {"name": "pl10wan"}}])
    hardware.write_text(json.dumps(data))
    endpoint.write_text(json.dumps({
        "schema_version": 2, "endpoint_directory": str(root / "rpc"),
        "secret_key_file": str(root / "keys/server.secret"),
        "manager_public_key_file": str(root / "keys/allowed.public"), "resource_profile": "standard",
    }))
    for path in (hardware, endpoint):
        os.chown(path, UID, UID)
        path.chmod(0o600)
    gateway.start()
    browser = None
    try:
        check_ingress(gateway, prefix, wan_enter)
        assert gateway.request(API)[0] == 401
        assert gateway.request(API, cookie=gateway.login("denied"))[0] == 403
        cookie = gateway.login("operator")
        other_origin = {"Origin": "https://198.51.100.1"}
        session_api = "/api/v1/auth/session"
        assert gateway.request(session_api, "POST", body={"username": "reader", "password": gateway.users["reader"]},
                               headers=other_origin)[0] == 403
        assert gateway.request(session_api, "DELETE", cookie=cookie, headers=other_origin)[0] == 403
        assert gateway.request(API, cookie=cookie)[0] == 503
        with LanDaemon(prefix, runtime, hardware, endpoint, root) as daemon:
            epoch = daemon.ready()["runtime_epoch"]
            initial, _ = wait_for(gateway, cookie, lambda code, _: code == 200)
            assert initial["source"] == "production_uart" and initial["identity"]["runtime_epoch"] == epoch
            assert ports(initial)["eth_primary"]["carrier"] == "up"
            if driver := os.environ.get("P3_GECKODRIVER_URL"):
                browser = Browser(driver, root, root / "ca.pem", Path(os.environ["P3_CERTUTIL"]), ip_address=LAN)
                browser.call(browser.session + "/url", {"url": gateway.origin + "/web.html#gw-ports-horus"})
                browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')")
                browser.login("reader", gateway.users["reader"])
                browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')")
            run_ip(wan_enter, "link", "set", "pl10remote", "down")
            down, _ = wait_for(gateway, cookie, lambda code, doc: code == 200 and
                               ports(doc["snapshot"])["eth_primary"]["carrier"] == "down", 3)
            assert ports(down)["eth_primary"]["admin_up"]
            if browser:
                browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Quản trị bật · Carrier mất link')")
            daemon.stop()
        wait_for(gateway, cookie, lambda code, _: code == 503, 3)
        if browser:
            browser.wait("return !document.querySelector('#gwBody')?.textContent.includes('eth_primary')")
        with LanDaemon(prefix, runtime, hardware, endpoint, root) as daemon:
            new_epoch = daemon.ready()["runtime_epoch"]
            assert new_epoch != epoch
            _, elapsed = wait_for(gateway, cookie, lambda code, doc: code == 200 and
                                  doc["snapshot"]["identity"]["runtime_epoch"] == new_epoch)
            if browser:
                browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')")
            daemon.stop()
        print(f"LAN TLS 401/403/200; wrong Origin denied for login/logout; carrier and 503 -> new epoch verified, recovery_s={elapsed:.3f}",
              flush=True)
    finally:
        if browser:
            browser.close()
        gateway.close()


def interface_names():
    return {entry["ifname"] for entry in json.loads(ip("-j", "link", "show"))}


def main(manager, runtime, lab, source):
    outside = os.environ.get("PL10_LAN_OUTSIDE_NETNS")
    if os.geteuid() != 0 or not outside:
        return 77
    assert outside != net_id()
    assert interface_names() == {"lo"}
    with tempfile.TemporaryDirectory(prefix="pl10-lan-") as temporary, network() as (server_pid, enter), network() as (_, wan):
        root = Path(temporary)
        link_pair("pl10lan", LAN, "pl10client", "192.0.2.2", server_pid, enter)
        try:
            link_pair("pl10wan", WAN, "pl10remote", "198.51.100.2", server_pid, enter, wan)
            run_ip(wan, "route", "add", LAN + "/32", "via", WAN, "dev", "pl10remote")
            run_ip(enter, "link", "set", "lo", "up")
            gateway = LanGateway(root, manager, lab, source, "", ttl=90, idle=60, host=LAN, lan_interface="pl10lan",
                                 start_runtime=False, production_uart=True)
            for path in [root, *root.rglob("*")]:
                os.chown(path, UID, UID, follow_symlinks=False)
            gateway.manager_command = [*enter, *DROP, *gateway.manager_command]
            check_startup(gateway, root, enter)
            if os.environ.get("PL10_LAN_PHASE") != "startup":
                online(gateway, runtime, source, enter, wan, root)
        finally:
            ip("link", "delete", "pl10client")
    assert interface_names() == {"lo"}
    print("LAN fixture namespace and files cleaned", flush=True)
    return 0


if __name__ == "__main__":
    os.umask(0o022)
    sys.exit(main(*map(Path, sys.argv[1:])))
