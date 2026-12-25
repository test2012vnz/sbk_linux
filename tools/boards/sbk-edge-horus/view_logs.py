#!/usr/bin/env python3
"""Serve the Windows-side SBK Edge Horus build logs on loopback."""

import argparse
import codecs
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import socket
from urllib.parse import parse_qs, urlsplit


DEFAULT_ARTIFACTS = Path(__file__).resolve().parents[3] / "build/boards/sbk-edge-horus/artifacts"
LOG_FILES = {"build": "build.log", "detail": "buildroot-live.log"}
RUN_NAME = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,95}")
EXIT_LINE = re.compile(rb"^build_exit=(\d+)\r?$", re.MULTILINE)
CHUNK_BYTES = 64 * 1024


def child(parent, name):
    path = parent / name
    if path.resolve() != path:
        raise FileNotFoundError(name)
    return path


def summarize_run(root, run):
    logs = {}
    for kind, name in LOG_FILES.items():
        try:
            logs[kind] = child(run, name).stat().st_mtime
        except FileNotFoundError:
            pass
    if not logs:
        return None
    launch = child(root, run.name + "-launch.log")
    exit_code = None
    launched = launch.is_file()
    if launched:
        with launch.open("rb") as stream:
            stream.seek(max(0, os.fstat(stream.fileno()).st_size - 8192))
            matches = EXIT_LINE.findall(stream.read(8192))
        if matches:
            exit_code = int(matches[-1])
    published = False
    manifest = child(run, "build-manifest.json")
    if manifest.is_file():
        try:
            name = json.loads(manifest.read_text(encoding="utf-8"))["image"].get("name", "update.img")
            published = bool(RUN_NAME.fullmatch(name) and name.endswith(".img")
                             and child(run, name).is_file())
        except (OSError, ValueError, KeyError, TypeError, AttributeError):
            pass
    if exit_code not in (0, None):
        status = "failed"
    elif published or exit_code == 0:
        status = "complete"
    else:
        status = "running" if launched else "unknown"
    return {
        "id": run.name,
        "status": status,
        "exit_code": exit_code,
        "logs": logs,
        "updated": max(logs.values()),
    }


def list_runs(root):
    runs = []
    for run in root.iterdir():
        if not RUN_NAME.fullmatch(run.name) or not run.is_dir():
            continue
        try:
            summary = summarize_run(root, child(root, run.name))
        except FileNotFoundError:
            continue
        if summary is not None:
            runs.append(summary)
    return sorted(runs, key=lambda run: (run["updated"], run["id"]), reverse=True)


def read_log(path, offset, identity):
    with path.open("rb") as stream:
        info = os.fstat(stream.fileno())
        current_identity = f"{info.st_dev}:{info.st_ino}"
        reset = offset is None or identity != current_identity or offset > info.st_size
        start = max(0, info.st_size - CHUNK_BYTES) if reset else offset
        stream.seek(start)
        chunk = stream.read(CHUNK_BYTES)

    decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
    value = decoder.decode(chunk)
    consumed = len(chunk) - len(decoder.getstate()[0])
    if reset and start:
        first_line = value.find("\n")
        if first_line != -1:
            value = value[first_line + 1:]
    return {
        "text": value,
        "offset": start + consumed,
        "identity": current_identity,
        "reset": reset,
        "updated": info.st_mtime,
    }


class LogRequest(BaseHTTPRequestHandler):
    def reply(self, status, data, content_type):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(data)

    def reply_json(self, data):
        self.reply(HTTPStatus.OK, json.dumps(data).encode("utf-8"), "application/json")

    def do_GET(self):
        port = self.server.server_port
        if self.headers.get("Host") not in {f"127.0.0.1:{port}", f"localhost:{port}"}:
            self.send_error(HTTPStatus.FORBIDDEN)
            return
        route = urlsplit(self.path)
        try:
            if route.path == "/":
                self.reply(HTTPStatus.OK, self.server.page, "text/html; charset=utf-8")
            elif route.path == "/api/runs":
                self.reply_json(list_runs(self.server.artifacts))
            elif route.path == "/api/log":
                params = parse_qs(route.query, max_num_fields=8)
                name = params["run"][0]
                kind = params["kind"][0]
                if not RUN_NAME.fullmatch(name):
                    raise ValueError("Invalid run name")
                raw_offset = params.get("offset", [None])[0]
                offset = int(raw_offset) if raw_offset is not None else None
                if offset is not None and offset < 0:
                    raise ValueError("Negative offset")
                run = child(self.server.artifacts, name)
                log = child(run, LOG_FILES[kind])
                self.reply_json(read_log(log, offset, params.get("identity", [""])[0]))
            else:
                self.send_error(HTTPStatus.NOT_FOUND)
        except (KeyError, ValueError):
            self.send_error(HTTPStatus.BAD_REQUEST)
        except FileNotFoundError:
            self.send_error(HTTPStatus.NOT_FOUND)
        except OSError:
            self.send_error(HTTPStatus.SERVICE_UNAVAILABLE)

    def log_request(self, code="-", size="-"):
        if code != HTTPStatus.OK:
            super().log_request(code, size)


class LogServer(ThreadingHTTPServer):
    allow_reuse_address = False

    def __init__(self, artifacts, port):
        self.page = Path(__file__).with_name("log-viewer.html").read_bytes()
        self.artifacts = artifacts.resolve(strict=True)
        super().__init__(("127.0.0.1", port), LogRequest)

    def server_bind(self):
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=Path, default=DEFAULT_ARTIFACTS)
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()
    if not args.artifacts.is_dir():
        parser.error(f"Artifact directory not found: {args.artifacts}")
    if not 1 <= args.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    try:
        with LogServer(args.artifacts, args.port) as server:
            print(f"SBK Edge Horus logs at http://127.0.0.1:{server.server_port}/", flush=True)
            server.serve_forever()
    except OSError as error:
        parser.exit(1, f"Viewer could not start on port {args.port}: {error}\n")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
