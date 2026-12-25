"""Native Horus HTTPS/API admission and owner relay with a socket fixture."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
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

from capabilities_process_test import line
from https_lan_test import LAN, link_pair, net_id, network
from https_test import openssl

OTA = "/api/v1/ota/"
SOCKET = Path("/run/horus/web-ota/ingress.sock")
ORIGIN = f"https://{LAN}"


def request(context, method, path, *, cookie=None, origin=None, headers=None, body=None):
    connection = http.client.HTTPSConnection(LAN, 443, context=context, timeout=4)
    fields = dict(headers or {})
    if origin is not None:
        fields["Origin"] = origin
    if cookie is not None:
        fields["Cookie"] = cookie
    try:
        connection.request(method, path, body, fields)
        response = connection.getresponse()
        contents = response.read(4096)
        return response.status, dict(response.getheaders()), contents
    finally:
        connection.close()


def login(context, name, password):
    status, fields, _ = request(context, "POST", "/api/v1/auth/session", origin=ORIGIN,
                                headers={"Content-Type": "application/json"},
                                body=json.dumps({"username": name, "password": password}))
    assert status == 200
    return next(value for key, value in fields.items() if key.lower() == "set-cookie").split(";", 1)[0]


def check(binary):
    assert os.geteuid() == 0 and net_id() != os.environ["PL10_OTA_OUTSIDE_NETNS"]
    assert net_id("/proc/self/ns/mnt") != os.environ["PL10_OTA_OUTSIDE_MNT"]
    assert not SOCKET.exists() and SOCKET.parent.is_dir()
    with tempfile.TemporaryDirectory(prefix="horus-http-") as name, network() as (pid, enter):
        root = Path(name)
        link_pair("horuslan", LAN, "horusclient", "192.0.2.2", pid, enter)
        cert, key = root / "tls.pem", root / "tls.key"
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-addext", f"subjectAltName=IP:{LAN}",
                "-subj", "/CN=Horus API test", "-days", "1", "-out", cert, "-keyout", key)
        cert.chmod(0o644)
        key.chmod(0o600)
        credentials = {account: secrets.token_urlsafe(18) for account in ("admin", "viewer")}
        users = []
        for account, password in credentials.items():
            salt = secrets.token_bytes(16)
            users.append({"id": account, "role": account, "disabled": False, "salt_hex": salt.hex(),
                          "password_hash_hex": hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 600000).hex()})
        (root / "users.json").write_text(json.dumps({"schema_version": 1, "users": users}))
        config = root / "web.json"
        config.write_text(json.dumps({
            "schema_version": 1, "listen_port": 443, "origin": ORIGIN, "session_ttl_seconds": 60,
            "session_idle_seconds": 30, "tls_cert_file": str(cert), "tls_key_file": str(key),
            "auth_file": str(root / "users.json"), "lan": {"interface": "horuslan", "address": LAN},
            "ota_upload": {"socket": str(SOCKET), "uid": 0},
        }))
        context = ssl.create_default_context(cafile=str(cert))
        payload = b"fixture bytes"
        job = secrets.token_hex(16)
        sha = hashlib.sha256(payload).hexdigest()
        job_header = {"X-OTA-Job": job}
        upload_headers = {**job_header, "X-OTA-SHA256": sha, "Content-Type": "application/octet-stream"}
        expected = [
            (f"{job} {sha} {len(payload)}\n".encode(), payload, 0),
            (f"status {job}\n".encode(), b"", 41),
            (f"install {job}\n".encode(), b"", 42),
            (f"status {job}\n".encode(), b"", 43),
        ]
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener, ThreadPoolExecutor(max_workers=1) as worker, ExitStack() as cleanup:
            listener.bind(str(SOCKET))
            cleanup.callback(SOCKET.unlink, missing_ok=True)
            listener.listen()
            listener.settimeout(10)
            def relay():
                for command, contents, state in expected:
                    peer, _ = listener.accept()
                    with peer, peer.makefile("rb") as stream:
                        peer.settimeout(3)
                        assert stream.readline(160) == command
                        assert stream.read(len(contents)) == contents
                        if contents:
                            assert stream.read(1) == b"\x01"
                        assert stream.read(1) == b""
                        peer.sendall(bytes([state]))

            future = worker.submit(relay)
            with subprocess.Popen([*enter, str(binary), "--config", str(config)],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0) as server:
                try:
                    assert line(server)["event"] == "starting"
                    assert request(context, "GET", OTA + "status", headers=job_header)[0] == 401
                    reader = login(context, "viewer", credentials["viewer"])
                    assert request(context, "POST", OTA + "install", cookie=reader,
                                   origin=ORIGIN, headers=job_header)[0] == 403
                    admin = login(context, "admin", credentials["admin"])
                    assert request(context, "POST", OTA + "install", cookie=admin,
                                   origin="https://invalid.example", headers=job_header)[0] == 403
                    assert request(context, "POST", OTA + "upload", cookie=admin, origin=ORIGIN,
                                   headers={**upload_headers, "Content-Length": "52428801"})[0] == 413
                    for method, route, headers, data, expected_reply in (
                        ("POST", "upload", upload_headers, payload, (201, "staged")),
                        ("GET", "status", job_header, None, (200, "verified")),
                        ("POST", "install", job_header, None, (202, "installing")),
                        ("GET", "status", job_header, None, (200, "trial")),
                    ):
                        time.sleep(0.55)
                        code, fields, body = request(context, method, OTA + route, cookie=admin,
                                                     origin=ORIGIN if method == "POST" else None, headers=headers, body=data)
                        assert (code, json.loads(body)["state"]) == expected_reply
                        assert any(key.lower() == "cache-control" and value == "no-store" for key, value in fields.items())
                    future.result(timeout=4)
                finally:
                    if server.poll() is None:
                        server.send_signal(signal.SIGTERM)
                    _, diagnostics = server.communicate(timeout=5)
                    assert server.returncode == 0, diagnostics
    print("Horus native HTTPS: 50 MiB limit, admin and Origin gates, upload/status/install relay and trial state fixture")


if __name__ == "__main__":
    os.umask(0o077)
    check(Path(sys.argv[1]))
