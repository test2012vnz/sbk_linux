#!/usr/bin/env python3
"""Bounded, standalone CURVE/ZAP feasibility experiment; no product credentials."""

import argparse
import json
import os
from pathlib import Path
import secrets
import selectors
import stat
import subprocess
import tempfile
import time


class Experiment:
    def __init__(self, binary):
        self.binary = str(Path(binary).resolve())
        self.selector = selectors.DefaultSelector()
        self.children = []
        self.trace = []
        self.deadline = time.monotonic() + 80
        self.info = json.loads(subprocess.check_output([self.binary, "--info"], timeout=3))
        assert self.info["zmq_version"] == "4.3.5"
        assert self.info["sodium_version"] == "1.0.22"
        assert self.info["ipc"] == self.info["curve"] == 1 and self.info["draft"] == 0

    def spawn(self, label, *arguments):
        process = subprocess.Popen([self.binary, *map(str, arguments)], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   start_new_session=True, bufsize=0)
        child = {"label": label, "process": process, "events": [], "stderr": b"", "bytes": 0}
        self.children.append(child)
        for stream, kind in ((process.stdout, "stdout"), (process.stderr, "stderr")):
            os.set_blocking(stream.fileno(), False)
            self.selector.register(stream, selectors.EVENT_READ, (child, kind, bytearray()))
        self.wait(lambda: self.events(child, "ready"), 3, "child readiness")
        return child

    def events(self, child, kind):
        return [event for event in child["events"] if event["event"] == kind]

    def pump(self, timeout=0.02):
        assert time.monotonic() < self.deadline, "experiment deadline"
        for key, _ in self.selector.select(timeout):
            child, kind, pending = key.data
            data = os.read(key.fileobj.fileno(), 4096)
            if not data:
                self.selector.unregister(key.fileobj)
                assert not pending, "partial output record"
                continue
            child["bytes"] += len(data)
            assert child["bytes"] <= 128 * 1024, "child output budget"
            if kind == "stderr":
                child["stderr"] += data
                continue
            pending.extend(data)
            while b"\n" in pending:
                line, _, rest = pending.partition(b"\n")
                pending[:] = rest
                event = json.loads(line)
                assert isinstance(event, dict) and isinstance(event.get("event"), str)
                child["events"].append(event)
                self.trace.append({"child": child["label"], **event})
                assert len(self.trace) <= 8192, "trace budget"

    def wait(self, predicate, timeout, reason):
        deadline = time.monotonic() + timeout
        while not predicate():
            assert time.monotonic() < deadline, "timeout: " + reason
            self.pump()
            for child in self.children:
                assert not child["stderr"], "child reported a redacted failure: " + child["label"]
                if child["process"].poll() is not None:
                    assert child["process"].returncode == 0, "child exited unsuccessfully: " + child["label"]

    def observe(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.pump(min(0.02, max(0, deadline - time.monotonic())))

    def command(self, child, command, event="ack"):
        before = len(self.events(child, event))
        child["process"].stdin.write((command + "\n").encode("ascii"))
        self.wait(lambda: len(self.events(child, event)) > before, 2, command.split()[0])
        return self.events(child, event)[-1]

    def stats(self, server):
        return self.command(server, "stats", "stats")

    def monitor(self, child, code):
        return any(event["id"] == code for event in self.events(child, "monitor"))

    def rejected(self, child):
        codes = [self.info[name] for name in ("handshake_failed_auth", "handshake_failed_protocol",
                                             "handshake_failed_no_detail")]
        self.wait(lambda: any(self.monitor(child, code) for code in codes), 1.5, "handshake rejection")
        assert not self.events(child, "data"), "rejected peer received data"

    def deliver(self, server, recipients):
        nonce = secrets.token_hex(16)
        deadline = time.monotonic() + 1.5
        while not all(any(e["nonce"] == nonce for e in self.events(c, "data")) for c in recipients):
            assert time.monotonic() < deadline, "no actual fresh nonce delivery"
            self.command(server, "publish " + nonce, "published")
            self.observe(0.03)
        return nonce

    def positive(self, server, client):
        self.wait(lambda: self.monitor(client, self.info["handshake_succeeded"]), 1.5, "positive handshake")
        self.deliver(server, [client])
        auth = self.stats(server)
        assert auth["allowed"] > 0 and auth["curve"] and auth["domain_ok"]
        return auth

    def stop(self, child):
        if child.get("stopped"):
            return child["stopped"]
        process = child["process"]
        process.stdin.write(b"stop\n")
        self.wait(lambda: self.events(child, "stopped"), 3, "bounded child cleanup")
        record = self.events(child, "stopped")[-1]
        assert record["fds_before"] == record["fds_after"], "FD cleanup mismatch"
        process.wait(timeout=2)
        assert process.returncode == 0
        child["stopped"] = record
        return record

    def cleanup(self):
        for child in reversed(self.children):
            process = child["process"]
            if process.poll() is None:
                process.kill()
            process.wait(timeout=3)
            for stream in (process.stdin, process.stdout, process.stderr):
                stream.close()
        self.selector.close()


class Fixture:
    def __init__(self, experiment, label, mode="allow"):
        self.e = experiment
        self.label = label
        self.temp = tempfile.TemporaryDirectory(prefix="sbk-zap-")
        self.directory = Path(self.temp.name)
        self.directory.chmod(0o700)
        subprocess.run([self.e.binary, "--keygen", str(self.directory)], check=True, timeout=3,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        assert all(stat.S_IMODE(p.stat().st_mode) == 0o600 for p in self.directory.iterdir())
        self.clients = []
        self.server = self.e.spawn(label + ":server", "--server", self.directory, mode)

    def client(self, name, identity="allowed", mode="curve"):
        child = self.e.spawn(self.label + ":" + name, "--client", self.directory, identity, mode)
        self.clients.append(child)
        return child

    def close(self, ordered=True):
        for child in reversed(self.clients):
            self.e.stop(child)
        record = self.e.stop(self.server)
        if ordered:
            assert 0 < record["pub_closed_at"] <= record["listener_closed_at"] < record["zap_closed_at"]
        self.temp.cleanup()
        return record


def raw_outcome(e, f, peer, established=None):
    succeeded = e.info["handshake_succeeded"]
    failures = [e.info[k] for k in ("handshake_failed_auth", "handshake_failed_protocol", "handshake_failed_no_detail")]
    e.wait(lambda: any(e.monitor(peer, code) for code in [succeeded, *failures]), 1.5, "raw handshake observation")
    if e.monitor(peer, succeeded):
        e.deliver(f.server, [peer, *([established] if established else [])])
        return "handshake_and_fresh_delivery_without_allowlist"
    e.rejected(peer)
    if established:
        e.deliver(f.server, [established])
    e.observe(0.1)
    assert not e.events(peer, "data")
    return "handshake_rejected"


def run(e, results):
    for iteration in range(2):
        f = Fixture(e, "Z01-" + str(iteration))
        a = f.client("allowed")
        e.positive(f.server, a)
        f.close()
    results.append({"case": "Z01", "result": "pass", "iterations": 2})

    f = Fixture(e, "Z02", "missing")
    b = f.client("unknown", "unknown")
    outcome = raw_outcome(e, f, b)
    assert not e.stats(f.server)["zap_bound"]
    f.close(ordered=False)
    results.append({"case": "Z02", "result": "observed", "raw_outcome": outcome})

    for iteration in range(2):
        f = Fixture(e, "Z03-" + str(iteration))
        a = f.client("allowed")
        e.positive(f.server, a)
        b = f.client("unknown", "unknown")
        e.rejected(b)
        auth = e.stats(f.server)
        assert auth["denied"] > 0 and auth["last_status"] == 400 and not auth["known"]
        e.deliver(f.server, [a])
        e.observe(0.1)
        assert not e.events(b, "data")
        f.close()
    results.append({"case": "Z03", "result": "pass", "iterations": 2})

    for policy in ("error", "stall"):
        f = Fixture(e, "Z04-" + policy)
        a = f.client("established")
        e.positive(f.server, a)
        e.command(f.server, "zap_" + policy)
        b = f.client("new-known")
        e.rejected(b)
        auth = e.stats(f.server)
        assert auth["zap_bound"] and auth["requests"] >= 2
        assert (auth["errors"] > 0 and auth["last_status"] == 500) if policy == "error" else auth["stalled"] > 0
        e.deliver(f.server, [a])
        assert not e.events(b, "data")
        f.close()
    results.append({"case": "Z04", "result": "pass", "policies": ["error", "stall"]})

    f = Fixture(e, "Z05")
    a = f.client("allowed")
    e.positive(f.server, a)
    for mode in ("wrong-pin", "null", "plain"):
        b = f.client(mode, mode=mode)
        e.rejected(b)
        e.deliver(f.server, [a])
        assert not e.events(b, "data")
    f.close()
    results.append({"case": "Z05", "result": "pass", "modes": ["wrong-pin", "null", "plain"]})

    f = Fixture(e, "Z06")
    a = f.client("established")
    e.positive(f.server, a)
    e.command(f.server, "zap_missing")
    b = f.client("new-unknown", "unknown")
    outcome = raw_outcome(e, f, b, a)
    assert not e.stats(f.server)["zap_bound"]
    f.close(ordered=False)
    results.append({"case": "Z06", "result": "observed", "raw_new_peer": outcome,
                    "established_peer": "fresh_delivery_continued"})

    for iteration in range(2):
        f = Fixture(e, "Z07-" + str(iteration))
        a = f.client("established")
        e.positive(f.server, a)
        e.command(f.server, "zap_stall")
        b = f.client("unknown", "unknown")
        e.rejected(b)
        assert e.stats(f.server)["stalled"] > 0
        e.command(f.server, "controller_stop")
        c = f.client("after-close", "unknown")
        e.wait(lambda: e.monitor(c, e.info["closed"]) or e.monitor(c, e.info["disconnected"]),
               1.5, "closed endpoint observation")
        published = e.command(f.server, "publish " + secrets.token_hex(16), "published")
        assert not published["open"] and not published["queued"]
        e.observe(0.15)
        assert not e.events(b, "data") and not e.events(c, "data")
        f.close()
    results.append({"case": "Z07", "result": "pass", "iterations": 2,
                    "ordering": "listener CLOSED observed before ZAP stop"})

    f = Fixture(e, "Z08")
    plateaus = []
    for iteration in range(3):
        a = f.client("allowed-" + str(iteration))
        e.positive(f.server, a)
        b = f.client("unknown-" + str(iteration), "unknown")
        e.rejected(b)
        e.deliver(f.server, [a])
        assert not e.events(b, "data")
        e.stop(b)
        e.stop(a)
        e.observe(0.05)
        plateaus.append(e.stats(f.server)["fds"])
        if iteration < 2:
            e.command(f.server, "reset")
    assert len(set(plateaus)) == 1, "FD growth across resets"
    record = f.close()
    results.append({"case": "Z08", "result": "pass", "cycles": 3, "idle_fd_plateaus": plateaus,
                    "final_fd_baseline": record["fds_before"], "final_fds": record["fds_after"]})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    results = []
    started = time.monotonic()
    experiment = None
    report = {"schema_version": 1, "scope": "native standalone auth spike; no production claim", "cases": results}
    exit_code = 1
    try:
        experiment = Experiment(args.binary)
        report["runtime"] = experiment.info
        run(experiment, results)
        report["gate"] = "pass_for_auth_design_only"
        exit_code = 0
    except (AssertionError, OSError, ValueError, subprocess.SubprocessError) as error:
        report["gate"] = "failed_or_inconclusive"
        report["error"] = str(error)
    finally:
        if experiment:
            experiment.cleanup()
            report["trace"] = experiment.trace
            report["child_count"] = len(experiment.children)
            report["all_children_reaped"] = all(c["process"].poll() is not None for c in experiment.children)
            report["peak_reported_fds"] = max((event.get("fds", 0) for event in experiment.trace), default=0)
        report["duration_seconds"] = round(time.monotonic() - started, 3)
        output = Path(args.output)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({key: value for key, value in report.items() if key != "trace"}, indent=2))
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
