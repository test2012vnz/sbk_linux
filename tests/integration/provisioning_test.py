"""Actual filesystem regression for provisioning in a private temporary root."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from gateway_permissions import module


class Provisioning(unittest.TestCase):
    def setUp(self):
        if os.geteuid() != 0:
            self.skipTest("isolated root required for numeric UID provisioning")
        temporary = tempfile.TemporaryDirectory(prefix="sbk-provision-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.root.chmod(0o755)
        self.source = self.root / "factory.json"
        self.source.write_text('{"revision":1}')
        self.provisioner = module(Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-provision.py", "provisioner")
        self.manifest = {"schema_version": 1, "root": str(self.root), "entries": [
            {"path": "manager", "kind": "directory", "uid": 21001, "gid": 21001, "mode": 0o700},
            {"path": "manager/config.json", "kind": "file", "uid": 21001, "gid": 21001, "mode": 0o600,
             "source": str(self.source), "policy": "preserve"}]}

    def test_repeated_provision_preserves_identity_and_custom_configuration(self):
        self.provisioner.provision(self.manifest)
        identity = (self.root / "identity.json").read_bytes()
        active = self.root / "manager/config.json"
        active.write_text('{"revision":7}')
        self.provisioner.provision(self.manifest)
        self.assertEqual(active.read_text(), '{"revision":7}')
        self.assertEqual((self.root / "identity.json").read_bytes(), identity)

    def test_immutable_key_conflict_is_not_replaced(self):
        self.manifest["entries"][1]["policy"] = "immutable"
        self.provisioner.provision(self.manifest)
        self.source.write_text('{"revision":2}')
        with self.assertRaises(ValueError):
            self.provisioner.provision(self.manifest)
        self.assertEqual((self.root / "manager/config.json").read_text(), '{"revision":1}')

    def test_symlink_directory_cannot_escape_deployment(self):
        outside = self.root / "outside"
        outside.mkdir()
        (self.root / "manager").symlink_to(outside, target_is_directory=True)
        with self.assertRaises(ValueError):
            self.provisioner.provision(self.manifest)
        self.assertFalse((outside / "config.json").exists())

    def test_wrong_owner_fails_without_repair(self):
        self.provisioner.provision(self.manifest)
        os.chown(self.root / "manager/config.json", 21002, 21002)
        with self.assertRaises(ValueError):
            self.provisioner.provision(self.manifest)
        self.assertEqual((self.root / "manager/config.json").stat().st_uid, 21002)

    def test_interrupted_publish_recovers_without_changing_active(self):
        self.provisioner.provision(self.manifest)
        active = self.root / "manager/config.json"
        os.link(active, active.with_name(active.name + ".provision-new"))
        self.provisioner.provision(self.manifest)
        self.assertEqual(active.stat().st_nlink, 1)
        self.assertEqual(active.read_text(), '{"revision":1}')

    def test_interrupted_unpublished_file_is_retried(self):
        self.provisioner.provision(self.manifest)
        active = self.root / "manager/config.json"
        active.unlink()
        temporary = active.with_name(active.name + ".provision-new")
        temporary.write_text('partial')
        self.provisioner.provision(self.manifest)
        self.assertEqual(active.read_text(), '{"revision":1}')
        self.assertFalse(temporary.exists())


if __name__ == "__main__":
    if os.geteuid() != 0:
        sys.exit(77)
    unittest.main()
