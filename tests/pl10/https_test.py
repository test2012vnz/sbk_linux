"""Verify the actual Drogon service with trusted TLS and generated credentials."""
import hashlib
import http.client
import json
import os
from pathlib import Path
import secrets
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import time

from capabilities_process_test import command, line, stop


def openssl(*arguments):
    subprocess.run(["openssl", *map(str, arguments)], check=True, capture_output=True, timeout=15)


class Gateway:
    def __init__(self, root, manager, runtime, source, profile, low_memory=False, ttl=20, idle=10, ota_endpoint=None,
                 *, host="localhost", ingress_only=False, mx05_endpoint=None, start_runtime=True, linux_ports=False,
                 unprivileged=None, production_ports=False, shared_endpoint=False, production_uart=False,
                 lan_interface=None, network_endpoint=None, wan_endpoint=None, listen_port=0, web_page=None):
        self.root = Path(root)
        if lan_interface:
            socket.inet_pton(socket.AF_INET, host)
        else:
            assert host in ("localhost", "127.0.0.1")
        self.host = host
        self.unprivileged = unprivileged
        self.users = {}
        accounts = []
        roles = (("admin", "admin", False),) if ingress_only else (
            ("reader", "viewer", False), ("operator", "operator", False), ("admin", "admin", False),
            ("denied", "restricted", False), ("disabled", "admin", True))
        for name, role, disabled in roles:
            password, salt = secrets.token_urlsafe(24), secrets.token_bytes(16)
            self.users[name] = password
            accounts.append({"id": name, "role": role, "disabled": disabled, "salt_hex": salt.hex(),
                             "password_hash_hex": hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 600000).hex()})
        (self.root / "users.json").write_text(json.dumps({"schema_version": 1, "users": accounts}))
        (self.root / "keys").mkdir(mode=0o700)
        (self.root / "rpc").mkdir(mode=0o700)
        if shared_endpoint:
            (self.root / "rpc").chmod(0o750)
        subprocess.run([str(runtime), "keys", str(self.root / "keys")], check=True, capture_output=True, timeout=5)
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", self.root / "ca.key",
                "-out", self.root / "ca.pem", "-days", "1", "-subj", "/CN=PL10 temporary lab CA")
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", self.root / "tls.key",
                "-out", self.root / "tls.csr", "-subj", "/CN=localhost")
        subject_alt_name = "DNS:localhost" if self.host == "localhost" else f"IP:{self.host}"
        (self.root / "extensions").write_text(f"subjectAltName={subject_alt_name}\nextendedKeyUsage=serverAuth\n")
        openssl("x509", "-req", "-in", self.root / "tls.csr", "-CA", self.root / "ca.pem", "-CAkey", self.root / "ca.key",
                "-CAcreateserial", "-out", self.root / "tls.pem", "-days", "1", "-extfile", self.root / "extensions")
        if web_page is not None:
            (self.root / "web.html").write_bytes(Path(web_page).read_bytes())
        elif wan_endpoint is None:
            (self.root / "web.html").write_bytes((source / "web_ui/web.html").read_bytes())
        else:
            (self.root / "web.html").write_text("<!doctype html><title>WAN API test</title>")
        # Working directory contains secrets and normally servable extensions.
        (self.root / "unlisted.txt").write_text("PL10 private working-directory marker")
        (self.root / "nested").mkdir(mode=0o700)
        (self.root / "nested/index.html").write_text("PL10 private directory index")
        (self.root / "linked.html").symlink_to(self.root / "users.json")
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", listen_port))
            self.port = sock.getsockname()[1]
        self.origin = f"https://{self.host}:{self.port}"
        keys = self.root / "keys"
        self.settings = {"schema_version": 1, "listen_port": self.port, "origin": self.origin,
            "tls_cert_file": str(self.root / "tls.pem"), "tls_key_file": str(self.root / "tls.key"),
            "auth_file": str(self.root / "users.json"), "web_file": str(self.root / "web.html"),
            "session_ttl_seconds": ttl, "session_idle_seconds": idle,
            "runtime": {"endpoint_directory": str(self.root / "rpc"), "secret_key_file": str(keys / "allowed.secret"),
                        "public_key_file": str(keys / "allowed.public"), "server_key_file": str(keys / "server.public"),
                        "resource_profile": "low_memory_256_mib" if low_memory else "standard"}}
        if lan_interface:
            self.settings["lan"] = {"interface": lan_interface, "address": host}
        if ota_endpoint is not None:
            self.settings["ota_upload"] = ota_endpoint
        if mx05_endpoint is not None:
            self.settings["mx05"] = mx05_endpoint
        if network_endpoint is not None:
            self.settings["network_read"] = network_endpoint
        if wan_endpoint is not None:
            self.settings["wan_write"] = wan_endpoint
        if production_uart:
            self.settings["runtime"]["capabilities_source"] = "production_uart"
        elif production_ports:
            self.settings["runtime"]["capabilities_source"] = "production_runtime"
        elif linux_ports:
            self.settings["runtime"]["capabilities_source"] = "linux_observer"
        self.config = self.root / "service.json"
        self.config.write_text(json.dumps(self.settings))
        for path in self.root.iterdir():
            if path.is_file():
                path.chmod(0o644 if path.name in ("tls.pem", "web.html", "ca.pem") else 0o600)
        mode = "serve-256mib" if low_memory else "serve"
        self.runtime = None
        if not ingress_only and start_runtime:
            self.runtime = subprocess.Popen([str(runtime), mode, str(self.root / "rpc"), str(keys),
                str(source / f"configs/lab/{profile}.hardware.json")], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, bufsize=0)
            assert line(self.runtime)["event"] == "listening"
        self.manager_command = [str(manager), "--config", str(self.config)]
        self.context = ssl.create_default_context(cafile=str(self.root / "ca.pem"))
        self.context.minimum_version = ssl.TLSVersion.TLSv1_2
        self.start_web()

    def start_web(self):
        self.manager = subprocess.Popen(self.manager_command, cwd=self.root,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0, preexec_fn=self.unprivileged)
        try:
            assert line(self.manager)["event"] == "starting"
        except Exception:
            self.manager.wait(timeout=5)
            reason = self.manager.stderr.read().decode()
            if self.runtime is not None:
                stop(self.runtime)
            raise AssertionError(("Manager startup failed", self.manager.returncode, reason)) from None
        deadline = time.monotonic() + 3
        while True:
            try:
                assert self.request()[0] == 401
                break
            except ConnectionRefusedError:
                if time.monotonic() >= deadline:
                    self.close()
                    raise
                time.sleep(0.02)

    def request(self, path="/api/v1/hardware/capabilities", method="GET", cookie=None, body=None, headers=None, *, raw_body=None):
        connection = http.client.HTTPSConnection(self.host, self.port, context=self.context, timeout=4)
        request_headers = {"Origin": self.origin}
        if cookie:
            request_headers["Cookie"] = cookie
        if body is not None:
            request_headers["Content-Type"] = "application/json"
            body = json.dumps(body)
        if raw_body is not None:
            assert body is None
            request_headers["Content-Type"] = "application/json"
            body = raw_body
        request_headers.update(headers or {})
        try:
            connection.request(method, path, body=body, headers=request_headers)
            reply = connection.getresponse()
            data = reply.read(1024 * 1024)
            return reply.status, {key.lower(): value for key, value in reply.getheaders()}, json.loads(data) if data and "application/json" in reply.getheader("content-type", "") else data
        finally:
            connection.close()

    def login(self, name="reader", password=None, status=200):
        code, headers, body = self.request("/api/v1/auth/session", "POST", body={"username": name, "password": password or self.users[name]})
        assert code == status, (code, body)
        cookie = headers.get("set-cookie", "")
        if status == 200:
            assert "HttpOnly" in cookie and "Secure" in cookie and "SameSite=Strict" in cookie and "Path=/" in cookie, cookie
            assert set(body) == {"authenticated"} and body["authenticated"]
        return cookie.split(";", 1)[0]

    def current(self, cookie):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            time.sleep(0.55)
            code, headers, body = self.request(cookie=cookie)
            if code == 200:
                assert headers["cache-control"] == "no-store"
                return body["snapshot"]
        raise AssertionError(("Runtime snapshot timeout", code, body))

    def close(self):
        if self.manager.poll() is None:
            self.manager.send_signal(signal.SIGTERM)
            self.manager.wait(timeout=5)
        assert self.manager.returncode == 0
        self.manager.stdout.close()
        output = self.manager.stderr.read()
        self.manager.stderr.close()
        for password in self.users.values():
            assert password.encode() not in output
        if self.runtime is not None:
            stop(self.runtime)


