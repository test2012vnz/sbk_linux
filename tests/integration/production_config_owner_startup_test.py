"""Exercise the installed ConfigOwner entrypoint without manufacturing boot proof."""

import copy
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


BINARY = Path(sys.argv.pop(1)).resolve()
HARDWARE = Path(__file__).resolve().parents[1] / "fixtures/config/site/lab-2eth.hardware.json"


@unittest.skipUnless(os.getuid() == 0 and os.geteuid() == 0, "requires root bootstrap fixture")
class ProductionConfigOwnerStartup(unittest.TestCase):
    def test_rejects_unverified_or_ambiguous_startup_before_touching_store_or_ipc(self):
        with tempfile.TemporaryDirectory(prefix="sbk-config-owner-", dir="/run") as directory:
            root = Path(directory)
            settings = root / "manager.json"
            hardware = root / "hardware.json"
            shutil.copyfile(HARDWARE, hardware)
            hardware.chmod(0o600)
            manifest = {
                "schema_version": 1, "hardware_config": str(hardware), "store": str(root / "store"),
                "ipc": {"endpoint_directory": str(root / "ipc"), "secret_key_file": str(root / "keys/server.secret"),
                        "peers": {role: str(root / "keys" / role) for role in ("network_read", "wan_write", "network_owner")}},
                "config_branches": {
                    "uid": 23103, "gid": 23103, "install_context_root": str(root / "install"),
                    "selection_root": str(root / "selection"), "registry_root": str(root / "registry"),
                    "branches_root": str(root / "branches"), "legacy_branch_id": "a" * 32,
                    "installed_trust": str(root / "missing-trust.json"),
                    "boot_policy": {"mtd_name": "boot-env", "mtd_bytes": 65536, "erase_bytes": 4096,
                                    "environment_bytes": 4096, "maximum_attempts": 3, "environment_offset": 0,
                                    "slots": [{"id": "slot-a", "bootname": "A", "serial": "root-a"},
                                              {"id": "slot-b", "bootname": "B", "serial": "root-b"}]},
                },
            }

            def rejected(path=settings, expected=1, **kwargs):
                result = subprocess.run([BINARY, "--config", path], capture_output=True, timeout=4, **kwargs)
                self.assertEqual(result.returncode, expected, result)
                self.assertEqual(result.stdout, b"")
                for name in ("ipc", "store", "registry", "branches", "keys"):
                    self.assertFalse((root / name).exists())

            settings.write_text(json.dumps(manifest))
            settings.chmod(0o600)
            rejected()
            alias = root / "alias.json"
            alias.symlink_to(settings)
            rejected(alias)
            settings.chmod(0o666)
            rejected()
            settings.chmod(0o600)
            settings.write_text(json.dumps(manifest)[:-1] + ', "schema_version": 1}')
            rejected()
            for option in ("root_writer", "wan_write"):
                unsafe = copy.deepcopy(manifest)
                unsafe[option] = {"enabled": True}
                settings.write_text(json.dumps(unsafe))
                rejected()
            archive = manifest | {"root_wan_archive": {"mount": str(root / "archive"),
                "uuid": "20c90cb0-b150-4fa0-a219-4cf7602ac2a2",
                "partition": {"number": 10, "start_sector": 2048, "sectors": 1024}}}
            settings.write_text(json.dumps(archive))
            rejected()
            read, write = os.pipe2(os.O_CLOEXEC | os.O_NONBLOCK)
            try:
                for fd in (read, write):
                    result = subprocess.run([BINARY, "--config", settings, "--wan-revocation-fd", str(fd)],
                                            pass_fds=(fd,), capture_output=True, timeout=4)
                    self.assertEqual(result.returncode, 1, result)
                    self.assertEqual(result.stdout, b"")
            finally:
                os.close(read)
                os.close(write)
            rejected(expected=2, user=65534, group=65534, extra_groups=[])


if __name__ == "__main__":
    unittest.main()
