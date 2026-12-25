"""Host checks for package provenance and path validation."""

import json
from pathlib import Path
import shutil
import tempfile
import unittest

import runner


class PackageValidation(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="sbk-op02-package-test-")
        self.addCleanup(self.scratch.cleanup)
        self.base = Path(self.scratch.name)
        self.root = self.base / "root"
        self.root.mkdir()

    def test_manifest_files_and_internal_relative_links(self):
        (self.root / "data").write_bytes(b"fixture")
        (self.root / "link").symlink_to("data")
        entries = runner.inventory(self.root)
        self.assertEqual(entries[0]["sha256"], runner.sha(self.root / "data"))
        self.assertEqual(entries[1], {"path": "link", "kind": "symlink", "target": "data"})

    def test_reject_link_outside_root(self):
        (self.base / "outside").write_text("sentinel")
        (self.root / "link").symlink_to("../outside")
        with self.assertRaises(ValueError):
            runner.inventory(self.root)

    def test_reject_absolute_link(self):
        (self.root / "file").touch()
        (self.root / "link").symlink_to(self.root / "file")
        with self.assertRaises(ValueError):
            runner.inventory(self.root)

    def test_reject_link_cycle(self):
        (self.root / "first").symlink_to("second")
        (self.root / "second").symlink_to("first")
        with self.assertRaises(ValueError):
            runner.inventory(self.root)

    def test_reject_modified_pinned_artifact(self):
        file = self.root / "data"
        file.write_text("old")
        pin = {"path": str(file), "sha256": runner.sha(file)}
        file.write_text("new")
        with self.assertRaises(ValueError):
            runner.pinned(pin)

    def fixtures(self):
        snapshot = self.base / "snapshot"
        target = self.root / "opt/sbk-op02/src"
        for name in runner.FIXTURE_PATHS:
            path = snapshot / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("fixture")
            destination = target / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, destination)
        return snapshot

    def test_compiled_source_fixture_alias(self):
        snapshot = self.fixtures()
        runner.fixture_alias(self.root, snapshot)
        self.assertEqual((self.root / "src/tests/fixtures/config/site/site.json").read_text(), "fixture")
        self.assertTrue(any(row["path"] == "src" and row["target"] == "opt/sbk-op02/src"
                            for row in runner.inventory(self.root)))

    def test_missing_compiled_source_fixture_rejected(self):
        with self.assertRaises(ValueError):
            runner.fixture_alias(self.root, self.base / "snapshot")
        self.assertFalse((self.root / "src").exists())

    def test_dangling_compiled_fixture_alias_rejected(self):
        snapshot = self.fixtures()
        (self.root / "src").symlink_to("missing")
        with self.assertRaises(ValueError):
            runner.fixture_alias(self.root, snapshot)

    def test_foreign_compiled_fixture_alias_rejected(self):
        snapshot = self.fixtures()
        (self.root / "src").symlink_to("opt")
        with self.assertRaises(ValueError):
            runner.fixture_alias(self.root, snapshot)
        with self.assertRaises(ValueError):
            runner.inventory(self.root)

    def test_changed_packaged_fixture_rejected(self):
        snapshot = self.fixtures()
        (self.root / "opt/sbk-op02/src" / runner.FIXTURE_PATHS[0]).write_text("changed")
        with self.assertRaises(ValueError):
            runner.fixture_alias(self.root, snapshot)
        self.assertFalse((self.root / "src").exists())

    def test_reject_manifest_traversal_before_creating_output(self):
        manifest = self.base / "source.sha256"
        manifest.write_text("0" * 64 + "  ../outside\n")
        config = {name: str(self.root) for name in ("source", "build", "sysroot", "python_debs", "host_root")}
        config.update(source_manifest={"path": str(manifest), "sha256": runner.sha(manifest)},
                      kernel={}, busybox={}, qemu_debs=[])
        inputs = self.base / "inputs.json"
        inputs.write_text(json.dumps(config))
        output = self.base / "output"
        with self.assertRaises(ValueError):
            runner.prepare(inputs, output)
        self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
