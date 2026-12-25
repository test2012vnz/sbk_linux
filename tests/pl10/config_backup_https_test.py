"""Test the real Web and ConfigOwner binaries over isolated HTTPS LAN on Linux."""

from contextlib import contextmanager
import hashlib
import http.client
import json
import os
from pathlib import Path
import secrets
import selectors
import socket
import ssl
import subprocess
import sys
import tempfile
import time

from https_test import openssl
from p3_ports_browser import Browser


BASE = "/api/v1/config-backup"
LAN = "192.0.2.1"
WAN = "198.51.100.1"
ORIGIN = f"https://{LAN}"
WEB, OWNER, SOURCE, WRAPPER, DISK = sys.argv[1:]
WRAPPER = Path(WRAPPER)


def run(*args, **options):
    return subprocess.check_output(args, text=True, timeout=8, **options)


@contextmanager
def namespace():
    with subprocess.Popen(["unshare", "--net", "sleep", "150"]) as child:
        handle = f"/proc/{child.pid}/ns/net"
        until = time.monotonic() + 3
        try:
            while os.stat(handle).st_ino == os.stat("/proc/self/ns/net").st_ino:
                assert child.poll() is None and time.monotonic() < until
                time.sleep(0.01)
            yield child.pid, ["nsenter", f"--net={handle}", "--"]
        finally:
            child.terminate()
            child.wait(timeout=4)


def pair(peer, gateway, peer_ip, gateway_ip, pid, prefix=()):
    run(*prefix, "ip", "link", "add", peer, "type", "veth", "peer", "name", gateway)
    run(*prefix, "ip", "link", "set", gateway, "netns", str(pid))
    run(*prefix, "ip", "addr", "add", peer_ip + "/24", "dev", peer)
    run(*prefix, "ip", "link", "set", peer, "up")
    gateway_prefix = ["nsenter", f"--net=/proc/{pid}/ns/net", "--"]
    run(*gateway_prefix, "ip", "addr", "add", gateway_ip + "/24", "dev", gateway)
    run(*gateway_prefix, "ip", "link", "set", gateway, "up")


def start(command, marker):
    child = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    with selectors.DefaultSelector() as selector:
        selector.register(child.stdout, selectors.EVENT_READ)
        if selector.select(8) and marker in child.stdout.readline():
            return child
    child.kill()
    output, error = child.communicate(timeout=5)
    raise AssertionError((command[-2:], output, error))


def stop(child):
    if child and child.poll() is None:
        child.kill()
    if child:
        child.communicate(timeout=5)


def peak_rss(child, executable):
    pending = [child.pid]
    while pending:
        pid = pending.pop()
        process = Path(f"/proc/{pid}")
        try:
            if (process / "exe").readlink().name == executable:
                return next(line.split(":", 1)[1].strip() for line in (process / "status").read_text().splitlines()
                            if line.startswith("VmHWM:"))
            pending.extend(map(int, (process / "task" / str(pid) / "children").read_text().split()))
        except (FileNotFoundError, PermissionError):
            continue
    return "unavailable"


