"""Process faults using synthetic typed health; actual-service test is separate."""
import hashlib
import fcntl
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from gateway_update import UpdateClient, admission

BINARY = sys.argv.pop(1)


def snapshot(sequence):
    stamp = time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000000
    m = {"hardware_sha256": "a" * 64, "site_epoch": "1" * 32, "site_generation": "2" * 32, "site_revision": 1,
         "config_epoch": "3" * 32, "config_generation": "4" * 32, "revision": 1, "time_epoch": "5" * 32, "time_generation": 1}
    r = {key: m[key] for key in ("hardware_sha256", "config_epoch", "config_generation", "revision")}
    r["runtime_epoch"] = "6" * 32
    c = {"runtime_epoch": r["runtime_epoch"], "revision": 1, "time_epoch": m["time_epoch"], "time_generation": 1,
         "archive_schema": 1, "archive_identity": "7" * 32, "archive_address": 4660, "archive_profile": "evn.2026-v1"}
    checks = {"manager": {key: True for key in ("owner_available", "polling_available", "reset_idle", "time_valid")},
              "runtime": {key: True for key in ("manager_connected", "config_current", "polling_running", "telemetry_fresh", "telemetry_good")},
              "connector": {key: True for key in ("runtime_connected", "telemetry_fresh", "telemetry_good", "archive_ready", "time_ready")}}
    return {"schema_version": 1, "maintenance": None, "supervisor_instance": "8" * 32,
            "services": {name: {"pid": i + 100, "ready": True, "paused": False,
                "health": {"component": name, "sequence": sequence, "sampled_ms": stamp, "state": "healthy", "scope": scope, "checks": checks[name]}}
                for i, (name, scope) in enumerate((("manager", m), ("runtime", r), ("connector", c)))}}