def run(manager, runtime, source):
    os.umask(0o077)
    for profile, low_memory in (("lab-1rs485-1eth", False), ("lab-2rs485-2eth", False),
                                 ("lab-3rs485-4eth", False), ("lab-2rs485-2eth", True)):
        with tempfile.TemporaryDirectory(prefix="pl10-tls-", dir="/tmp") as temporary:
            gateway = Gateway(temporary, manager, runtime, source, profile, low_memory)
            try:
                code, headers, _ = gateway.request("/")
                assert code == 200
                policy = headers["content-security-policy"]
                assert "script-src 'unsafe-inline';" in policy and "connect-src 'self';" in policy and "https:" not in policy
                assert gateway.request("/web.html")[0] == 200
                assert gateway.request("/", "POST")[0] == 405
                for path in ("/users.json", "/service.json", "/tls.key", "/unlisted.txt", "/linked.html",
                             "/nested/", "/nested/index.html", "/%75sers.json", "/missing"):
                    code, _, body = gateway.request(path)
                    assert code in (403, 404), (path, code)
                    assert b"PL10 private" not in body if isinstance(body, bytes) else "users" not in body
                assert gateway.request()[0] == 401
                assert gateway.request("/api/v1/alarms/current")[0] == 404
                assert gateway.request("/api/v1/alarms/ack", "POST")[0] == 404
                assert gateway.request(headers={"X-Role": "admin"}, cookie="__Host-sbk_session=" + "0" * 64)[0] == 401
                gateway.login(password=secrets.token_urlsafe(24), status=401)
                gateway.login("disabled", status=401)
                denied = gateway.login("denied")
                assert gateway.request(cookie=denied)[0] == 403
                time.sleep(1.1)
                reader = gateway.login()
                assert gateway.request("/linked.html", cookie=reader)[0] == 404
                if profile == "lab-1rs485-1eth":
                    time.sleep(1.1)
                    assert gateway.request("/api/v1/auth/session", "POST", raw_body='{"username":"reader","username":"admin","password":"invalid-password"}')[0] == 400
                    time.sleep(1.05)
                    assert gateway.request("/api/v1/auth/session", "POST", body={"username": [], "password": "invalid-password"})[0] == 400
                    time.sleep(1.05)
                    assert gateway.request("/api/v1/auth/session", "POST", raw_body="{broken")[0] == 400
                assert gateway.request(cookie=reader)[0] == 503
                assert command(gateway.runtime, "start")["started"]
                snapshot = gateway.current(reader)
                fixture = json.loads((source / f"configs/lab/{profile}.hardware.json").read_text())
                expected = sorted((kind, p["id"]) for kind in ("rs485", "ethernet") for p in fixture[kind + "_ports"])
                assert sorted((p["kind"], p["id"]) for p in snapshot["ports"]) == expected
                time.sleep(1.1)
                assert gateway.request(cookie=reader, method="POST")[0] == 405
                assert gateway.request(cookie=reader, path="/api/v1/hardware/capabilities?x=1")[0] == 400
                assert gateway.request(cookie=reader)[0] == 200
                assert gateway.request(cookie=reader)[0] == 200
                assert gateway.request(cookie=reader)[0] == 429
                assert gateway.request("/api/v1/auth/session", "POST", body={"username":"reader","password":gateway.users["reader"]}, headers={"Origin":"https://evil.invalid"})[0] == 403
                assert gateway.request("/api/v1/auth/session", "DELETE", cookie=reader)[0] == 200
                assert gateway.request(cookie=reader)[0] == 401
                operator = gateway.login("operator")
                assert gateway.current(operator)["profile"]["id"] == profile
                admin = gateway.login("admin")
                assert gateway.current(admin)["profile"]["id"] == profile
                replacement = gateway.login("reader")
                assert gateway.request(cookie=reader)[0] == 401
                assert gateway.current(replacement)["provenance"]["simulated"]
                command(gateway.runtime, "stop-ipc")
                time.sleep(1.1)
                assert gateway.request(cookie=replacement)[0] == 503
                try:
                    plain = http.client.HTTPConnection("127.0.0.1", gateway.port, timeout=2)
                    plain.request("GET", "/api/v1/hardware/capabilities")
                    plain.getresponse()
                    raise AssertionError("Plaintext HTTP accepted")
                except (OSError, http.client.BadStatusLine):
                    pass
                finally:
                    plain.close()
                legacy = subprocess.run(["openssl", "s_client", "-tls1_1", "-connect", f"127.0.0.1:{gateway.port}",
                    "-servername", "localhost", "-cipher", "DEFAULT:@SECLEVEL=0"], input=b"", capture_output=True, timeout=4)
                assert legacy.returncode != 0 and b"alert protocol version" in legacy.stderr
                try:
                    connection = http.client.HTTPSConnection("localhost", gateway.port, context=ssl.create_default_context(), timeout=3)
                    connection.request("GET", "/")
                    raise AssertionError("Untrusted TLS CA accepted")
                except ssl.SSLCertVerificationError:
                    pass
                finally:
                    connection.close()
                try:
                    connection = http.client.HTTPSConnection("127.0.0.1", gateway.port, context=gateway.context, timeout=3)
                    connection.request("GET", "/")
                    raise AssertionError("Wrong hostname accepted")
                except ssl.SSLCertVerificationError:
                    pass
                finally:
                    connection.close()
                print(f"PASS HTTPS {profile} {'256MiB' if low_memory else 'standard'} roles/cookies/rate/logout/TLS/no-view/static-denied", flush=True)
            finally:
                gateway.close()
    with tempfile.TemporaryDirectory(prefix="pl10-expiry-", dir="/tmp") as temporary:
        gateway = Gateway(temporary, manager, runtime, source, "lab-1rs485-1eth", ttl=3, idle=1)
        try:
            reader = gateway.login()
            time.sleep(1.2)
            assert gateway.request(cookie=reader)[0] == 401
            reader = gateway.login()
            for _ in range(6):
                time.sleep(0.55)
                code = gateway.request(cookie=reader)[0]
            assert code == 401
            print("PASS HTTPS idle and absolute expiry", flush=True)
        finally:
            gateway.close()
        private_key = Path(gateway.settings["tls_key_file"])
        original_key = private_key.read_bytes()
        private_key.chmod(0o644)
        rejected = subprocess.run(gateway.manager_command, capture_output=True, timeout=5)
        assert rejected.returncode != 0 and b'"event":"listening"' not in rejected.stdout
        private_key.chmod(0o600)
        private_key.write_bytes((Path(temporary) / "ca.key").read_bytes())
        rejected = subprocess.run(gateway.manager_command, capture_output=True, timeout=5)
        assert rejected.returncode != 0 and b'"event":"listening"' not in rejected.stdout
        print("PASS HTTPS unsafe key mode and key/cert mismatch rejected before bind", flush=True)
        private_key.write_bytes(original_key)
        for field, value in (("listen_port", 2**32 + gateway.port), ("listen_port", 1.5),
                             ("listen_port", True), ("schema_version", 1.0),
                             ("session_ttl_seconds", 2**32 + 20), ("session_idle_seconds", 1.5),
                             ("session_idle_seconds", 901)):
            settings = dict(gateway.settings, **{field: value})
            gateway.config.write_text(json.dumps(settings))
            rejected = subprocess.run(gateway.manager_command, capture_output=True, timeout=5)
            assert rejected.returncode == 1 and b'"event":"starting"' not in rejected.stdout, field
        gateway.config.write_text('{"schema_version":1,' + json.dumps(gateway.settings)[1:])
        rejected = subprocess.run(gateway.manager_command, capture_output=True, timeout=5)
        assert rejected.returncode == 1 and b'"event":"starting"' not in rejected.stdout
        print("PASS HTTPS ambiguous JSON and invalid numeric configuration rejected before bind", flush=True)


if __name__ == "__main__":
    run(*map(Path, sys.argv[1:]))
