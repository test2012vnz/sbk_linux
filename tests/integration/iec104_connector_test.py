"""Exercise Connector config validation, projection freshness, and live capture to SQLite."""

import json
from contextlib import ExitStack, closing
from pathlib import Path
import select
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "qemu"))
from nb03_iec104_master import Peer


def read_event(child, expected, timeout=4):
    assert select.select([child.stdout], [], [], timeout)[0], expected
    data = json.loads(child.stdout.readline())
    assert data["event"] == expected, data
    return data


def stop_child(child):
    if child.poll() is None:
        child.kill()
    child.communicate(timeout=3)


def main(binary, runtime_binary=None, hardware=None):
    with tempfile.TemporaryDirectory(prefix="sbk-connector-") as directory, ExitStack() as cleanups:
        root = Path(directory)
        database = root / "archive.db"
        config_path = root / "connector.json"
        with socket.socket() as port_probe:
            port_probe.bind(("127.0.0.1", 0))
            port = port_probe.getsockname()[1]
        config = {"schema_version": 1, "fixture_utc_ms": 1788393600000, "iec104": {
            "address": "127.0.0.2", "lan_interface": "lo", "port": port, "common_address": 4660,
            "profile": "evn.2026-v1", "utc_offset_minutes": 420, "period_ms": 100, "max_clients": 1,
            "archive": {"path": str(database), "identity": [1] + [0] * 15, "replay_address": "127.0.0.1",
                        "max_records": 16, "max_db_pages": 64, "retention_ms": 864000000,
                        "fixture_capture_ms": 80, "fixture_flush_ms": 40}}}
        runtime = None
        if runtime_binary:
            endpoint, keys = root / "rpc", root / "keys"
            endpoint.mkdir(mode=0o700)
            keys.mkdir(mode=0o700)
            for action in ("keys", "telemetry-key"):
                subprocess.run([runtime_binary, action, str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)
            def start_runtime():
                process = subprocess.Popen([runtime_binary, "serve-256mib-telemetry", str(endpoint), str(keys), hardware],
                                           stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
                cleanups.callback(stop_child, process)
                read_event(process, "listening")
                process.stdin.write(b"start\n")
                assert read_event(process, "runtime_started")["started"]
                return process

            runtime = start_runtime()
            config["runtime_ipc"] = {"endpoint_directory": str(endpoint), "secret_key_file": str(keys / "connector.secret"),
                                     "public_key_file": str(keys / "connector.public"), "server_key_file": str(keys / "server.public")}
        config_path.write_text(json.dumps(config))
        command = [binary, str(config_path), "--fixture-stdin"]
        wrong_address = subprocess.run(command, input=b"quit\n", capture_output=True, timeout=5)
        assert wrong_address.returncode == 1 and not database.exists(), wrong_address
        config["iec104"]["address"] = "127.0.0.1"
        config_path.write_text(json.dumps(config))
        child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        try:
            def event(expected):
                return read_event(child, expected)

            def send(value, expected):
                child.stdin.write(json.dumps(value, separators=(",", ":")).encode() + b"\n")
                return event(expected)

            assert event("connector_ready")["archive_faults"] == 0
            now = time.monotonic_ns()
            frame = {"mode": "publish", "projection": {"epoch": [2] + [0] * 15, "site_revision": 1, "sequence": 1,
                "captured_ns": now - 2_000_000_000, "max_age_ms": 1000, "max_skew_ms": 500,
                "fields": [[0, None, None, None] for _ in range(12)], "limit": [0, None, None, None],
                "fault": False, "enable_applied": False}}
            send(frame, "connector_rejected")
            frame["projection"].update(captured_ns=now)
            frame["projection"]["fields"][0] = [1, 2.5, now, now]
            if runtime:
                offer = b"telemetry " + json.dumps(frame["projection"], separators=(",", ":")).encode() + b"\n"
                runtime.stdin.write(offer)
                assert read_event(runtime, "telemetry_offered")["published"]
                runtime.stdin.write(offer)
                assert not read_event(runtime, "telemetry_offered")["published"]
                send(frame, "connector_rejected")
            else:
                assert send(frame, "connector_published")["sequence"] == 1
                send(frame, "connector_rejected")
            deadline = time.monotonic() + 2
            while True:
                status = send({"mode": "iec104_archive_stats"}, "iec104_archive_stats")
                assert status["faults"] == 0 and status["cursor"] == 0, status
                lineage = status["lineage"]
                assert lineage["format"] == 1 and lineage["origin"] == "created" and lineage["operation"] is None
                assert len(lineage["branch"]) == 32 and int(lineage["branch"], 16) != 0
                if status["last_sequence"] > 0:
                    break
                assert time.monotonic() < deadline, status
                time.sleep(0.02)
            if runtime:
                def active_power():
                    with socket.create_connection(("127.0.0.1", port), timeout=2) as connection:
                        peer = Peer(connection)
                        peer.set_started(True)
                        peer.gi(config["iec104"]["common_address"])
                        data = peer.asdu(20, 13)
                        return struct.unpack_from("<fB", data, 9)

                assert active_power() == (2.5, 0)
                def telemetry_status():
                    return send({"mode": "iec104_stats"}, "iec104_stats")

                def wait_status(predicate, timeout=4):
                    deadline = time.monotonic() + timeout
                    while True:
                        status = telemetry_status()
                        if predicate(status):
                            return status
                        assert time.monotonic() < deadline, status
                        time.sleep(0.02)

                # Keep the original capture fresh while forcing the client's own
                # clock to fail. Reconnecting alone must not republish sequence 2.
                now = time.monotonic_ns()
                frame["projection"].update(captured_ns=now, sequence=2, max_age_ms=5000)
                frame["projection"]["fields"][0] = [1, 2.5, now, now]
                runtime.stdin.write(b"telemetry " + json.dumps(frame["projection"]).encode() + b"\n")
                assert read_event(runtime, "telemetry_offered")["published"]
                wait_status(lambda status: status["ipc_sequence"] == 2)
                send({"mode": "runtime_fixture_clock", "state": "unavailable"}, "connector_fixture_clock")
                wait_status(lambda status: status["ipc_restart_pending"])
                assert active_power() == (0, 0x80)
                send({"mode": "runtime_fixture_clock", "state": "normal"}, "connector_fixture_clock")
                reconnected = wait_status(lambda status: status["ipc_restarts"] >= 1 and not status["ipc_restart_pending"])
                assert reconnected["ipc_sequence"] == 2 and reconnected["ipc_epoch_changes"] == 0
                assert active_power() == (0, 0x80)
                # Runtime still owns the previous principal session for up to 5 s.
                # Allow headroom before starting the new capture's freshness window.
                time.sleep(0.5)
                now = time.monotonic_ns()
                frame["projection"].update(captured_ns=now, sequence=3)
                frame["projection"]["fields"][0] = [1, 2.5, now, now]
                runtime.stdin.write(b"telemetry " + json.dumps(frame["projection"]).encode() + b"\n")
                assert read_event(runtime, "telemetry_offered")["published"]
                before = wait_status(lambda status: status["ipc_sequence"] == 3, timeout=8)
                assert active_power() == (2.5, 0)
                assert before["ipc_epoch_changes"] == 0, before
                runtime.kill()
                assert runtime.wait(timeout=3) != 0
                deadline = time.monotonic() + 4
                while active_power() != (0, 0x80):
                    assert time.monotonic() < deadline, "stopped Runtime kept GOOD telemetry"
                    time.sleep(0.05)
                assert child.poll() is None
                runtime = start_runtime()
                now = time.monotonic_ns()
                frame["projection"].update(captured_ns=now, sequence=1, max_age_ms=5000)
                frame["projection"]["fields"][0] = [1, 3.5, now, now]
                runtime.stdin.write(b"telemetry " + json.dumps(frame["projection"]).encode() + b"\n")
                assert read_event(runtime, "telemetry_offered")["published"]
                deadline = time.monotonic() + 4
                while True:
                    after = send({"mode": "iec104_stats"}, "iec104_stats")
                    if after["ipc_epoch_changes"] == 1:
                        break
                    assert time.monotonic() < deadline, after
                    time.sleep(0.025)
                assert after["ipc_updates"] > before["ipc_updates"] and after["ipc_sequence"] == 1, after
                assert active_power() == (3.5, 0)
            child.stdin.write(b"quit\n")
            event("connector_stopped")
            assert child.wait(timeout=3) == 0
        finally:
            stop_child(child)
        with closing(sqlite3.connect(database)) as db:
            assert db.execute("SELECT sbk_lineage_id FROM station").fetchone()[0].hex() == lineage["branch"]
            sequence, bitmap, payload = db.execute("SELECT seq,valid,payload FROM sample ORDER BY seq LIMIT 1").fetchone()
            assert sequence == 1 and bitmap == 1 and struct.unpack_from("<f", payload)[0] == 2.5
        if runtime:
            for fault, restarts in (("unavailable", 4), ("different_namespace", 0)):
                failed = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
                try:
                    read_event(failed, "connector_ready")
                    start = time.monotonic()
                    failed.stdin.write(json.dumps({"mode": "runtime_fixture_clock", "state": fault}).encode() + b"\n")
                    read_event(failed, "connector_fixture_clock")
                    failure = read_event(failed, "connector_ipc_failed", timeout=8)
                    assert failure["channel"] == "runtime" and failure["restarts"] == restarts, failure
                    assert failed.wait(timeout=3) == 1
                    if restarts:
                        assert time.monotonic() - start >= 3.75
                finally:
                    stop_child(failed)
            runtime.stdin.write(b"quit\n")
            assert read_event(runtime, "stopped")["runtime_stopped"]
            assert runtime.wait(timeout=3) == 0


if __name__ == "__main__":
    main(*sys.argv[1:])