class Gateway:
    def __init__(self, prefix, disk):
        self.prefix = prefix
        self.disk = Path(disk)
        self.web = self.disk / "web"
        self.store = self.disk / "store"
        self.socket = self.disk / "socket"
        for folder in (self.web, self.store, self.socket):
            folder.mkdir(mode=0o700)
        run(*self.cmd("/mnt/build/apps/runtime/sbk-edge-ipc-lab", "keys", "/mnt/fixture/web"))
        self.secrets = {}
        rows = []
        for name, role in (("admin", "admin"), ("second", "admin"), ("operator", "operator"), ("reader", "viewer")):
            password = secrets.token_urlsafe(24)
            salt = secrets.token_bytes(16)
            self.secrets[name] = password
            rows.append({"id": name, "role": role, "disabled": False, "salt_hex": salt.hex(),
                         "password_hash_hex": hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 600000).hex()})
        self.write("users.json", {"schema_version": 1, "users": rows})
        self.write("config.json", {"schema_version": 1, "listen_port": 443, "origin": ORIGIN,
                   "lan": {"interface": "op03-lan", "address": LAN}, "tls_cert_file": "/mnt/fixture/web/tls.pem",
                   "tls_key_file": "/mnt/fixture/web/tls.key", "auth_file": "/mnt/fixture/web/users.json",
                   "web_file": "/mnt/fixture/web/web.html", "session_ttl_seconds": 80, "session_idle_seconds": 25,
                   "runtime": {"endpoint_directory": "/mnt/fixture/web", "secret_key_file": "/mnt/fixture/web/allowed.secret",
                               "public_key_file": "/mnt/fixture/web/allowed.public", "server_key_file": "/mnt/fixture/web/server.public",
                               "resource_profile": "standard"},
                   "op03": {"socket": "/mnt/fixture/socket/ops.sock", "manager_uid": os.getuid()}})
        (self.web / "web.html").write_bytes((Path(SOURCE) / "web_ui/HelioGate-Smart-Datalogger-v14.html").read_bytes())
        (self.web / "web.html").chmod(0o644)
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", self.web / "ca.key", "-out", self.web / "ca.pem",
                "-days", "1", "-subj", "/CN=OP03 VMware CA")
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", self.web / "tls.key", "-out", self.web / "tls.csr", "-subj", f"/CN={LAN}")
        (self.web / "tls.ext").write_text(f"subjectAltName=IP:{LAN}\nextendedKeyUsage=serverAuth\n", encoding="utf-8")
        openssl("x509", "-req", "-in", self.web / "tls.csr", "-CA", self.web / "ca.pem", "-CAkey", self.web / "ca.key",
                "-CAcreateserial", "-out", self.web / "tls.pem", "-days", "1", "-extfile", self.web / "tls.ext")
        (self.web / "tls.pem").chmod(0o644)
        (self.web / "tls.key").chmod(0o600)
        self.context = ssl.create_default_context(cafile=str(self.web / "ca.pem"))
        self.manager = self.server = None

    def write(self, name, obj):
        path = self.web / name
        path.write_text(json.dumps(obj), encoding="utf-8")
        path.chmod(0o600)

    def cmd(self, binary, *args, network=False):
        return [*(self.prefix if network else []), "bash", WRAPPER, self.disk, binary, *args]

    def manager_cmd(self, mode, *args):
        return self.cmd(OWNER, mode, "/mnt/fixture/store", "/mnt/fixture/socket/ops.sock", *args)

    def state(self, mode="read"):
        return json.loads(run(*self.manager_cmd(mode)))["state"]

    def start_manager(self, fault=None, peer=None):
        args = [str(os.getuid() if peer is None else peer)] + ([fault] if fault else [])
        # Unshare PID is disabled in this wrapper so signal targets the binary.
        self.manager = start(self.manager_cmd("serve-web", *args), "READY")

    def stop_manager(self):
        stop(self.manager)
        self.manager = None

    def start_web(self):
        self.server = start(self.cmd(WEB, "--config", "/mnt/fixture/web/config.json", network=True), '"event":"starting"')
        until = time.monotonic() + 3
        while True:
            try:
                assert self.request(BASE + "/export")[0] == 401
                break
            except (ConnectionRefusedError, ConnectionResetError):
                assert time.monotonic() < until
                time.sleep(0.03)

    def close(self):
        self.stop_manager()
        stop(self.server)

    def request(self, path, method="GET", cookie=None, body=None, origin=ORIGIN):
        connection = http.client.HTTPSConnection(LAN, 443, context=self.context, timeout=5)
        headers = {}
        if origin is not None:
            headers["Origin"] = origin
        if cookie:
            headers["Cookie"] = cookie
        if body is not None:
            headers["Content-Type"] = "application/json"
            if not isinstance(body, bytes):
                body = json.dumps(body)
        try:
            connection.request(method, path, body, headers)
            reply = connection.getresponse()
            data = reply.read(1024 * 1024)
            return reply.status, dict(reply.getheaders()), data
        finally:
            connection.close()

    def login(self, name):
        code, headers, data = self.request("/api/v1/auth/session", "POST", body={"username": name, "password": self.secrets[name]})
        assert code == 200, (code, data)
        cookie = next(value for key, value in headers.items() if key.lower() == "set-cookie")
        assert "Secure" in cookie and "HttpOnly" in cookie and "SameSite=Strict" in cookie
        return cookie.split(";", 1)[0]

    def api(self, cookie, path, expected, *, method="GET", body=None, origin=ORIGIN):
        time.sleep(0.53)
        response, headers, data = self.request(BASE + path, method, cookie, body, origin)
        assert response == expected, (path, response, expected, data[:300])
        return headers, json.loads(data) if data else {}

    def prepare(self, admin):
        self.state("init-web")
        self.start_manager()
        code, headers, bundle = self.request(BASE + "/export", cookie=admin)
        assert code == 200 and "attachment" in next(value for key, value in headers.items() if key.lower() == "content-disposition")
        self.stop_manager()
        return bundle, self.state("change-web")


