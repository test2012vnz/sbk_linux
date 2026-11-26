"""Native owner composition with explicit lab authority/participants, no field apply."""
import json
import os
import selectors
import signal
import subprocess
import sys
import tempfile
import unittest

PROBE = sys.argv.pop(1)


def run(mode, root, *args):
    result = subprocess.run([PROBE, mode, root, *args], text=True, capture_output=True, timeout=15)
    if result.returncode not in (0, 3):
        raise AssertionError(f"probe exit={result.returncode}: {result.stderr[-2000:]}")
    return json.loads(result.stdout)


class ConfigOwnerProcess(unittest.TestCase):
    def test_save_and_new_instance_preserve_config_without_replaying_apply(self):
        with tempfile.TemporaryDirectory(prefix="sbk-owner-restart-") as root:
            first = run("init", root)
            self.assertEqual(first["outcome"], "saved")
            self.assertEqual(run("save", root, "beta")["outcome"], "saved")
            current = run("read", root)
            self.assertEqual(current["revision"], "2")
            self.assertEqual(current["name"], "beta")
            self.assertNotEqual(current["instance"], first["instance"])
            self.assertFalse(current["applied"])

    def test_confirmed_is_historical_after_process_restart(self):
        with tempfile.TemporaryDirectory(prefix="sbk-owner-confirm-") as root:
            self.assertEqual(run("init", root)["outcome"], "saved")
            confirmed = run("confirm", root)
            self.assertEqual(confirmed["outcome"], "saved")
            self.assertTrue(confirmed["confirmed"])
            self.assertTrue(confirmed["applied"])
            current = run("read", root)
            self.assertTrue(current["confirmed"])
            self.assertFalse(current["applied"])

    def test_store_lock_survives_contention_and_releases_after_kill(self):
        with tempfile.TemporaryDirectory(prefix="sbk-owner-lock-") as root:
            self.assertEqual(run("init", root)["outcome"], "saved")
            child = subprocess.Popen([PROBE, "hold", root], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                with selectors.DefaultSelector() as selector:
                    selector.register(child.stdout, selectors.EVENT_READ)
                    self.assertTrue(selector.select(10), "owner did not acquire store")
                    self.assertEqual(child.stdout.readline().strip(), "HELD")
                self.assertEqual(run("read", root)["outcome"], "open_failed")
            finally:
                if child.poll() is None:
                    os.kill(child.pid, signal.SIGKILL)
                child.communicate(timeout=10)
            self.assertEqual(run("read", root)["outcome"], "loaded")


if __name__ == "__main__":
    unittest.main()
