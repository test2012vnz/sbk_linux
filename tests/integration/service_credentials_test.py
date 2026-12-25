"""Verify launcher credentials with real kernel IDs, groups and capabilities."""

from contextlib import contextmanager
import ctypes
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from gateway_permissions import module


SUPERVISOR = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"


class Credentials(unittest.TestCase):
    def setUp(self):
        self.supervisor = module(SUPERVISOR, "credentials_supervisor")

    @contextmanager
    def deployment(self, capabilities, preexec_fn=None):
        with tempfile.TemporaryDirectory(prefix="sbk-net-agent-caps-") as directory:
            status = Path(directory) / "status.json"
            manifest = Path(directory) / "services.json"
            service = {"id": "net-agent", "command": ["/usr/bin/sleep", "15"]}
            if capabilities is not None:
                service["credentials"] = {"uid": 21004, "gid": 21004, "capabilities": capabilities}
            manifest.write_text(json.dumps({"schema_version": 1, "status_file": str(status), "services": [service]}))
            child = subprocess.Popen([sys.executable, "-B", SUPERVISOR, manifest],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     preexec_fn=preexec_fn)
            try:
                yield child, status
            finally:
                if child.poll() is None:
                    child.terminate()
                try:
                    child.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.communicate(timeout=3)

    def wait_service(self, child, status, ready):
        deadline = time.monotonic() + 4
        while child.poll() is None and time.monotonic() < deadline:
            if status.exists():
                service = json.loads(status.read_text())["services"]["net-agent"]
                if ready(service):
                    return service
            time.sleep(0.02)
        self.fail("net-agent did not reach the expected supervisor state")

    @staticmethod
    def process_status(pid):
        return dict(line.split(":", 1) for line in Path(f"/proc/{pid}/status").read_text().splitlines() if ":" in line)

    def test_drop_clears_groups_and_capabilities_and_prevents_regaining_root(self):
        identity = self.supervisor.credentials({"uid": 21002, "gid": 21002, "groups": [21001]}, "runtime")
        code = 'import os,json\ns=open("/proc/self/status").read()\ntry:\n os.setuid(0)\n root=True\nexcept PermissionError: root=False\nprint(json.dumps({"uid":os.getresuid(),"gid":os.getresgid(),"groups":os.getgroups(),"root":root,"status":s}))'
        child = subprocess.run([sys.executable, "-B", "-c", code], capture_output=True, timeout=3,
                               preexec_fn=lambda: self.supervisor.enter_credentials(identity, drop_bounding=True), check=True)
        value = json.loads(child.stdout)
        self.assertEqual(value["uid"], [21002] * 3)
        self.assertEqual(value["gid"], [21002] * 3)
        self.assertEqual(value["groups"], [21001])
        self.assertFalse(value["root"])
        self.assertIn("CapEff:\t0000000000000000", value["status"])
        self.assertIn("CapPrm:\t0000000000000000", value["status"])
        self.assertIn("CapAmb:\t0000000000000000", value["status"])
        self.assertIn("CapBnd:\t0000000000000000", value["status"])
        self.assertIn("NoNewPrivs:\t1", value["status"])

    def test_supervised_net_agent_has_exact_caps_across_restart(self):
        requested = (1 << 12) | (1 << 13)  # CAP_NET_ADMIN and CAP_NET_RAW
        parent = int(self.process_status(os.getpid())["CapBnd"], 16)
        if parent & requested != requested:
            self.skipTest("test requires CAP_NET_ADMIN and CAP_NET_RAW in the parent's bounding set")
        for capabilities, mask in ((["net_admin", "net_raw"], requested), ([], 0)):
            with self.subTest(capabilities=capabilities), self.deployment(capabilities) as (child, status):
                first = self.wait_service(child, status, lambda service: service["pid"] is not None)["pid"]
                self.check_net_agent(first, child.pid, mask)
                os.kill(first, signal.SIGTERM)
                restarted = self.wait_service(child, status, lambda service: service["pid"] not in (None, first))
                self.assertEqual(restarted["restarts"], 1)
                self.check_net_agent(restarted["pid"], child.pid, mask)

    def check_net_agent(self, pid, parent, mask):
        status = self.process_status(pid)
        for field in ("CapInh", "CapPrm", "CapEff", "CapBnd", "CapAmb"):
            self.assertEqual(int(status[field], 16), mask, field)
        self.assertEqual(status["Uid"].split(), ["21004"] * 4)
        self.assertEqual(status["Gid"].split(), ["21004"] * 4)
        self.assertEqual(int(status["PPid"]), parent)
        self.assertEqual(status["NoNewPrivs"].strip(), "1")

    def test_supervisor_refuses_start_without_requested_capability(self):
        def remove_net_raw():
            library = ctypes.CDLL(None, use_errno=True)
            if library.prctl(24, 13, 0, 0, 0) != 0:  # PR_CAPBSET_DROP, CAP_NET_RAW
                raise OSError(ctypes.get_errno(), "test setup could not drop CAP_NET_RAW")

        with self.deployment(["net_raw"], preexec_fn=remove_net_raw) as (child, status):
            service = self.wait_service(child, status, lambda value: value["last_exit"] is not None)
            self.assertEqual(service["last_exit"], 126)
            self.assertIsNone(service["pid"])
            self.assertFalse(service["ready"])

    def test_supervisor_requires_net_agent_identity(self):
        with self.deployment(None) as (child, status):
            self.assertNotEqual(child.wait(timeout=3), 0)
            self.assertFalse(status.exists())

    def test_invalid_privilege_requests_are_rejected(self):
        for value, name in (({"uid": 0, "gid": 1}, "manager"),
                            ({"uid": 21001, "gid": 21001, "capabilities": ["net_admin"]}, "runtime"),
                            ({"uid": 21002, "gid": 21002, "capabilities": ["net_raw"]}, "manager-web"),
                            ({"uid": 21004, "gid": 21004, "capabilities": ["sys_admin"]}, "net-agent"),
                            ({"uid": 21004, "gid": 21004, "capabilities": ["net_raw", "net_raw"]}, "net-agent"),
                            ({"uid": 21004, "gid": 21004, "capabilities": [["net_raw"]]}, "net-agent"),
                            ({"uid": 21001, "gid": 21001, "groups": [0]}, "manager")):
            with self.subTest(value=value), self.assertRaises(ValueError):
                self.supervisor.credentials(value, name)


if __name__ == "__main__":
    if os.geteuid() != 0:
        sys.exit(77)
    unittest.main()
