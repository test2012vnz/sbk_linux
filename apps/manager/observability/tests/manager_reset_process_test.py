"""Exercise the actual Manager reset worker and journal on disposable lab data."""

import hashlib
import json
import os
import pathlib
import select
import sqlite3
import subprocess
import time
import unittest
import uuid

import manager_process_test as fixture


class ManagerJournalResetProcess(fixture.ManagerJournalFixture):
    def setUp(self):
        super().setUp()
        self.output = {}
        self.polling = self.base / "polling"
        self.cuts = self.base / "cuts"
        self.polling.mkdir(mode=0o700)
        self.cuts.mkdir(mode=0o700)
        self.proof = self.base / "maintenance.json"
        self.catalog = self.base / "catalog.json"
        self.factory = self.base / "factory.json"
        self.db = self.journal / "events.db"
        profile = fixture.SOURCE_FIXTURES.parents[3] / "configs/device-profiles/schneider-pm5300-v1.json"
        self.catalog.write_text(json.dumps({"schema_version": 1, "profiles": [
            {"id": "schneider.pm5300", "revision": 1, "path": str(profile)}]}))
        self.factory.write_text(json.dumps({"schema_version": 1, "poll_interval_ms": 200,
            "max_age_ms": 1000, "max_skew_ms": 500, "tcp_endpoints": [], "devices": [{
                "id": 101, "role": "pcc", "profile": {"id": "schneider.pm5300", "revision": 1},
                "transport": "rtu", "endpoint": "rs485_1", "unit": 1,
                "power_point": "ac.active_power.total", "inverted": False}]}))
        self.identity = self.keys / "server.secret"
        self.factory_digest = hashlib.sha256(self.factory.read_bytes()).digest()
        self.identity_digest = hashlib.sha256(self.identity.read_bytes()).digest()
        self.token = uuid.uuid4().hex
        subprocess.run([str(fixture.LAB), "runtime-key", str(self.keys)], check=True, timeout=5,
                       stdout=subprocess.DEVNULL)

    def line(self, process, expected, timeout=8):
        buffer = self.output.setdefault(process.pid, bytearray())
        deadline = time.monotonic() + timeout
        while b"\n" not in buffer:
            self.assertTrue(select.select([process.stdout], [], [], max(0, deadline - time.monotonic()))[0], expected)
            data = os.read(process.stdout.fileno(), 4096)
            self.assertTrue(data, (expected, process.poll()))
            buffer.extend(data)
        raw, _, remainder = buffer.partition(b"\n")
        buffer[:] = remainder
        row = json.loads(raw)
        self.assertEqual(row["event"], expected, row)
        return row

    def start_manager(self, with_journal):
        if with_journal:
            return self.child("serve-observability-reset", self.endpoint, self.keys, self.store,
                              self.fixtures, self.journal, self.polling, self.catalog, self.factory,
                              self.proof, self.cuts)
        settings = self.base / "manager.json"
        settings.write_text(json.dumps({"schema_version": 1, "endpoint": str(self.endpoint),
            "keys": str(self.keys), "store": str(self.store), "network": str(self.fixtures / "network-2eth.json"),
            "fixtures": str(self.fixtures), "polling_store": str(self.polling), "catalog": str(self.catalog),
            "polling_factory": str(self.factory), "maintenance_file": str(self.proof)}))
        return self.child("run-config", settings)

    def reset_manager(self, completed=False, with_journal=True):
        manager = self.start_manager(with_journal)
        result = self.line(manager, "factory_reset", timeout=10) if completed else None
        self.line(manager, "listening")
        if with_journal:
            deadline = time.monotonic() + 4
            while True:
                self.send(manager, "op02-status")
                state = self.line(manager, "op02_status")
                if state["state"] == 2:
                    break
                self.assertLess(time.monotonic(), deadline, state)
                time.sleep(0.02)
        return manager, result

    def mark(self, phase="quiesced"):
        self.proof.write_text(json.dumps({"schema_version": 1, "supervisor_pid": os.getpid(),
            "boot_id": pathlib.Path("/proc/sys/kernel/random/boot_id").read_text().strip(),
            "phase": phase, "services": ["runtime", "connector"], "token": self.token}))

    def wait_cut(self, name):
        path = self.cuts / ("reached-" + name)
        deadline = time.monotonic() + 7
        while not path.exists():
            self.assertLess(time.monotonic(), deadline, name)
            time.sleep(0.01)

    def persisted(self):
        return json.loads((self.store / "reset-state.json").read_text())["state"]

    def rows(self):
        # The event writer holds SQLite in exclusive mode until quiesced.
        with sqlite3.connect(self.db.as_uri() + "?mode=ro", uri=True) as db:
            return db.execute("SELECT seq, code, revision FROM op02_event ORDER BY seq").fetchall()

    def stop_manager(self, manager):
        self.send(manager, "quit")
        self.assertEqual(manager.wait(timeout=5), 0)

    def assert_preserved(self):
        self.assertEqual(hashlib.sha256(self.factory.read_bytes()).digest(), self.factory_digest)
        self.assertEqual(hashlib.sha256(self.identity.read_bytes()).digest(), self.identity_digest)

    def test_abort_before_intent_preserves_journal(self):
        manager, _ = self.reset_manager()
        revision = self.confirm(manager)
        self.wait_written(manager, 1)
        hold = self.cuts / "pause-before-quiesce"
        hold.touch()
        self.mark()
        self.send(manager, "factory-reset")
        self.wait_cut("before-quiesce")
        result = self.line(manager, "factory_reset", timeout=13)
        self.assertEqual(result["outcome"], "aborted", result)
        self.assertFalse((self.store / "reset-state.json").exists())
        hold.unlink()
        self.stop_manager(manager)
        self.assertEqual(self.rows(), [(1, 5, revision.to_bytes(8, "big"))])
        self.assert_preserved()

    def recover_at(self, cut, expect_purge_recorded):
        manager, _ = self.reset_manager()
        self.confirm(manager)
        self.wait_written(manager, 1)
        hold = self.cuts / ("pause-" + cut)
        hold.touch()
        self.mark()
        self.send(manager, "factory-reset")
        self.wait_cut(cut)
        pending = self.persisted()["pending"]
        progress = {item["id"]: item["purged"] for item in pending["participants"]}
        self.assertEqual(progress["observability_store"], expect_purge_recorded)
        if cut == "before-purge":
            self.assertEqual(len(self.rows()), 1)
        else:
            self.assertFalse(self.db.exists())
        manager.kill()
        manager.wait(timeout=5)
        hold.unlink()
        reopened, result = self.reset_manager(completed=True)
        self.assertEqual(result["outcome"], "completed", result)
        completed = self.persisted()["completed"]
        self.assertIsNone(self.persisted()["pending"])
        self.assertEqual(result["site_epoch"], result["polling_epoch"])
        self.assertEqual(result["site_epoch"], completed["target"]["config_epoch"])
        self.assertTrue(all(item["purged"] for item in completed["participants"]))
        self.assert_preserved()
        fresh = self.confirm(reopened)
        self.wait_written(reopened, 1)
        self.stop_manager(reopened)
        snapshot = [(1, 5, fresh.to_bytes(8, "big"))]
        self.assertEqual(self.rows(), snapshot)

        self.proof.unlink()
        rebooted, _ = self.reset_manager()
        self.stop_manager(rebooted)
        self.assertEqual(self.rows(), snapshot)

    def test_restart_before_purge(self):
        self.recover_at("before-purge", False)

    def test_restart_before_directory_sync(self):
        self.recover_at("before-sync", False)

    def test_restart_after_directory_sync(self):
        self.recover_at("after-sync", False)

    def test_restart_after_verify_with_durable_receipt(self):
        self.recover_at("after-verify", True)

    def reject_unsafe_entry(self, kind):
        manager, _ = self.reset_manager()
        revision = self.confirm(manager)
        self.wait_written(manager, 1)
        hold = self.cuts / "pause-before-purge"
        hold.touch()
        self.mark()
        self.send(manager, "factory-reset")
        self.wait_cut("before-purge")
        entry = self.journal / ("unexpected" if kind == "foreign" else "events.db-wal")
        if kind == "symlink":
            entry.symlink_to(self.identity)
        elif kind == "hardlink":
            os.link(self.identity, entry)
        else:
            entry.write_text("keep")
        inode = self.db.stat().st_ino
        hold.unlink()
        result = self.line(manager, "factory_reset")
        self.assertEqual(result["outcome"], "pending", result)
        self.assertEqual(self.db.stat().st_ino, inode)
        self.assertTrue(entry.exists())
        manager.kill()
        manager.wait(timeout=5)
        entry.unlink()
        self.assertEqual(self.rows(), [(1, 5, revision.to_bytes(8, "big"))])
        self.assert_preserved()
        reopened, recovered = self.reset_manager(completed=True)
        self.assertEqual(recovered["outcome"], "completed")
        self.stop_manager(reopened)
        self.assertEqual(self.rows(), [])

    def test_purge_rejects_symlink(self):
        self.reject_unsafe_entry("symlink")

    def test_purge_rejects_hardlink(self):
        self.reject_unsafe_entry("hardlink")

    def test_purge_rejects_unexpected_entry(self):
        self.reject_unsafe_entry("foreign")

    def test_default_reset_catalog_preserved(self):
        manager, _ = self.reset_manager(with_journal=False)
        self.mark()
        self.send(manager, "factory-reset")
        result = self.line(manager, "factory_reset")
        self.assertEqual(result["outcome"], "completed", result)
        present = {item["id"] for item in self.persisted()["completed"]["participants"]}
        self.assertEqual(present, {"config_store", "polling_store", "runtime_safety"})
        self.stop_manager(manager)
        self.assertFalse(self.db.exists())

    def test_recovery_refuses_catalog_without_journal(self):
        manager, _ = self.reset_manager()
        revision = self.confirm(manager)
        self.wait_written(manager, 1)
        hold = self.cuts / "pause-before-purge"
        hold.touch()
        self.mark()
        self.send(manager, "factory-reset")
        self.wait_cut("before-purge")
        checkpoint = self.persisted()
        self.assertIn("observability_store", {p["id"] for p in checkpoint["pending"]["participants"]})
        manager.kill()
        manager.wait(timeout=5)
        hold.unlink()

        wrong_catalog = self.start_manager(with_journal=False)
        self.assertFalse(select.select([wrong_catalog.stdout], [], [], 2)[0],
                         "Manager published or exited before validating the recorded catalog")
        self.assertEqual(self.persisted(), checkpoint)
        self.assertEqual(self.rows(), [(1, 5, revision.to_bytes(8, "big"))])
        wrong_catalog.kill()
        wrong_catalog.wait(timeout=5)

        recovered, result = self.reset_manager(completed=True)
        self.assertEqual(result["outcome"], "completed", result)
        self.stop_manager(recovered)
        self.assertEqual(self.rows(), [])
        self.assert_preserved()


if __name__ == "__main__":
    unittest.main()