def network_snapshot(prefix):
    addresses = json.loads(run(*prefix, "ip", "-j", "-4", "addr", "show"))
    addresses = {row["ifname"]: [(address["local"], address["prefixlen"]) for address in row["addr_info"]]
                 for row in addresses}
    return {"IPv4": addresses, "routes": json.loads(run(*prefix, "ip", "-j", "route", "show")),
            "nftables": json.loads(run(*prefix, "nft", "-j", "list", "ruleset"))}


def check_wan(prefix):
    run(*prefix, "ip", "route", "add", LAN + "/32", "via", WAN)
    run(*prefix, "ip", "route", "get", LAN)
    run(*prefix, sys.executable, "-c", """import socket, sys
for endpoint in sys.argv[1:]:
    try:
        with socket.create_connection((endpoint, 443), timeout=0.7):
            raise AssertionError(endpoint)
    except (TimeoutError, ConnectionRefusedError):
        pass
""", WAN, LAN)


def run_tests(prefix, wan, disk):
    gateway = Gateway(prefix, disk)
    try:
        gateway.start_web()
        check_wan(wan)
        with socket.create_connection((LAN, 443), timeout=3) as raw:
            try:
                with ssl.create_default_context().wrap_socket(raw, server_hostname=LAN):
                    raise AssertionError("accepted untrusted CA")
            except ssl.SSLCertVerificationError:
                pass
        code, _, markup = gateway.request("/")
        assert code == 200 and b'data-sbk-op03="1"' in markup and b"function hgBindLiveBackup" in markup
        reader, operator, admin, second = [gateway.login(name) for name in ("reader", "operator", "admin", "second")]
        bundle, before = gateway.prepare(admin)
        gateway.start_manager(peer=os.getuid() + 1)
        gateway.api(admin, "/export", 503)
        gateway.stop_manager()
        gateway.start_manager()
        active = network_snapshot(prefix)
        for cookie in (reader, operator):
            gateway.api(cookie, "/export", 403)
            gateway.api(cookie, "/preview", 403, method="POST", body=bundle)
            gateway.api(cookie, "/restore", 403, method="POST", body={"preview_id": "a" * 32})
        gateway.api(None, "/export", 401)
        gateway.api(admin, "/preview", 403, method="POST", body=bundle, origin="https://198.51.100.1")
        gateway.api(admin, "/preview", 413, method="POST", body=b" " * 446465)
        assert gateway.request("/api/v1/auth/session", "POST", body=b" " * 4097)[0] == 413
        for key, value, expected in (("board_id", "a" * 32, "wrong_board"), ("schema_version", 2, "unsupported_schema")):
            changed = json.loads(bundle)
            changed[key] = value
            _, result = gateway.api(admin, "/preview", 422, method="POST", body=changed)
            assert result["status"] == expected
        altered = json.loads(bundle)
        net = altered["documents"]["network.json"]
        parsed = json.loads(net["bytes"])
        next(row for row in parsed["ethernet"] if row["role"] == "lan")["ipv4"]["address"] = "192.168.10.2"
        net["bytes"] = json.dumps(parsed)
        net["sha256"] = hashlib.sha256(net["bytes"].encode()).hexdigest()
        gateway.api(admin, "/preview", 409, method="POST", body=altered)
        _, revoked = gateway.api(second, "/preview", 200, method="POST", body=bundle)
        assert gateway.request("/api/v1/auth/session", "DELETE", second)[0] == 200
        gateway.api(second, "/restore", 401, method="POST", body={"preview_id": revoked["preview_id"]})
        second = gateway.login("second")
        gateway.api(second, "/restore", 409, method="POST", body={"preview_id": revoked["preview_id"]})
        padded = bundle.ljust(446464, b" ")
        assert len(padded) == 446464
        _, preview = gateway.api(admin, "/preview", 200, method="POST", body=padded)
        assert preview["site_changed"] and preview["storage_changed"] and not preview["network_changed"]
        print(f"446464-byte preview accepted; process VmHWM: Web {peak_rss(gateway.server, 'sbk-edge-manager-web')}, "
              f"Manager {peak_rss(gateway.manager, 'sbk-edge-config-backup-probe')}", flush=True)
        gateway.api(second, "/restore", 403, method="POST", body={"preview_id": preview["preview_id"]})
        gateway.api(admin, "/restore", 403, method="POST", body={"preview_id": preview["preview_id"]}, origin=None)
        operations = "/operations/" + preview["operation_id"]
        gateway.api(second, operations, 403)
        _, read = gateway.api(admin, operations, 200)
        assert read["status"] == "awaiting_confirmation"
        gateway.stop_manager()
        assert gateway.state() == before
        print("LAN TLS 443 and WAN denied; 401/403/413; peer UID, logout, cross-session, board/schema/network checked; preview made no writes", flush=True)

        for fault in ("document", "binding"):
            gateway.start_manager(fault)
            _, preview = gateway.api(admin, "/preview", 200, method="POST", body=bundle)
            payload = {"preview_id": preview["preview_id"]}
            _, accepted = gateway.api(admin, "/restore", 202, method="POST", body=payload)
            operation_path = "/operations/" + accepted["operation_id"]
            if fault == "binding":
                _, duplicate = gateway.api(admin, "/restore", 202, method="POST", body=payload)
                assert duplicate == accepted
            with selectors.DefaultSelector() as selector:
                selector.register(gateway.manager.stdout, selectors.EVENT_READ)
                assert selector.select(5) and gateway.manager.stdout.readline().strip() == f"PHASE {fault}"
            gateway.stop_manager()
            state = gateway.state()
            assert state["network"] == before["network"] and state["confirmed"] == before["confirmed"] and not state["applied"]
            gateway.start_manager()
            _, receipt = gateway.api(admin, operation_path, 200)
            if fault == "document":
                assert state == before and receipt["status"] in ("operation_unknown", "not_committed")
            else:
                assert state["revision"] == before["revision"] + 1 and receipt["status"] == "saved"
                assert state["site"] == "backup-site" and state["history_sd"]
                gateway.api(second, operation_path, 403)
                gateway.api(admin, "/restore", 409, method="POST", body=payload)
            print(f"SIGKILL {fault}: {receipt['status']}, revision {state['revision']}", flush=True)
            gateway.stop_manager()

        after = network_snapshot(prefix)
        assert active == after, (active, after)
        print("SHA-256 network", hashlib.sha256(before["network"].encode()).hexdigest(), "interfaces, routes and nftables unchanged", flush=True)
    finally:
        gateway.close()


