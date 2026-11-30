"""Run the opt-in Unix IPC lab as three distinct, unprivileged service UIDs."""

import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import unittest


LAB = Path(sys.argv.pop(1)).resolve()
MANAGER_UID = 65531
NETWORK_UID = 65532
OUTSIDER_UID = 65533


class ManagerUnixSpike(unittest.TestCase):
    def setUp(self):
        self.require_root()
        scratch = tempfile.TemporaryDirectory(prefix="sbk-unix-spike-")
        self.addCleanup(scratch.cleanup)
        base = Path(scratch.name)
        # The durable store walks ancestors with O_RDONLY directory handles.
        base.chmod(0o755)
        endpoint = base / "endpoint"
        endpoint.mkdir(mode=0o711)
        os.chown(endpoint, MANAGER_UID, MANAGER_UID)
        self.endpoint = endpoint / "manager.sock"
        self.store = base / "store"
        self.store.mkdir(mode=0o700)
        os.chown(self.store, MANAGER_UID, MANAGER_UID)

    @staticmethod
    def require_root():
        if os.geteuid() != 0:
            raise RuntimeError("run this lab with a Linux test supervisor that can spawn distinct UIDs")

    def start(self, uid, *args):
        child = subprocess.Popen(
            [str(LAB), *map(str, args)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            user=uid,
            group=uid,
            extra_groups=[],
        )
        self.addCleanup(self.stop, child)
        return child

    @staticmethod
    def stop(child):
        if child.poll() is None:
            child.kill()
        child.communicate(timeout=3)

    def event(self, child, expected):
        self.assertTrue(select.select([child.stdout], [], [], 7)[0], expected)
        line = child.stdout.readline()
        self.assertTrue(line, (expected, child.poll()))
        value = json.loads(line)
        self.assertEqual(value["event"], expected, value)
        return value

    def command(self, child, request, expected):
        child.stdin.write(request + "\n")
        child.stdin.flush()
        return self.event(child, expected)

    def finish(self, child):
        child.stdin.write("quit\n")
        child.stdin.flush()
        code = child.wait(timeout=7)
        self.assertEqual(code, 0, (child.stdout.read(), child.stderr.read()))

    def manager(self):
        child = self.start(MANAGER_UID, "serve", self.endpoint, self.store, NETWORK_UID)
        self.event(child, "listening")
        return child

    def network(self):
        child = self.start(NETWORK_UID, "network", self.endpoint, MANAGER_UID)
        return child, self.event(child, "registered")

    def take(self, manager, network):
        self.assertTrue(self.command(manager, "apply", "apply")["accepted"])
        return self.command(network, "take", "delivery")

    def test_uid_authorization_and_receipt(self):
        manager = self.manager()
        outsider = self.start(OUTSIDER_UID, "denied", self.endpoint, MANAGER_UID)
        self.event(outsider, "denied")
        self.assertEqual(outsider.wait(timeout=3), 0)
        status = self.command(manager, "status", "status")
        self.assertEqual(status["rejected"], 1)
        self.assertEqual(status["requests"], 0)

        wrong_manager = self.start(NETWORK_UID, "denied", self.endpoint, OUTSIDER_UID)
        self.event(wrong_manager, "denied")
        self.assertEqual(wrong_manager.wait(timeout=3), 0)
        self.assertEqual(self.command(manager, "status", "status")["requests"], 0)

        network, _ = self.network()
        self.command(network, "check-role", "role_checked")
        delivery = self.take(manager, network)
        receipt = self.command(network, "complete", "applied")
        self.assertEqual(delivery["revision"], receipt["revision"])
        self.assertTrue(self.command(manager, "status", "status")["applied"])
        self.finish(network)
        self.finish(manager)

    def test_manager_and_network_restart(self):
        manager = self.manager()
        network, old = self.network()
        original = self.take(manager, network)
        manager.kill()
        self.assertLess(manager.wait(timeout=3), 0)
        self.command(network, "lost", "lost")
        # A trusted lab supervisor removes this known endpoint after the
        # process exits. Socket path recovery is a separate deployment concern.
        self.endpoint.unlink()
        manager = self.manager()
        new = self.command(network, "reconnect", "reconnected")
        self.assertNotEqual(new["owner"], old["owner"])
        self.assertNotEqual(new["session"], old["session"])
        self.assertEqual(new["revision"], original["revision"])

        abandoned = self.take(manager, network)
        self.assertNotEqual(abandoned["apply"], original["apply"])
        network.kill()
        self.assertLess(network.wait(timeout=3), 0)
        network, restarted = self.network()
        self.assertEqual(restarted["owner"], new["owner"])
        self.assertNotEqual(restarted["session"], new["session"])
        self.command(network, "empty", "empty")
        fresh = self.take(manager, network)
        self.assertNotEqual(fresh["apply"], abandoned["apply"])
        self.assertEqual(self.command(network, "complete", "applied")["revision"], fresh["revision"])
        self.assertTrue(self.command(manager, "status", "status")["applied"])
        self.finish(network)
        self.finish(manager)

    def test_slow_reader_releases_connection(self):
        manager = self.manager()
        pressure = self.start(NETWORK_UID, "pressure", self.endpoint, MANAGER_UID)
        offered = self.event(pressure, "flood_done")["sent"]
        deadline = time.monotonic() + 4
        while True:
            stats = self.command(manager, "status", "status")
            if stats["slow_readers"] == 1:
                break
            self.assertLess(time.monotonic(), deadline, stats)
            time.sleep(0.02)
        self.assertGreater(stats["requests"], 0)
        self.assertLess(stats["requests"], 128)
        self.assertLessEqual(stats["requests"], offered)
        self.assertGreater(stats["reply_bytes_peak"], 0)
        self.assertLessEqual(stats["reply_bytes_peak"], (128 * 1024) + 4)

        network, _ = self.network()
        delivery = self.take(manager, network)
        self.assertEqual(self.command(network, "complete", "applied")["revision"], delivery["revision"])
        self.finish(pressure)
        self.finish(network)
        self.finish(manager)


if __name__ == "__main__":
    unittest.main(verbosity=2)
