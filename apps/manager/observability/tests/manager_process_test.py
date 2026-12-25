"""Opt-in Manager process projection; all paths and identities are lab-only."""

import json
import os
import pathlib
import select
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest


LAB = pathlib.Path(sys.argv.pop(1)).resolve()
SOURCE_FIXTURES = pathlib.Path(sys.argv.pop(1)).resolve()


class ManagerJournalFixture(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="sbk-op02-process-")
        self.addCleanup(self.work.cleanup)
        self.base = pathlib.Path(self.work.name)
        self.endpoint, self.keys, self.store, self.journal, self.fixtures = (
            self.base / name for name in ("ipc", "keys", "config", "journal", "fixtures")
        )
        for path in (self.endpoint, self.keys, self.store, self.journal, self.fixtures):
            path.mkdir(mode=0o700)
        for source, target in (("lab-2eth.hardware.json", "lab-2eth.hardware.json"),
                               ("site.json", "site.json"),
                               ("network-2eth.json", "network-2eth.json"),
                               ("network-v2-2eth.json", "network-enabled.json")):
            shutil.copyfile(SOURCE_FIXTURES / source, self.fixtures / target)
        subprocess.run([str(LAB), "keys", str(self.keys)], check=True, timeout=5,
                       stdout=subprocess.DEVNULL)

    def child(self, *arguments):
        process = subprocess.Popen([str(LAB), *map(str, arguments)], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(self.cleanup, process)
        return process

    @staticmethod
    def cleanup(process):
        if process.poll() is None:
            process.kill()
        process.communicate(timeout=3)

    def line(self, process, expected, timeout=8):
        self.assertTrue(select.select([process.stdout], [], [], timeout)[0], expected)
        raw = process.stdout.readline()
        self.assertTrue(raw, (expected, process.poll()))
        value = json.loads(raw)
        self.assertEqual(value["event"], expected, value)
        return value

    @staticmethod
    def send(process, command):
        process.stdin.write(command + "\n")
        process.stdin.flush()

    def manager(self, time_policy=None):
        arguments = (self.endpoint, self.keys, self.store, self.fixtures, self.journal)
        child = (self.child("serve-observability-time", *arguments, time_policy)
                 if time_policy else self.child("serve-observability", *arguments))
        self.line(child, "listening")
        return child

    def wait_written(self, manager, expected):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            self.send(manager, "op02-status")
            status = self.line(manager, "op02_status")
            if status["written"] == expected:
                return status
            time.sleep(0.02)
        self.fail("journal did not record expected confirmation")

    def apply_network(self, manager, mode="network"):
        network = self.child(mode, self.endpoint, self.keys)
        self.line(network, "registered")
        self.send(manager, "apply")
        self.assertTrue(self.line(manager, "apply")["accepted"])
        self.line(network, "receipt")
        return network

    def close_network(self, network):
        self.send(network, "close")
        self.line(network, "closed")
        self.assertEqual(network.wait(timeout=3), 0)

    def confirm(self, manager):
        network = self.apply_network(manager)
        self.send(manager, "status")
        self.assertTrue(self.line(manager, "status")["applied"])
        self.send(manager, "confirm")
        confirmed = self.line(manager, "confirm")
        self.assertTrue(confirmed["saved"], confirmed)
        self.send(manager, "confirm")
        self.assertFalse(self.line(manager, "confirm")["saved"])
        self.close_network(network)
        return confirmed["revision"]

    def time_mode(self, manager, mode):
        self.send(manager, "time-fixture " + mode)
        self.assertTrue(self.line(manager, "time_fixture")["accepted"])

    def wait_time(self, manager, predicate):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            self.send(manager, "time-status")
            snapshot = self.line(manager, "time_status")["status"]
            if snapshot and predicate(snapshot):
                return snapshot
            time.sleep(0.02)
        self.fail("TimeOwner did not publish the expected state")

class ManagerJournalProcess(ManagerJournalFixture):
    def test_confirm_persists_once_and_reopens(self):
        manager = self.manager()
        self.send(manager, "op02-status")
        self.assertEqual(self.line(manager, "op02_status")["state"], 2)
        revision = self.confirm(manager)
        self.assertEqual(self.wait_written(manager, 1)["error"], 0)
        self.send(manager, "quit")
        self.assertEqual(manager.wait(timeout=5), 0)
        with sqlite3.connect(self.journal / "events.db") as db:
            rows = db.execute("SELECT code, source, revision, generation FROM op02_event").fetchall()
        self.assertEqual(len(rows), 1)
        self.assertEqual((rows[0][0], rows[0][1], rows[0][3]), (5, 1, None))
        self.assertEqual(rows[0][2], revision.to_bytes(8, "big"))

        reopened = self.manager()
        self.assertEqual(self.wait_written(reopened, 0)["state"], 2)
        self.send(reopened, "quit")
        self.assertEqual(reopened.wait(timeout=5), 0)
        with sqlite3.connect(self.journal / "events.db") as db:
            self.assertEqual(db.execute("SELECT count(*) FROM op02_event").fetchone()[0], 1)

    def test_journal_failure_does_not_change_confirm(self):
        self.journal.chmod(0o755)
        manager = self.manager()
        self.send(manager, "op02-status")
        status = self.line(manager, "op02_status")
        self.assertEqual((status["state"], status["error"]), (5, 1))
        self.confirm(manager)
        self.send(manager, "op02-status")
        self.assertEqual(self.line(manager, "op02_status")["written"], 0)
        self.send(manager, "quit")
        self.assertEqual(manager.wait(timeout=5), 0)
        self.assertFalse((self.journal / "events.db").exists())

    def test_config_apply_alarm_uses_owner_status(self):
        manager = self.manager()
        failed_network = self.child("network-failed", self.endpoint, self.keys)
        self.line(failed_network, "registered")
        self.send(manager, "apply")
        self.assertTrue(self.line(manager, "apply")["accepted"])
        self.line(failed_network, "receipt")
        self.send(manager, "status")
        failed_status = self.line(manager, "status")
        self.assertTrue(failed_status["failed"])
        raised = self.wait_written(manager, 1)
        self.assertEqual(raised["alarms_written"], 1)
        self.send(failed_network, "close")
        self.line(failed_network, "closed")
        self.assertEqual(failed_network.wait(timeout=3), 0)
        time.sleep(0.4)
        self.send(manager, "op02-status")
        self.assertEqual(self.line(manager, "op02_status")["alarms_written"], 1)

        recovered_network = self.child("network", self.endpoint, self.keys)
        self.line(recovered_network, "registered")
        self.send(manager, "apply")
        self.assertTrue(self.line(manager, "apply")["accepted"])
        self.line(recovered_network, "receipt")
        self.send(manager, "status")
        self.assertTrue(self.line(manager, "status")["applied"])
        cleared = self.wait_written(manager, 2)
        self.assertEqual(cleared["alarms_written"], 2)
        self.send(recovered_network, "close")
        self.line(recovered_network, "closed")
        self.assertEqual(recovered_network.wait(timeout=3), 0)
        self.send(manager, "quit")
        self.assertEqual(manager.wait(timeout=5), 0)
        with sqlite3.connect(self.journal / "events.db") as db:
            rows = db.execute("SELECT code,source,severity,revision,generation,alarm_condition "
                              "FROM op02_event ORDER BY seq").fetchall()
        self.assertEqual(len(rows), 2)
        self.assertEqual([(row[0], row[1], row[2], row[4], row[5]) for row in rows],
                         [(7, 1, 2, None, 3), (8, 1, 1, None, 3)])
        self.assertTrue(all(row[3] == failed_status["revision"].to_bytes(8, "big") for row in rows))

    def test_time_owner_gates_confirmation_and_alarm(self):
        seed_utc = 1788393600000
        policy = self.base / "time-policy.json"
        policy.write_text(json.dumps({"schema_version": 1, "backend": "fixture",
                                      "fixture_utc_ms": seed_utc,
                                      "policy": {"stable_ms": 500}}), encoding="utf-8")
        subprocess.run([str(LAB), "time-key", str(self.keys)], check=True, timeout=5,
                       stdout=subprocess.DEVNULL)
        manager = self.manager(policy)
        first_time = self.wait_time(manager, lambda snap: snap["valid"])
        failed = self.apply_network(manager, "network-failed")
        self.assertEqual(self.wait_written(manager, 1)["alarms_written"], 1)
        self.close_network(failed)

        self.time_mode(manager, "jump")
        self.wait_time(manager, lambda snap: snap["state"] == 7 and not snap["valid"])
        self.time_mode(manager, "invalid")
        self.wait_time(manager, lambda snap: snap["state"] == 1 and not snap["valid"])
        applied = self.apply_network(manager)
        self.send(manager, "status")
        self.assertTrue(self.line(manager, "status")["applied"])
        self.send(manager, "confirm")
        older = self.line(manager, "confirm")
        self.assertTrue(older["saved"], older)
        time.sleep(0.4)
        self.assertEqual(self.wait_written(manager, 1)["alarms_written"], 1)

        self.time_mode(manager, "sync")
        self.wait_time(manager, lambda snap: snap["valid"])
        self.assertEqual(self.wait_written(manager, 2)["alarms_written"], 2)
        self.close_network(applied)
        self.send(manager, "save-network")
        self.assertTrue(self.line(manager, "save")["saved"])
        latest_revision = self.confirm(manager)
        self.assertGreater(latest_revision, older["revision"])
        self.assertEqual(self.wait_written(manager, 3)["alarms_written"], 2)
        last_time = self.wait_time(manager, lambda snap: snap["valid"])
        self.send(manager, "quit")
        self.assertEqual(manager.wait(timeout=5), 0)

        with sqlite3.connect(self.journal / "events.db") as db:
            rows = db.execute("SELECT code, utc_ms, revision, generation FROM op02_event ORDER BY seq").fetchall()
        self.assertEqual([row[0] for row in rows], [7, 8, 5])
        self.assertEqual([row[2] for row in rows],
                         [older["revision"].to_bytes(8, "big")] * 2 + [latest_revision.to_bytes(8, "big")])
        self.assertTrue(all(row[3] is None for row in rows))
        self.assertTrue(first_time["utc_ms"] <= rows[0][1] < seed_utc + 60000)
        last_valid_utc = last_time["utc_ms"] + last_time["valid_until_ms"] - last_time["sampled_ms"]
        self.assertTrue(seed_utc + 60000 <= rows[1][1] <= rows[2][1] < last_valid_utc)


if __name__ == "__main__":
    unittest.main()
