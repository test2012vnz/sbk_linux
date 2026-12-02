"""Verify launcher credentials with real kernel IDs, groups and capabilities."""

import json
import os
from pathlib import Path
import subprocess
import sys
import unittest
from gateway_permissions import module


class Credentials(unittest.TestCase):
    def setUp(self):
        self.supervisor = module(Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py", "credentials_supervisor")

    def test_drop_clears_groups_and_capabilities_and_prevents_regaining_root(self):
        identity = self.supervisor.credentials({"uid": 21002, "gid": 21002, "groups": [21001]}, "runtime")
        code = 'import os,json\ns=open("/proc/self/status").read()\ntry:\n os.setuid(0)\n root=True\nexcept PermissionError: root=False\nprint(json.dumps({"uid":os.getresuid(),"gid":os.getresgid(),"groups":os.getgroups(),"root":root,"status":s}))'
        child = subprocess.run([sys.executable, "-B", "-c", code], capture_output=True, timeout=3,
                               preexec_fn=lambda: self.supervisor.enter_credentials(identity), check=True)
        value = json.loads(child.stdout)
        self.assertEqual(value["uid"], [21002] * 3)
        self.assertEqual(value["gid"], [21002] * 3)
        self.assertEqual(value["groups"], [21001])
        self.assertFalse(value["root"])
        self.assertIn("CapEff:\t0000000000000000", value["status"])
        self.assertIn("CapPrm:\t0000000000000000", value["status"])
        self.assertIn("CapAmb:\t0000000000000000", value["status"])
        self.assertIn("NoNewPrivs:\t1", value["status"])

    def test_invalid_privilege_requests_are_rejected(self):
        for value, name in (({"uid": 0, "gid": 1}, "manager"),
                            ({"uid": 21001, "gid": 21001, "capabilities": ["net_admin"]}, "runtime"),
                            ({"uid": 21004, "gid": 21004, "capabilities": ["sys_admin"]}, "net-agent"),
                            ({"uid": 21001, "gid": 21001, "groups": [0]}, "manager")):
            with self.subTest(value=value), self.assertRaises(ValueError):
                self.supervisor.credentials(value, name)


if __name__ == "__main__":
    if os.geteuid() != 0:
        sys.exit(77)
    unittest.main()
