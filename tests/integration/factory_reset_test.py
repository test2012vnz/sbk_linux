"""PL06.4 lab-only process reset. SIGKILL is not a physical power-cut."""
import json
import os
import pathlib
import select
import subprocess
import sys
import tempfile
import unittest

PROBE = pathlib.Path(sys.argv.pop(1)).resolve()
BASELINE = pathlib.Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else None


class FactoryResetProcess(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="sbk-reset-process-")
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)
        self.root.chmod(0o700)
        self.initial = self.run_probe("init")

    def run_probe(self, mode):
        done = subprocess.run([str(PROBE), mode, str(self.root)], capture_output=True, text=True, timeout=12)
        self.assertEqual(done.returncode, 0, (mode, done.stdout, done.stderr))
        return json.loads(done.stdout.splitlines()[-1])

    def stopped_probe(self, mode, expected):
        process = subprocess.Popen([str(PROBE), mode, str(self.root)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            readable, _, _ = select.select([process.stdout], [], [], 10)
            self.assertTrue(readable, "probe boundary deadline")
            self.assertEqual(process.stdout.readline().strip(), expected)
            self.assertIsNone(process.poll())
            return process
        except BaseException:
            process.kill()
            process.communicate(timeout=3)
            raise

    def test_reset_retry_and_new_commissioning(self):
        factory = (self.root / "factory-identity.json").read_bytes()
        completed = self.run_probe("reset")
        self.assertEqual(completed["store_format"], 3)
        self.assertNotEqual(completed["epoch"], self.initial["epoch"])
        self.assertEqual(completed["store_id"], self.initial["store_id"])
        self.assertTrue(completed["uncommissioned"])
        self.assertFalse(completed["confirmed"])
        self.assertFalse((self.root / "site-state.json").exists())
        saved = self.run_probe("save")
        self.assertEqual(self.run_probe("retry")["revision"], saved["revision"])
        self.assertEqual((self.root / "site-state.json").read_text(), "new site history")
        self.assertEqual((self.root / "factory-identity.json").read_bytes(), factory)
        self.assertEqual(self.run_probe("read")["epoch"], completed["epoch"])

    def test_second_reset_and_boot_does_not_purge_new_epoch_data(self):
        first = self.run_probe("reset")
        self.run_probe("save")
        second = self.run_probe("reset2")
        self.assertNotEqual(first["epoch"], second["epoch"])
        saved = self.run_probe("save")
        self.assertEqual(self.run_probe("read")["revision"], saved["revision"])
        self.assertTrue((self.root / "site-state.json").exists())

    def test_exclusive_config_owner_lock_is_released_after_kill(self):
        process = self.stopped_probe("hold", "HELD")
        try:
            rejected = subprocess.run([str(PROBE), "read", str(self.root)], capture_output=True, text=True, timeout=5)
            self.assertNotEqual(rejected.returncode, 0)
        finally:
            process.kill()
            process.communicate(timeout=3)
        self.assertTrue(self.run_probe("read")["authoritative"])

    def test_kill_at_each_reset_boundary_resumes_exact_epoch(self):
        for boundary in ("intent", "fence", "binding", "cleanup", "complete"):
            with self.subTest(boundary=boundary), tempfile.TemporaryDirectory(prefix="sbk-reset-cut-") as path:
                previous = self.root
                self.root = pathlib.Path(path)
                self.root.chmod(0o700)
                try:
                    initial = self.run_probe("init")
                    process = self.stopped_probe("reset-stop-" + boundary, "BOUNDARY " + boundary)
                    process.kill()
                    process.communicate(timeout=3)
                    record = json.loads((self.root / "config/reset-state.json").read_text())["state"]
                    target = (record["pending"] or record["completed"])["target"]
                    current = self.run_probe("read")
                    if record["pending"] is not None:
                        self.assertFalse(current["authoritative"])
                    recovered = self.run_probe("recover")
                    self.assertEqual(recovered["epoch"], target["config_epoch"])
                    self.assertNotEqual(recovered["epoch"], initial["epoch"])
                    self.assertEqual(recovered["revision"], "1")
                    self.assertFalse((self.root / "site-state.json").exists())
                    self.assertEqual((self.root / "factory-identity.json").read_text(), "lab factory identity")
                finally:
                    self.root = previous


if BASELINE is not None:
    def legacy_reader(self):
        config = str(self.root / "config")
        before = subprocess.run([str(BASELINE), "read", config], capture_output=True, text=True, timeout=5)
        self.assertEqual(before.returncode, 0, before.stdout)
        self.run_probe("reset")
        after = subprocess.run([str(BASELINE), "read", config], capture_output=True, text=True, timeout=5)
        self.assertNotEqual(after.returncode, 0, after.stdout)
        marker = self.root / "config/reset-state.json"
        contents = marker.read_bytes()
        marker.unlink()
        try:
            floor = subprocess.run([str(BASELINE), "read", config], capture_output=True, text=True, timeout=5)
            self.assertNotEqual(floor.returncode, 0, floor.stdout)
        finally:
            with marker.open("wb") as out:
                out.write(contents)
                out.flush()
                os.fsync(out.fileno())
            marker.chmod(0o600)
        self.assertTrue(self.run_probe("read")["authoritative"])
    FactoryResetProcess.test_frozen_v2_reader_blocks_completed_marker_and_floor_three = legacy_reader


if __name__ == "__main__":
    unittest.main()
