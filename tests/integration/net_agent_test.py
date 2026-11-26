"""Manager file config and standalone N1 network participant over CURVE IPC."""

import json
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import unittest


MANAGER = Path(sys.argv.pop(1)).resolve()
AGENT = Path(sys.argv.pop(1)).resolve()
HARDWARE = Path(sys.argv.pop(1)).resolve()


class NetAgentProcessHarness(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="sbk-na-")
        self.addCleanup(scratch.cleanup)
        base = Path(scratch.name)
        self.base = base
        self.endpoint, self.keys, self.store = (base / name for name in ("i", "k", "c"))
        for path in (self.endpoint, self.keys, self.store):
            path.mkdir(mode=0o700)
        subprocess.run([str(MANAGER), "keys", str(self.keys)], check=True, timeout=5)

    def start(self, *args):
        child = subprocess.Popen([str(arg) for arg in args], stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.addCleanup(self.cleanup_child, child)
        return child

    @staticmethod
    def cleanup_child(child):
        if child.poll() is None:
            child.kill()
        child.communicate(timeout=3)

    def event(self, child, expected, timeout=8):
        deadline = time.monotonic() + timeout
        seen = []
        while time.monotonic() < deadline:
            remaining = max(0, deadline - time.monotonic())
            if not select.select([child.stdout], [], [], remaining)[0]:
                break
            line = child.stdout.readline()
            self.assertTrue(line, (expected, child.poll(), seen))
            entry = json.loads(line)
            self.assertNotEqual(entry["event"], "lab_failure", entry)
            if entry["event"] == expected:
                return entry
            seen.append(entry)
        self.fail((expected, seen))

    @staticmethod
    def send(child, value):
        child.stdin.write(value.encode() + b"\n")

    def command(self, child, action, event):
        self.send(child, action)
        return self.event(child, event)

    def manager(self):
        child = self.start(MANAGER, "serve", self.endpoint, self.keys, self.store)
        self.event(child, "listening")
        return child

    def agent(self, mode):
        child = self.start(AGENT, self.endpoint, self.keys, HARDWARE, mode)
        self.event(child, "registered")
        return child

    def finish(self, child):
        self.send(child, "quit")
        stdout, stderr = child.communicate(timeout=7)
        self.assertEqual(child.returncode, 0, (stdout, stderr))
        self.assertNotIn(b"lab_failure", stdout)

    def apply(self, manager):
        self.assertTrue(self.command(manager, "apply", "apply")["accepted"])


class NetAgentProcess(NetAgentProcessHarness):
    def test_saved_wan_lan_is_applied_without_confirming_it(self):
        manager = self.manager()
        saved = self.command(manager, "save-network", "save")
        self.assertTrue(saved["saved"])
        self.assertEqual(saved["revision"], 2)
        agent = self.agent("normal")

        self.apply(manager)
        applied = self.event(agent, "applied")
        self.assertEqual(applied["revision"], saved["revision"])
        self.assertEqual(applied["writes"], 2)
        status = self.command(manager, "status", "status")
        self.assertTrue(status["applied"])
        self.assertFalse(status["confirmed"])
        self.finish(agent)
        self.finish(manager)

    def test_readback_failure_is_reported_after_restore(self):
        manager = self.manager()
        agent = self.agent("readback-failure")
        self.apply(manager)

        failed = self.event(agent, "failed")
        self.assertEqual(failed["revision"], 1)
        self.assertEqual(failed["restore"], "restored")
        self.assertTrue(failed["baseline"])
        self.assertEqual(failed["writes"], 2)
        status = self.command(manager, "status", "status")
        self.assertTrue(status["failed"])
        self.assertFalse(status["applied"])
        self.finish(agent)
        self.finish(manager)

    def test_manager_restart_fences_partial_apply_then_accepts_new_work(self):
        manager = self.manager()
        saved = self.command(manager, "save-network", "save")
        self.assertTrue(saved["saved"])
        agent = self.agent("interrupt")

        self.apply(manager)
        self.assertEqual(self.event(agent, "partial")["writes"], 1)
        manager.kill()
        self.assertLess(manager.wait(timeout=4), 0)
        manager = self.manager()

        fenced = self.event(agent, "fenced")
        self.assertEqual(fenced["restore"], "restored")
        self.assertTrue(fenced["baseline"])
        self.assertEqual(fenced["revision"], saved["revision"])
        self.assertEqual(fenced["writes"], 1)
        self.event(agent, "registered")

        status = self.command(manager, "status", "status")
        self.assertEqual(status["revision"], saved["revision"])
        self.assertFalse(status["applied"])
        self.apply(manager)

        applied = self.event(agent, "applied")
        self.assertEqual(applied["revision"], saved["revision"])
        self.assertEqual(applied["writes"], 3)
        self.assertTrue(self.command(manager, "status", "status")["applied"])
        self.finish(agent)
        self.finish(manager)


if __name__ == "__main__":
    unittest.main(verbosity=2)