class UpdateProcess(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="sbk-update-process-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name); self.root.chmod(0o755)
        self.prepare = admission(snapshot(1)["services"], hashlib.sha256(Path(BINARY).read_bytes()).hexdigest(), probation=500)
        self.client = UpdateClient(BINARY, self.root / "ota", self.prepare)
        self.addCleanup(self.client.stop)
        self.sequence = 0

    def send(self, change=None):
        self.sequence += 1; value = snapshot(self.sequence)
        if change:
            change(value)
        return self.client.send(value)

    def test_lost_ack_restart_recovers_without_second_effect_or_probation(self):
        self.client.start(enroll=True, fault=True)
        deadline = time.monotonic() + 5
        while True:
            try:
                self.send()
            except EOFError:
                break
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.1)
        self.assertEqual(self.client.child.returncode, 86)
        before = self.client.backend_record(); pending = self.client.journal_record()
        self.assertEqual(before["phase"], 3)
        self.assertEqual(pending["trial"]["phase"], 2)
        self.client.stop(); self.client.start()
        result = self.send()
        self.assertEqual((result["phase"], result["journal_phase"], result["confirm_calls"]), (3, 3, 0))
        self.assertEqual(result["operation"], before["operation"])
        self.assertEqual(self.client.backend_record(), before)

    def test_storage_inspection_requires_enrolled_owner_and_preserves_actual_record(self):
        self.prepare["policy"]["probation_ms"] = 5000
        path = self.client.dirs[0] / "admission.json"; path.write_text(json.dumps(self.prepare)); path.chmod(0o600)
        self.client.start(enroll=True)
        empty = self.client.send("storage-status", event="update_storage")
        self.assertFalse(empty["ready"])
        self.assertFalse((self.client.dirs[1] / "trial-state.json").exists())
        self.assertFalse((self.client.dirs[2] / "backend.json").exists())
        self.send()
        paths = [self.client.dirs[1] / "trial-state.json", self.client.dirs[2] / "backend.json", path]
        before = {p: p.read_bytes() for p in paths}
        first = self.client.send("storage-status", event="update_storage")
        self.assertTrue(first["ready"])
        self.assertEqual((first["format"], first["format_version"], first["revision"]), ("sbk.edge.ota-trial", 1, 1))
        self.assertEqual(first["record_sha256"], hashlib.sha256(before[paths[0]]).hexdigest())
        self.assertFalse(first["catalog_complete"]); self.assertFalse(first["install_authority"])
        self.assertLess(first["sampled_ms"], first["valid_until_ms"])
        self.assertLessEqual(first["valid_until_ms"] - first["sampled_ms"], 500)
        self.assertEqual({p: p.read_bytes() for p in paths}, before)
        self.client.stop(); self.client.start()
        self.assertFalse(self.client.send("storage-status", event="update_storage")["ready"])
        self.send()
        resumed = self.client.send("storage-status", event="update_storage")
        self.assertTrue(resumed["ready"]); self.assertEqual(resumed["record_sha256"], first["record_sha256"])
        self.assertEqual(resumed["revision"], first["revision"])

    def test_storage_inspection_fences_lost_current_without_recreating_it(self):
        self.client.start(enroll=True); self.send()
        path = self.client.dirs[1] / "trial-state.json"; path.unlink()
        missing = self.client.send("storage-status", event="update_storage")
        self.assertFalse(missing["ready"]); self.assertNotIn("record_sha256", missing)
        self.assertFalse(path.exists()); self.assertEqual(self.client.backend_record()["phase"], 1)

    def test_negative_and_context_changed_require_new_probation(self):
        self.client.start(enroll=True)
        for _ in range(4):
            self.assertNotEqual(self.send()["phase"], 3)
            time.sleep(0.05)
        result = self.send(lambda s: s["services"]["manager"]["health"]["checks"].update(time_valid=False))
        self.assertNotEqual(result["phase"], 3)
        for _ in range(4):
            self.assertNotEqual(self.send(lambda s: s["services"]["manager"]["health"]["scope"].update(site_revision=2))["phase"], 3)
            time.sleep(0.2)
        self.assertEqual(self.client.backend_record()["phase"], 1)
        start = time.monotonic()
        while True:
            result = self.send()
            if result["phase"] == 3:
                break
            self.assertLess(time.monotonic() - start, 5)
            time.sleep(0.1)
        self.assertGreaterEqual(time.monotonic() - start, 0.49)

    def test_missing_owner_journal_cannot_recreate_confirmation(self):
        self.client.start(enroll=True)
        self.send(); self.client.stop()
        (self.client.dirs[1] / "trial-state.json").unlink()
        self.client.start(); result = self.send()
        self.assertEqual(result["phase"], 6)
        self.assertFalse((self.client.dirs[1] / "trial-state.json").exists())
        self.assertEqual(self.client.backend_record()["phase"], 1)

    def test_closed_source_and_oversized_input_never_enroll_or_confirm(self):
        self.client.start(enroll=True)
        self.client.child.stdin.close(); self.assertEqual(self.client.child.wait(timeout=3), 0)
        self.assertFalse((self.client.dirs[2] / "backend.json").exists())
        self.client.stop(); self.client.start(enroll=True)
        self.client.child.stdin.write(b"x" * 16385 + b"\n"); self.client.child.stdin.flush()
        self.assertEqual(self.client.child.wait(timeout=3), 2)
        self.assertFalse((self.client.dirs[2] / "backend.json").exists())

    def test_duplicate_snapshot_expires_without_extending_probation(self):
        self.prepare["policy"].update(probation_ms=2000, max_gap_ms=500, max_age_ms=1000)
        # This is a new unstarted admission, never a running-job rewrite.
        path = self.client.dirs[0] / "admission.json"; path.write_text(json.dumps(self.prepare)); path.chmod(0o600)
        self.client.start(enroll=True); value = snapshot(1)
        for _ in range(25):
            result = self.client.send(value); self.assertNotEqual(result["phase"], 3); time.sleep(0.1)
        self.assertEqual(self.client.backend_record()["phase"], 1)
        self.assertEqual(result["stable_ms"], 0)

    def test_idle_probation_does_not_flood_stdout(self):
        self.prepare["policy"]["probation_ms"] = 5000
        path = self.client.dirs[0] / "admission.json"; path.write_text(json.dumps(self.prepare)); path.chmod(0o600)
        self.client.start(enroll=True); self.send()
        fcntl.fcntl(self.client.child.stdout.fileno(), fcntl.F_SETPIPE_SZ, 4096)
        time.sleep(1.3)
        self.assertIsNone(self.client.child.poll(), "idle progress diagnostics saturated bounded stdout")

    def test_rollback_request_is_not_a_same_boot_receipt_and_survives_restart(self):
        binding = self.prepare["binding"]
        self.prepare["fallback"] = {key: binding[key] for key in ("hardware", "config", "data")}
        path = self.client.dirs[0] / "admission.json"; path.write_text(json.dumps(self.prepare)); path.chmod(0o600)
        self.client.start(enroll=True)
        deadline = time.monotonic() + 5
        while self.send()["phase"] != 3:
            self.assertLess(time.monotonic(), deadline); time.sleep(0.1)
        requested = self.client.send("rollback")
        self.assertEqual(requested["journal_phase"], 4)
        self.assertIn(requested["phase"], (2, 4))  # Intent persists even during the previous confirm's cooldown.
        deadline = time.monotonic() + 3
        while requested["phase"] != 4:
            self.assertLess(time.monotonic(), deadline); time.sleep(0.1)
            requested = self.client.send("status")
        self.assertEqual(self.client.backend_record()["phase"], 4)
        self.assertEqual(self.client.backend_record()["receipt_boot"], "0" * 32)
        rejected = self.client.send("complete-rollback")
        self.assertEqual((rejected["phase"], rejected["journal_phase"]), (4, 4))
        self.client.stop(); self.client.start()
        resumed = self.send()
        self.assertEqual((resumed["phase"], resumed["journal_phase"], resumed["rollback_calls"]), (4, 4, 0))
        self.assertEqual(resumed["operation"], requested["operation"])


if __name__ == "__main__":
    unittest.main()