class Op03Browser(Browser):
    def call(self, path, payload=None, method=None):
        if path == "/session" and payload:
            payload["capabilities"]["alwaysMatch"]["moz:firefoxOptions"]["binary"] = os.environ["OP03_FIREFOX"]
        return super().call(path, payload, method)


def browser_restore(prefix, disk):
    gateway = Gateway(prefix, disk)
    driver = browser = None
    try:
        gateway.start_web()
        # Start a dedicated WebDriver in the isolated LAN client's namespace.
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
        profile = Path(disk) / "webdriver"
        profile.mkdir()
        env = dict(os.environ, HOME=str(profile), MOZ_HEADLESS="1")
        driver = subprocess.Popen([os.environ["OP03_GECKODRIVER"], "--port", str(port), "--profile-root", profile],
                                  env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        with selectors.DefaultSelector() as selector:
            selector.register(driver.stdout, selectors.EVENT_READ)
            assert selector.select(6) and "Listening on" in driver.stdout.readline()
        browser = Op03Browser(f"http://127.0.0.1:{port}", Path(disk), gateway.web / "ca.pem",
                              Path(os.environ["OP03_CERTUTIL"]), ip_address=LAN)
        session = browser.session
        browser.call(session + "/url", {"url": ORIGIN + "/#gw-maint-backup"})
        browser.wait("return !!document.querySelector('#op03Login')")
        bundle, before = gateway.prepare(gateway.login("admin"))
        gateway.start_manager()
        browser.js("document.querySelector('#op03Login [name=username]').value='admin';"
                   "document.querySelector('#op03Login [name=password]').value=" + json.dumps(gateway.secrets["admin"]) + ";"
                   "document.querySelector('#op03Login').requestSubmit()")
        browser.wait("return document.querySelector('#op03Status').textContent.includes('Đã đăng nhập')")
        preview_file = Path(disk) / "browser-backup.json"
        preview_file.write_bytes(bundle)
        element = browser.call(session + "/element", {"using": "css selector", "value": "#op03File"})
        field = element["element-6066-11e4-a52e-4f735466cecf"]
        browser.call(f"{session}/element/{field}/value", {"text": str(preview_file)})
        browser.wait("return !document.querySelector('#op03Restore').disabled && "
                     "document.querySelector('#op03Preview').textContent.includes('Mạng giữ nguyên')")
        browser.js("window.confirm=()=>true;document.querySelector('#op03Restore').click()")
        browser.wait("return document.querySelector('#op03Status').textContent.includes('Đã lưu cấu hình')")
        browser.wait("return /^[0-9a-f]{32}$/.test(document.querySelector('#op03Operation').value)")
        time.sleep(0.55)
        browser.js("document.querySelector('#op03Status').textContent='';document.querySelector('#op03Check').click()")
        browser.wait("return document.querySelector('#op03Status').textContent.includes('Đã lưu cấu hình')")
        gateway.stop_manager()
        after = gateway.state()
        assert after["revision"] == before["revision"] + 1 and after["network"] == before["network"]
        assert after["site"] == "backup-site" and after["history_sd"]
        print("Firefox UI login, JSON file preview, explicit restore and saved receipt through HTTPS LAN 443", flush=True)
    finally:
        try:
            if browser:
                browser.close()
        finally:
            stop(driver)
            gateway.close()


if __name__ == "__main__":
    run("ip", "link", "set", "lo", "up")
    with tempfile.TemporaryDirectory(prefix="fixture-", dir=DISK) as disk, namespace() as (p, gateway), namespace() as (_, wan):
        pair("op03-client", "op03-lan", "192.0.2.2", LAN, p)
        pair("op03-remote", "op03-wan", "198.51.100.2", WAN, p, wan)
        run(*gateway, "ip", "link", "set", "lo", "up")
        run(*gateway, "sysctl", "-w", "net.ipv4.ip_unprivileged_port_start=443")
        run(*gateway, "nft", "add", "table", "inet", "op03_fixture")
        run_tests(gateway, wan, disk)
        if os.environ.get("OP03_FIREFOX"):
            with tempfile.TemporaryDirectory(prefix="browser-", dir=DISK) as browser_disk:
                browser_restore(gateway, browser_disk)
