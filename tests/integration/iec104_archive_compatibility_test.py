"""Exercise an explicitly supplied, frozen pre-lineage Connector on a new DB.

This is a native LAB test, not an OTA installer or an automatic legacy adoption.
Usage: python3 -B FILE CURRENT_CONNECTOR LEGACY_CONNECTOR [REPORT_JSON]
"""

from contextlib import closing
import hashlib
import json
from pathlib import Path
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

from iec104_connector_test import read_event, stop_child

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "qemu"))
from nb03_iec104_master import Peer


class Connector:
    def __init__(self, binary, config):
        self.child = subprocess.Popen([binary, str(config), "--fixture-stdin"],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, bufsize=0)
        try:
            assert read_event(self.child, "connector_ready")["archive_faults"] == 0
        except BaseException:
            stop_child(self.child)
            raise

    def __enter__(self):
        return self

    def __exit__(self, *_):
        stop_child(self.child)

    def send(self, value, expected):
        self.child.stdin.write(json.dumps(value).encode() + b"\n")
        return read_event(self.child, expected)

    def stats(self):
        result = self.send({"mode": "iec104_archive_stats"}, "iec104_archive_stats")
        assert result["faults"] == 0, result
        return result

    def wait(self, predicate):
        deadline = time.monotonic() + 4
        while True:
            result = self.stats()
            if predicate(result):
                return result
            assert time.monotonic() < deadline, result
            time.sleep(0.02)

    def publish(self, value):
        now = time.monotonic_ns()
        frame = {"mode": "publish", "projection": {"epoch": [2] + [0] * 15,
            "site_revision": 1, "sequence": 1, "captured_ns": now, "max_age_ms": 5000,
            "max_skew_ms": 500, "fields": [[0, None, None, None] for _ in range(12)],
            "limit": [0, None, None, None], "fault": False, "enable_applied": False}}
        frame["projection"]["fields"][0] = [1, value, now, now]
        assert self.send(frame, "connector_published")["sequence"] == 1

    def stop(self):
        self.child.stdin.write(b"quit\n")
        read_event(self.child, "connector_stopped")
        assert self.child.wait(timeout=3) == 0


def main(current, legacy, report=None):
    result = {"current_sha256": hashlib.sha256(Path(current).read_bytes()).hexdigest(),
              "legacy_sha256": hashlib.sha256(Path(legacy).read_bytes()).hexdigest()}
    assert result["current_sha256"] != result["legacy_sha256"], "supply a frozen old executable"
    with tempfile.TemporaryDirectory(prefix="sbk-archive-compat-") as directory:
        root = Path(directory)
        database = root / "archive.db"
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        config = {"schema_version": 1, "fixture_utc_ms": 1788393600000, "iec104": {
            "address": "127.0.0.1", "lan_interface": "lo", "port": port, "common_address": 4660,
            "profile": "evn.2026-v1", "utc_offset_minutes": 420, "period_ms": 100, "max_clients": 1,
            "archive": {"path": str(database), "identity": [1] + [0] * 15,
                        "replay_address": "127.0.0.1", "max_records": 128, "max_db_pages": 64,
                        "retention_ms": 864000000, "fixture_capture_ms": 80, "fixture_flush_ms": 40}}}
        path = root / "connector.json"
        path.write_text(json.dumps(config))
        with Connector(current, path) as owner:
            lineage = owner.stats()["lineage"]
            assert lineage["format"] == 1 and lineage["origin"] == "created" and lineage["operation"] is None
            assert len(lineage["branch"]) == 32 and int(lineage["branch"], 16) != 0
            owner.publish(2.5)
            before = owner.wait(lambda value: value["last_sequence"] > 0)
            owner.stop()
        with Connector(legacy, path) as owner:
            assert "lineage" not in owner.stats(), "legacy executable already knows lineage"
            owner.publish(3.5)
            after = owner.wait(lambda value: value["last_sequence"] > before["last_sequence"])
            with socket.create_connection(("127.0.0.1", port), timeout=4) as connection:
                peer = Peer(connection)
                peer.set_started(True)
                sample = peer.asdu(1, 36)
                assert struct.unpack_from("<f", sample, 9)[0] == 2.5, sample.hex()
                owner.wait(lambda value: value["cursor"] >= 1)
                peer.set_started(False)
            owner.stop()
        with closing(sqlite3.connect(database)) as db:
            assert db.execute("PRAGMA user_version").fetchone() == (1,)
            branch, cursor, last = db.execute("SELECT sbk_lineage_id,cursor,last_seq FROM station").fetchone()
            assert branch.hex() == lineage["branch"] and cursor >= 1 and last >= after["last_sequence"]
            assert any(struct.unpack_from("<f", row[0])[0] == 3.5 for row in db.execute("SELECT payload FROM sample"))
        with Connector(current, path) as owner:
            reopened = owner.stats()
            assert reopened["lineage"] == lineage and reopened["cursor"] == cursor and reopened["last_sequence"] == last
            owner.stop()
        result.update(new_old_new=True, old_capture_value=3.5, old_replay_value=2.5,
                      cursor_after_old=cursor, last_sequence_after_old=last, lineage=lineage)

        # Actual old writer creates a second, genuinely unannotated DB. Opening
        # it with the new executable must preserve legacy-unverified status.
        database.unlink()
        with Connector(legacy, path) as owner:
            owner.publish(4.5)
            owner.wait(lambda value: value["last_sequence"] > 0)
            owner.stop()
        with Connector(current, path) as owner:
            assert owner.stats()["lineage"] is None
            with socket.create_connection(("127.0.0.1", port), timeout=4) as connection:
                peer = Peer(connection)
                peer.set_started(True)
                sample = peer.asdu(1, 36)
                assert struct.unpack_from("<f", sample, 9)[0] == 4.5
                owner.wait(lambda value: value["cursor"] >= 1)
                peer.set_started(False)
            assert owner.stats()["lineage"] is None
            owner.stop()
        result["actual_legacy_read_and_replay_without_adoption"] = True
    if report:
        Path(report).write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main(*sys.argv[1:])
