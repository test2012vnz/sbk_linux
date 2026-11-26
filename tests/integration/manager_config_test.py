"""Native IPC model using Test ConfigOwner and separate observer/network processes."""
import json
import os
import pathlib
import select
import subprocess
import sys
import tempfile
import unittest

LAB = pathlib.Path(sys.argv.pop(1)).resolve()


class ManagerConfigProcess(unittest.TestCase):
    def line(self, child, event, timeout=10):
        self.assertTrue(select.select([child.stdout], [], [], timeout)[0], event)
        line = child.stdout.readline()
        self.assertTrue(line, (event, child.poll()))
        value = json.loads(line)
        self.assertEqual(value["event"], event, value)
        return value

    def start(self, *args):
        child = subprocess.Popen([str(LAB), *map(str, args)], stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(self.cleanup_child, child)
        return child

    @staticmethod
    def cleanup_child(child):
        if child.poll() is None:
            child.kill()
        child.communicate(timeout=3)

    @staticmethod
    def send(child, command):
        child.stdin.write(command + "\n")
        child.stdin.flush()

    def test_separate_processes_delivery_receipts_permissions_and_liveness(self):
        with tempfile.TemporaryDirectory(prefix="sbk-mc-") as folder:
            base = pathlib.Path(folder)
            endpoint, keys, root = (base / name for name in ("i", "k", "c"))
            for path in (endpoint, keys, root):
                os.mkdir(path, 0o700)
            subprocess.run([str(LAB), "keys", str(keys)], check=True, timeout=4)
            manager = self.start("serve", endpoint, keys, root)
            self.line(manager, "listening")
            observer = self.start("observe", endpoint, keys)
            self.assertEqual(self.line(observer, "site")["revision"], 1)
            denied = self.start("denied", endpoint, keys)
            self.line(denied, "forbidden")
            self.assertEqual(denied.wait(timeout=3), 0)
            unknown = self.start("unknown", endpoint, keys)
            self.line(unknown, "auth_timeout")
            self.assertEqual(unknown.wait(timeout=3), 0)
            network = self.start("network", endpoint, keys)
            self.line(network, "registered")
            self.send(manager, "apply")
            self.assertTrue(self.line(manager, "apply")["accepted"])
            self.line(network, "receipt")
            self.send(manager, "status")
            self.assertTrue(self.line(manager, "status")["applied"])
            self.send(network, "close")
            self.line(network, "closed")
            self.assertEqual(network.wait(timeout=3), 0)
            self.send(manager, "status")
            self.assertFalse(self.line(manager, "status")["applied"])
            self.send(manager, "save new-site-name")
            self.assertTrue(self.line(manager, "save")["saved"])
            manager.kill()
            self.assertLess(manager.wait(timeout=3), 0)
            self.line(observer, "stale", timeout=4)
            manager2 = self.start("serve", endpoint, keys, root)
            self.line(manager2, "listening")
            self.assertEqual(self.line(observer, "reconnected", timeout=6)["revision"], 2)
            self.assertEqual(observer.wait(timeout=3), 0)
            self.send(manager2, "status")
            self.assertFalse(self.line(manager2, "status")["applied"])
            self.send(manager2, "quit")
            self.assertEqual(manager2.wait(timeout=3), 0)


if __name__ == "__main__":
    unittest.main()
