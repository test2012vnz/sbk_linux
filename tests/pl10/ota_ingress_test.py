"""Actual libcurl, Manager HTTPS streaming and shared updater staging."""
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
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
import threading
import time

from https_test import Gateway


def wait_for(condition):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.02)
    raise AssertionError("OTA state did not settle")


def assert_staged(root, payload, job, digest):
    assert {item.name for item in root.iterdir()} == {"owner.lock", "ready"}
    assert (root / "ready/artifact.raucb").read_bytes() == payload
    assert json.loads((root / "ready/identity.json").read_bytes()) == {
        "format": "sbk.edge.staged-artifact.v1", "job": job, "sha256": digest, "bytes": len(payload)}


def check_https(gateway, updater, root, payload, job, digest):
    requests = []

    class Source(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            requests.append(self.headers.get("Range"))
            self.send_response(200)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            if len(requests) == 1:
                self.wfile.write(payload[:65536])
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            self.wfile.write(payload)

    with ThreadingHTTPServer(("127.0.0.1", 0), Source) as server:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(gateway.root / "tls.pem", gateway.root / "tls.key")
        server.socket = context.wrap_socket(server.socket, server_side=True)
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            source = f"https://localhost:{server.server_port}/artifact\n"
            command = [updater, "fetch", str(root), job, digest, str(len(payload))]
            untrusted = subprocess.run(command, input=source, text=True, capture_output=True, timeout=15)
            assert untrusted.returncode == 1 and requests == [], untrusted.returncode
            assert {item.name for item in root.iterdir()} == {"owner.lock"}
            command.append(str(gateway.root / "ca.pem"))
            interrupted = subprocess.run(command, input=source, text=True, capture_output=True, timeout=15)
            assert interrupted.returncode == 1 and interrupted.stderr.strip() == "transfer_interrupted", interrupted.stderr
            assert {item.name for item in root.iterdir()} == {"owner.lock"}
            succeeded = subprocess.run(command, input=source, text=True, capture_output=True, timeout=15)
            assert succeeded.returncode == 0 and succeeded.stderr.strip() == "staged", succeeded.stderr
            occupied = subprocess.run(command, input=source, text=True, capture_output=True, timeout=15)
            assert occupied.returncode == 1 and occupied.stderr.strip() == "busy", occupied.stderr
            assert requests == [None, None], requests
            assert_staged(root, payload, job, digest)
        finally:
            server.shutdown()
            worker.join(timeout=5)
    print("HTTPS: untrusted TLS refused, partial body cleaned, retry sent no Range, exact bundle staged", flush=True)


def web_upload(gateway, cookie, headers, payload, read_reply=True):
    peer = http.client.HTTPSConnection("localhost", gateway.port, context=gateway.context, timeout=10)
    peer.request("POST", "/api/v1/ota/upload", payload, {"Cookie": cookie, **headers})
    if not read_reply:
        return peer
    try:
        reply = peer.getresponse()
        return reply.status, json.loads(reply.read(4096))
    finally:
        peer.close()


def check_web(gateway, root, backend_log, payload, job, digest):
    viewer = gateway.login("reader")
    admin = gateway.login("admin")
    status_path = "/api/v1/ota/status"
    headers = {"Origin": gateway.origin, "Content-Type": "application/octet-stream",
               "X-OTA-Job": job, "X-OTA-SHA256": digest, "Content-Length": str(len(payload))}
    assert web_upload(gateway, viewer, headers, b"")[0] == 403
    assert web_upload(gateway, admin, {**headers, "Origin": "https://foreign.invalid"}, b"")[0] == 403
    over_limit = {**headers, "Content-Length": str(512 * 1024 * 1024 + 1)}
    connection = web_upload(gateway, admin, over_limit, b"", read_reply=False)
    try:
        assert connection.getresponse().status == 413
    finally:
        connection.close()
    assert not list(root.iterdir())

    interrupted = web_upload(gateway, admin, headers, payload[:65536], read_reply=False)
    try:
        wait_for(lambda: (root / "incoming/artifact.raucb").is_file())
        interrupted.sock.shutdown(socket.SHUT_RDWR)
    finally:
        interrupted.close()
    wait_for(lambda: "transfer_interrupted" in backend_log.read_text())
    assert {item.name for item in root.iterdir()} == {"owner.lock"}
    code, _, status = gateway.request(status_path, cookie=admin, headers={"X-OTA-Job": job})
    assert code == 200 and status == {"state": "transfer_interrupted"}, (code, status)

    time.sleep(0.55)
    wrong = web_upload(gateway, admin, {**headers, "X-OTA-SHA256": "a" * 64}, payload)
    assert wrong == (422, {"state": "hash_mismatch"}), wrong
    assert {item.name for item in root.iterdir()} == {"owner.lock"}
    time.sleep(0.55)
    result = web_upload(gateway, admin, headers, payload)
    assert result == (201, {"state": "staged"}), result
    time.sleep(0.55)
    occupied = web_upload(gateway, admin, headers, payload)
    assert occupied == (409, {"state": "busy"}), occupied
    assert_staged(root, payload, job, digest)
    assert gateway.request(status_path, headers={"X-OTA-Job": job})[0] == 401
    assert gateway.request(status_path, cookie=viewer, headers={"X-OTA-Job": job})[0] == 403
    assert gateway.request("/api/v1/auth/session", "DELETE", cookie=admin)[0] == 200
    assert gateway.request(status_path, cookie=admin, headers={"X-OTA-Job": job})[0] == 401
    new_session = gateway.login("admin")
    code, reply, status = gateway.request(status_path, cookie=new_session, headers={"X-OTA-Job": job})
    assert code == 200 and reply["cache-control"] == "no-store" and status == {"state": "staged"}
    assert gateway.request(status_path, cookie=new_session, headers={"X-OTA-Job": "34" * 16})[0] == 404
    print("Web: admin and origin required, oversize denied, disconnect cleaned incoming, wrong hash denied, retry staged", flush=True)


def check_tracking(updater, root, payload, job, digest):
    root.mkdir(mode=0o700)
    history = root.with_name(root.name + ".transfer")
    history.mkdir(mode=0o700)
    address = f"sbk-ota-test-{secrets.token_hex(8)}"
    command = [updater, "--track"]
    listen = [*command, "listen", str(root), address, str(os.getuid())]
    header = f"{job} {digest} {len(payload)}\n".encode()

    def state(identifier):
        done = subprocess.run([*command, "status", str(root), identifier], capture_output=True, text=True, timeout=10)
        return done.stderr.strip()

    def require_ready(identifier, sha=digest):
        return subprocess.run([*command, "require-ready", root, identifier, sha, str(len(payload))],
                              capture_output=True, timeout=35).returncode

    def connect():
        peer = socket.socket(socket.AF_UNIX)
        peer.settimeout(8)
        try:
            peer.connect("\0" + address)
            return peer
        except Exception:
            peer.close()
            raise

    initial = subprocess.Popen(listen, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        assert initial.stdout.readline().strip() == "listening"
        with connect() as peer:
            peer.sendall(header + payload[:65536])
            partial = root / "incoming/artifact.raucb"
            wait_for(lambda: partial.is_file() and partial.stat().st_size == 65536)
            pending = (history / "transfer.state").read_bytes()
            assert b" pending " in pending and not (root / "ready").exists()
            assert state(job) == "busy"
            assert require_ready(job) != 0
            initial.kill()
            initial.wait(timeout=5)
    finally:
        if initial.poll() is None:
            initial.kill()
        initial.communicate(timeout=5)

    assert state("34" * 16) == "missing" and (root / "incoming").exists()
    assert state(job) == "transfer_interrupted" and state(job) == "transfer_interrupted"
    assert {item.name for item in root.iterdir()} == {"owner.lock"}
    complete = subprocess.Popen(listen, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        assert complete.stdout.readline().strip() == "listening"
        with connect() as peer:
            peer.sendall(header + payload + b"\x01")
            peer.shutdown(socket.SHUT_WR)
            assert peer.recv(1) == b"\x00"
        for query in (f"status {job}\n".encode(), f"status {job}\nextra".encode()):
            with connect() as peer:
                peer.sendall(query)
                peer.shutdown(socket.SHUT_WR)
                assert peer.recv(1) == (b"\x01" if query.endswith(b"extra") else b"\x00")
    finally:
        if complete.poll() is None:
            complete.terminate()
        _, diagnostics = complete.communicate(timeout=8)
        assert complete.returncode == 0, diagnostics

    assert_staged(root, payload, job, digest)
    assert require_ready(job) == 0
    assert require_ready("34" * 16) != 0
    assert require_ready(job, "1" * 64) != 0
    # Reconstruct the cut after staging publication and before the matching
    # status exchange. The selected ready bytes are the actual transfer result.
    (history / "transfer.state").write_bytes(pending)
    (history / "transfer.next").write_bytes(b"incomplete")
    (history / "transfer.next").chmod(0o600)
    assert require_ready(job) != 0
    assert state(job) == "staged" and state(job) == "staged"
    assert not (history / "transfer.next").exists()
    assert_staged(root, payload, job, digest)
    artifact = root / "ready/artifact.raucb"
    artifact.chmod(0o600)
    with artifact.open("r+b") as file:
        file.write(bytes((payload[0] ^ 1,)))
    artifact.chmod(0o400)
    assert require_ready(job) != 0
    artifact.chmod(0o600)
    with artifact.open("r+b") as file:
        file.write(payload[:1])
    artifact.chmod(0o400)
    print("Tracked ingress: killed before publish, wrong-job read, restart cleanup, and pending/ready reconciliation", flush=True)


def main():
    web, runtime, updater, source = sys.argv[1:5]
    payload = Path(sys.argv[5]).read_bytes() if len(sys.argv) == 6 else bytes(range(256)) * 8192
    digest = hashlib.sha256(payload).hexdigest()
    job = "12" * 16
    with tempfile.TemporaryDirectory(prefix="rl10-ota-") as work:
        lab = Path(work)
        for name in ("web", "local", "local.transfer", "remote"):
            (lab / name).mkdir(mode=0o700)
        address = f"sbk-ota-test-{secrets.token_hex(8)}"
        log = lab / "updater.log"
        with log.open("w") as output:
            backend = subprocess.Popen([updater, "--track", "listen", str(lab / "local"), address, str(os.getuid())],
                                       stdout=subprocess.PIPE, stderr=output, text=True)
            try:
                assert backend.stdout.readline().strip() == "listening"
                gateway = Gateway(lab / "web", Path(web), Path(runtime), Path(source),
                                  "lab-1rs485-1eth", ttl=90, idle=60,
                                  ota_endpoint={"socket": address, "uid": os.getuid()})
                try:
                    check_https(gateway, updater, lab / "remote", payload, job, digest)
                    check_web(gateway, lab / "local", log, payload, job, digest)
                finally:
                    gateway.close()
            finally:
                if backend.poll() is None:
                    backend.send_signal(signal.SIGTERM)
                backend.wait(timeout=8)
                backend.stdout.close()
                assert backend.returncode == 0, log.read_text()
        check_tracking(updater, lab / "tracked", payload, job, digest)
        if os.geteuid() == 0:
            check_root_result(web, runtime, updater, source, lab, job, digest, len(payload))


def check_root_result(web, runtime, updater, source, lab, job, digest, length):
    receipts = lab / "root-receipts"
    receipts.mkdir(mode=0o700)
    (receipts / "owner.lock").touch(mode=0o600)
    address = f"sbk-ota-proof-{secrets.token_hex(8)}"
    stage = lab / "tracked"
    command = [updater, "--track", "listen", stage, address, str(os.getuid()), receipts]
    for phase in ("staged", "installed", "confirmed", "rolled_back", "wrong_release", "invalid"):
        if phase == "wrong_release":
            record = f"sbk.ota.root-receipt.v1 confirmed {job} {'1' * 64} {length} {'2' * 64}\n"
        else:
            record = f"sbk.ota.root-receipt.v1 {phase} {job} {digest} {length} {'2' * 64}\n"
        path = receipts / "result.state"
        if phase != "staged":
            path.write_text(record)
            path.chmod(0o600)
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True) as owner:
            gateway = None
            try:
                assert owner.stdout.readline().strip() == "listening"
                target = lab / f"receipt-web-{phase}"
                target.mkdir(mode=0o700)
                gateway = Gateway(target, Path(web), Path(runtime), Path(source), "lab-1rs485-1eth", ttl=90, idle=60,
                                  ota_endpoint={"socket": address, "uid": os.getuid()})
                admin = gateway.login("admin")
                route = "/api/v1/ota/status"
                status, headers, body = gateway.request(route, cookie=admin, headers={"X-OTA-Job": job})
                expected = (503, "recovery_required") if phase in ("wrong_release", "invalid") else (200, phase)
                assert (status, body.get("state"), headers.get("cache-control")) == (*expected, "no-store")
                assert gateway.request(route, cookie=admin, headers={"X-OTA-Job": "f" * 32})[0] == 404
            finally:
                if gateway is not None:
                    gateway.close()
                if owner.poll() is None:
                    owner.terminate()
                assert owner.wait(timeout=8) == 0
    print("Root receipt reader: restart per phase, exact job and artifact, malformed receipt fails closed", flush=True)


if __name__ == "__main__":
    main()
