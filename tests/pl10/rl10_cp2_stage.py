#!/usr/bin/env python3
"""Publish the same pinned, signed B1 via both real RL10 ingress paths."""
import argparse
import hashlib
import http.server
import json
import os
from pathlib import Path
import secrets
import select
import signal
import ssl
import subprocess
import tempfile
import threading

from https_test import Gateway
from ota_ingress_test import web_upload


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def stage(args):
    bundle = args.bundle.resolve(strict=True)
    actual = sha(bundle)
    size = bundle.stat().st_size
    if actual != args.sha256 or size != args.bytes or not 1 <= size <= 512 * 1024 * 1024:
        raise ValueError("signed input must match the pinned release")
    output = args.output.absolute()
    if output.parent.resolve() != output.parent:
        raise ValueError("private output must use a canonical parent")
    output.mkdir(mode=0o700)
    report = {}
    token = f"sbk-rl10-cp2-{secrets.token_hex(8)}"
    for leaf in ("https", "web"):
        (output / leaf).mkdir(mode=0o700)
    with tempfile.TemporaryDirectory(prefix="rl10-cp2-gateway-") as temp:
        with (output / "updater.log").open("w") as log:
            backend = subprocess.Popen([str(args.updater), "listen", str(output / "web"), token, str(os.getuid())],
                                       stdout=subprocess.PIPE, stderr=log, bufsize=0)
            try:
                if not select.select([backend.stdout], [], [], 8)[0] or backend.stdout.readline(32) != b"listening\n":
                    raise RuntimeError("updater did not listen")
                gateway = Gateway(Path(temp), args.manager, args.runtime, args.source,
                                  "lab-1rs485-1eth", ttl=90, idle=60,
                                  ota_endpoint={"socket": token, "uid": os.getuid()})
                try:
                    request_log = []

                    class Source(http.server.BaseHTTPRequestHandler):
                        def log_message(self, *_):
                            pass

                        def do_GET(self):
                            if self.path != "/B1.raucb" or self.headers.get("Range"):
                                self.send_error(400)
                                return
                            request_log.append("full_body")
                            self.send_response(200)
                            self.send_header("Content-Length", str(size))
                            self.end_headers()
                            with bundle.open("rb") as stream:
                                while chunk := stream.read(65536):
                                    self.wfile.write(chunk)

                    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Source) as server:
                        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                        context.load_cert_chain(gateway.root / "tls.pem", gateway.root / "tls.key")
                        server.socket = context.wrap_socket(server.socket, server_side=True)
                        worker = threading.Thread(target=server.serve_forever)
                        worker.start()
                        try:
                            command = [str(args.updater), "fetch", str(output / "https"), "b" * 32, actual,
                                       str(size), str(gateway.root / "ca.pem")]
                            fetched = subprocess.run(command, input=f"https://localhost:{server.server_port}/B1.raucb\n",
                                                     text=True, capture_output=True, timeout=75)
                            if fetched.returncode != 0 or fetched.stderr.strip() != "staged" or request_log != ["full_body"]:
                                raise RuntimeError("HTTPS did not publish the complete staged bundle")
                            report["https"] = {"transport_result": "staged", "range_used": False}
                        finally:
                            server.shutdown()
                            worker.join(timeout=5)

                    headers = {"Origin": gateway.origin, "Content-Type": "application/octet-stream",
                               "X-OTA-Job": "b" * 32, "X-OTA-Sha256": actual, "Content-Length": str(size)}
                    with bundle.open("rb") as stream:
                        status, body = web_upload(gateway, gateway.login("admin"), headers, stream)
                    if status != 201 or body != {"state": "staged"}:
                        raise RuntimeError(f"Web did not publish the staged bundle, status {status}")
                    report["web"] = {"transport_result": "staged", "http_status": status}
                finally:
                    gateway.close()
            finally:
                if backend.poll() is None:
                    backend.send_signal(signal.SIGTERM)
                if backend.wait(timeout=8) != 0:
                    raise RuntimeError("updater listener did not exit cleanly")
                backend.stdout.close()
    identity = {"format": "sbk.edge.staged-artifact.v1", "job": "b" * 32, "sha256": actual, "bytes": size}
    for channel in ("https", "web"):
        ready = output / channel / "ready"
        if json.loads((ready / "identity.json").read_text()) != identity or sha(ready / "artifact.raucb") != actual:
            raise ValueError("published staging differs from the signed source bundle")
        report[channel]["identity"] = identity
    (output / "stage-report.json").write_text(json.dumps(report, sort_keys=True) + "\n")
    return report


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("manager", "runtime", "updater", "source", "bundle", "output"):
        parser.add_argument("--" + arg, type=Path, required=True)
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--bytes", type=int, required=True)
    print(json.dumps(stage(parser.parse_args()), sort_keys=True), flush=True)
