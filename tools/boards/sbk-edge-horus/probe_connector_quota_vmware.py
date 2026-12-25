#!/usr/bin/env python3
"""Measure quota counters via the signed Connector's fixture input on a private DB."""

import argparse
from contextlib import closing
import hashlib
import json
from pathlib import Path
import re
import socket
import sqlite3
import subprocess
import time


CONNECTOR_SHA256 = "5127df552c22c2c23b1d84531804db1fb59973d0808820bc8d1d653c0f0bda8b"
STATION_HEX = "01000000000000000000000000000000"


def records(database):
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        if db.execute("PRAGMA quick_check").fetchone() != ("ok",):
            raise ValueError("Archive database integrity failed")
        fields = db.execute("SELECT seq,utc_ms,offset_min,valid,hex(payload) FROM sample ORDER BY seq").fetchall()
        return len(fields), hashlib.sha256(json.dumps(fields, separators=(",", ":")).encode()).hexdigest()


def read_event(path, event, timeout=5, predicate=lambda value: True):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for line in path.read_text().splitlines():
            try:
                value = json.loads(line)
            except json.JSONDecodeError:
                continue
            if value.get("event") == event and predicate(value):
                return value
        time.sleep(0.04)
    raise TimeoutError(f"Connector did not report {event}")


def send(child, frame):
    child.stdin.write(json.dumps(frame).encode() + b"\n")
    child.stdin.flush()


def probe(args):
    if hashlib.sha256(args.connector.read_bytes()).hexdigest() != CONNECTOR_SHA256:
        raise ValueError("Expected the Connector from the two signed bundles")
    root = args.output.resolve()
    root.mkdir(mode=0o700)
    database = root / "archive.db"
    conf = root / "connector.json"
    count = 256 if args.archive else 255
    station = args.station if args.archive else STATION_HEX
    if args.archive:
        with (closing(sqlite3.connect(args.archive.resolve(strict=True).as_uri() + "?mode=ro", uri=True)) as source,
              closing(sqlite3.connect(database)) as copy):
            source.backup(copy)
        before = records(database)
        if before[0] != count:
            raise ValueError("Expected a snapshot with 256 IEC104 records")
    with socket.socket() as port:
        port.bind(("127.0.0.1", 0))
        address = port.getsockname()[1]
    conf.write_text(json.dumps({"schema_version": 1, "fixture_utc_ms": int(time.time() * 1000), "iec104": {
        "address": "127.0.0.1", "lan_interface": "lo", "port": address, "common_address": 4660,
        "profile": "evn.2026-v1", "utc_offset_minutes": 420, "period_ms": 100, "max_clients": 1,
        "archive": {"path": str(database), "identity": list(bytes.fromhex(station)), "replay_address": "127.0.0.1",
                    "max_records": 256, "max_db_pages": 128, "retention_ms": 864_000_000,
                    "fixture_capture_ms": 100, "fixture_flush_ms": 750}}}))
    command = [args.qemu, "-cpu", "cortex-a53", "-L", args.sysroot, args.connector, conf, "--fixture-stdin"]
    for phase in (("quota",) if args.archive else ("initialize", "quota")):
        log = root / (phase + ".log")
        with log.open("xb") as stream, subprocess.Popen(command, stdin=subprocess.PIPE, stdout=stream,
                                                          stderr=subprocess.STDOUT) as child:
            try:
                ready = read_event(log, "connector_ready")
                if ready["archive_faults"]:
                    raise ValueError("Connector started with a fault")
                if phase == "quota":
                    now = time.monotonic_ns()
                    fields = [[1, 2.5, now, now]] + [[0, None, None, None] for _ in range(11)]
                    send(child, {"mode": "publish", "projection": {"epoch": [2] + [0] * 15, "site_revision": 1,
                        "sequence": 1, "captured_ns": now, "max_age_ms": 5000, "max_skew_ms": 5000,
                        "fields": fields, "limit": [0, None, None, None], "fault": False, "enable_applied": False}})
                    read_event(log, "connector_published")
                    for _ in range(25):
                        send(child, {"mode": "iec104_archive_stats"})
                        time.sleep(0.1)
                    stats = read_event(log, "iec104_archive_stats", predicate=lambda value: value.get("record_limit_reached") is True)
                    if (stats["faults"], stats["records"], stats["cursor"], stats["expired"], stats["quota_observed"]) != (0, count, 0, 0, True):
                        raise ValueError(f"Unexpected quota report: {stats}")
                child.stdin.write(b"quit\n")
                child.stdin.flush()
                if child.wait(timeout=5):
                    raise ValueError("Connector fixture exited with an error")
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)
        if phase == "initialize":
            subprocess.run([args.seed_tool, "seed", database, STATION_HEX, "4660", "255"], check=True, timeout=15)
            before = records(database)
    after = records(database)
    if before != after or after[0] != count:
        raise ValueError("Connector fixture changed the original pending records")
    print(json.dumps({"connector_sha256": CONNECTOR_SHA256, "stats": stats, "original_rows_sha256": after[1]}, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("qemu", "sysroot", "connector", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--seed-tool", type=Path)
    parser.add_argument("--archive", type=Path, help="Copy and audit a full 256-record SQLite snapshot")
    parser.add_argument("--station", help="Archive identity from the signed Connector configuration, in hex")
    args = parser.parse_args()
    if args.archive:
        if args.seed_tool or not args.station or not re.fullmatch(r"[0-9a-f]{32}", args.station):
            parser.error("--archive requires --station and excludes --seed-tool")
    elif not args.seed_tool or args.station:
        parser.error("a new archive requires --seed-tool")
    probe(args)
