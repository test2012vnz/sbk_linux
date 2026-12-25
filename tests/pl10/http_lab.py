"""Loopback test bridge for the Manager C++ reader, with fixture-only sessions.

The product HTTP boundary is reserved for Drogon. This harness has no install
rule and its generated session tokens are supplied by the native test fixture.
"""
from dataclasses import dataclass, field
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from queue import Empty, Full, Queue
import select
import subprocess
from threading import BoundedSemaphore, Event, Lock, Thread
import time


def unavailable(code, status=503):
    return {"status": status, "body": {"schema_version": 1, "state": "unavailable",
                                       "snapshot": None, "error": {"code": code}}}


@dataclass
class ReadJob:
    end: float
    ready: Event = field(default_factory=Event)
    result: dict = field(default_factory=lambda: unavailable("request_deadline", 504))


class ReaderPipe:
    def __init__(self, executable, endpoint, keys, profile):
        self.process = subprocess.Popen([str(executable), str(endpoint), str(keys), profile],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, bufsize=0)
        self.jobs = Queue(maxsize=4)
        self.closing = Event()
        self.failed = False
        assert self.line(5)["event"] == "listening"
        self.thread = Thread(target=self.work, daemon=True)
        self.thread.start()

    def line(self, timeout):
        if not select.select([self.process.stdout], [], [], timeout)[0]:
            raise TimeoutError("Manager reader pipe deadline")
        line = self.process.stdout.readline(128 * 1024 + 4096)
        if not line.endswith(b"\n"):
            raise ValueError("Manager reader output limit")
        return json.loads(line)

    def work(self):
        while not self.closing.is_set():
            try:
                job = self.jobs.get(timeout=0.05)
            except Empty:
                continue
            try:
                if self.failed or self.closing.is_set():
                    job.result = unavailable("runtime_unavailable")
                elif time.monotonic() < job.end:
                    self.process.stdin.write(b"read\n")
                    self.process.stdin.flush()
                    job.result = self.line(max(0.001, job.end - time.monotonic()))
                    if time.monotonic() >= job.end:
                        job.result = unavailable("request_deadline", 504)
            except (OSError, ValueError, TimeoutError):
                self.failed = True
                job.result = unavailable("runtime_unavailable")
            finally:
                job.ready.set()

    def read(self):
        job = ReadJob(time.monotonic() + 0.5)
        try:
            self.jobs.put_nowait(job)
        except Full:
            return unavailable("rate_limited", 429)
        job.ready.wait(max(0, job.end - time.monotonic()))
        return job.result if job.ready.is_set() else unavailable("request_deadline", 504)

    def close(self):
        self.closing.set()
        self.thread.join(timeout=1)
        assert not self.thread.is_alive()
        if self.process.poll() is None:
            self.process.stdin.write(b"quit\n")
            self.process.stdin.flush()
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=3)
        for stream in (self.process.stdin, self.process.stdout, self.process.stderr):
            stream.close()


class LabHttp:
    def __init__(self, reader, web, permissions):
        self.reader, self.web, self.permissions = reader, Path(web), permissions
        self.slots = BoundedSemaphore(4)
        self.rate_lock, self.rates = Lock(), {}
        owner = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass  # Cookies/tokens and request lines are never logged.

            def setup(self):
                super().setup()
                self.connection.settimeout(1)

            def reply(self, result):
                payload = json.dumps(result["body"], separators=(",", ":")).encode()
                self.send_response(result["status"])
                self.send_header("Content-Type", "application/json")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(payload)))
                if result["status"] == 405:
                    self.send_header("Allow", "GET")
                if result["status"] == 429:
                    self.send_header("Retry-After", "1")
                self.end_headers()
                if self.command != "HEAD":
                    self.wfile.write(payload)

            def do_GET(self):
                try:
                    if self.path in ("/", "/web.html"):
                        data = owner.web.read_bytes()
                        self.send_response(200)
                        self.send_header("Content-Type", "text/html; charset=utf-8")
                        self.send_header("Content-Length", str(len(data)))
                        self.end_headers()
                        self.wfile.write(data)
                        return
                    if self.path.partition("?")[0] != "/api/v1/hardware/capabilities":
                        self.send_error(404)
                        return
                    cookies = SimpleCookie()
                    cookies.load(self.headers.get("Cookie", ""))
                    token = cookies.get("sbk_pl10_lab")
                    role = owner.permissions.get(token.value) if token else None
                    if role is None:
                        self.reply(unavailable("unauthenticated", 401))
                        return
                    if not role:
                        self.reply(unavailable("forbidden", 403))
                        return
                    if "?" in self.path or self.headers.get("Content-Length", "0") != "0" or self.headers.get("Transfer-Encoding"):
                        self.reply(unavailable("bad_request", 400))
                        return
                    now = time.monotonic()
                    with owner.rate_lock:
                        credits, before = owner.rates.get(token.value, (2.0, now))
                        credits = min(2.0, credits + (now - before) * 2)
                        owner.rates[token.value] = (max(0, credits - 1), now)
                    if credits < 1 or not owner.slots.acquire(blocking=False):
                        self.reply(unavailable("rate_limited", 429))
                        return
                    try:
                        self.reply(owner.reader.read())
                    finally:
                        owner.slots.release()
                except (BrokenPipeError, ConnectionResetError, TimeoutError):
                    pass

            def other(self):
                self.reply(unavailable("method_not_allowed", 405))

            do_POST = do_PUT = do_DELETE = do_PATCH = do_HEAD = do_OPTIONS = other

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.url = f"http://127.0.0.1:{self.server.server_port}"

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)
