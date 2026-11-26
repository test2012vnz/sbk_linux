"""Real process termination at durable-file boundaries; not a power-cut test."""
import json
import os
from pathlib import Path
import selectors
import signal
import subprocess
import sys
import tempfile
import unittest

PROBE = sys.argv.pop(1)


def run(mode, root, *args):
    result = subprocess.run([PROBE, mode, str(root), *args], capture_output=True, text=True, timeout=15)
    if result.returncode not in (0, 3):
        raise AssertionError(f"probe exit={result.returncode}: {result.stderr[-2000:]}")
    return json.loads(result.stdout)


class KilledChild:
    def __init__(self, args, marker):
        self.args, self.marker, self.child = args, marker, None

    def __enter__(self):
        self.child = subprocess.Popen(self.args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(self.child.stdout, selectors.EVENT_READ)
                if not selector.select(10):
                    raise AssertionError("child did not reach requested phase")
                actual = self.child.stdout.readline().strip()
                if actual != self.marker:
                    raise AssertionError(f"expected {self.marker!r}, got {actual!r}")
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self.child

    def __exit__(self, *_):
        if self.child.poll() is None:
            os.kill(self.child.pid, signal.SIGKILL)
        self.child.communicate(timeout=10)


class FileStoreProcess(unittest.TestCase):
    def test_audited_upgrade_marker_kill_preserves_config_and_blocks_legacy_writer(self):
        for phase in ("store", "store-sync"):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory(prefix="sbk-pl06-upgrade-") as root:
                self.assertEqual(run("init", root)["outcome"], "saved")
                with KilledChild([PROBE, "upgrade2", root, "unused", phase], "PHASE " + phase):
                    pass
                current = run("read", root)
                self.assertEqual(current["store_format"], 2)
                self.assertEqual(current["generation_format"], 1)
                self.assertEqual(current["name"], "alpha")
                self.assertEqual(run("commit", root, "legacy")["outcome"], "unsupported")
                self.assertEqual(run("commit2", root, "beta")["outcome"], "saved")
                self.assertTrue(run("read", root)["attributed"])

    def test_audited_commit_kill_retains_complete_context_and_content(self):
        for phase in ("document", "generation", "binding", "binding-sync", "terminal"):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory(prefix="sbk-pl06-audit-") as root:
                self.assertEqual(run("init2", root)["outcome"], "saved")
                with KilledChild([PROBE, "commit2", root, "beta", phase], "PHASE " + phase):
                    pass
                current = run("read", root)
                self.assertEqual(current["outcome"], "loaded")
                self.assertEqual(current["store_format"], 2)
                self.assertEqual(current["generation_format"], 2)
                self.assertTrue(current["attributed"])
                self.assertEqual(current["name"], "alpha" if phase in ("document", "generation") else "beta")

    def test_owner_lock_survives_contention_and_is_released_after_kill(self):
        with tempfile.TemporaryDirectory(prefix="sbk-pl06-process-") as root:
            self.assertEqual(run("init", root)["outcome"], "saved")
            with KilledChild([PROBE, "hold", root], "LOCKED"):
                self.assertEqual(run("read", root)["outcome"], "locked")
            self.assertEqual(run("read", root)["name"], "alpha")
            self.assertTrue((Path(root) / "owner.lock").is_file())

    def test_kill_at_each_commit_boundary_recovers_a_complete_version(self):
        for phase in ("document", "generation", "binding", "binding-sync", "terminal"):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory(prefix="sbk-pl06-crash-") as root:
                self.assertEqual(run("init", root)["outcome"], "saved")
                with KilledChild([PROBE, "commit", root, "beta", phase], "PHASE " + phase):
                    pass
                result = run("read", root)
                self.assertEqual(result["outcome"], "loaded")
                self.assertEqual(result["name"], "alpha" if phase in ("document", "generation") else "beta")
                self.assertEqual(run("gc", root)["outcome"], "saved")
                self.assertEqual(run("read", root)["name"], result["name"])

    def test_interrupted_initialization_is_not_treated_as_empty_first_boot(self):
        with tempfile.TemporaryDirectory(prefix="sbk-pl06-init-") as root:
            with KilledChild([PROBE, "init", root, "unused", "document"], "PHASE document"):
                pass
            self.assertEqual(run("read", root)["outcome"], "recovery_required")
            self.assertEqual(run("init", root)["outcome"], "recovery_required")


if __name__ == "__main__":
    unittest.main()
