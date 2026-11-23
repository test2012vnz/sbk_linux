"""Check the shipped CLI contract against the actual executable."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv[1]).resolve()
SOURCE = Path(sys.argv[2]).resolve()
sys.argv = [sys.argv[0]]


class HardwareCliTest(unittest.TestCase):
    def run_cli(self, *arguments):
        return subprocess.run([str(BINARY), *map(str, arguments)], capture_output=True,
                              text=True, timeout=10, check=False)

    def validate(self, file):
        return self.run_cli("--validate-hardware", "--hardware-config", file)

    def test_public_name_in_help_and_version(self):
        version = self.run_cli("--version")
        self.assertEqual(version.returncode, 0)
        self.assertRegex(version.stdout.strip(), r"^sbk-edge-runtime \d+\.\d+\.\d+$")
        help_result = self.run_cli("--help")
        self.assertEqual(help_result.returncode, 0)
        self.assertIn("Usage: sbk-edge-runtime --validate-hardware", help_result.stdout)

    def test_same_executable_inventory_matrix_and_readiness(self):
        for serial, ethernet in ((1, 1), (2, 2), (3, 4)):
            with self.subTest(serial=serial, ethernet=ethernet):
                result = self.validate(SOURCE / "configs/lab" /
                                       f"lab-{serial}rs485-{ethernet}eth.hardware.json")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                output = json.loads(result.stdout)
                self.assertEqual(output["status"], "valid")
                self.assertEqual(output["port_counts"], {"rs485": serial, "ethernet": ethernet})
                self.assertFalse(output["resources_verified"])
                self.assertFalse(output["ready_for_control"])
                self.assertEqual(output["validation_scope"], "configuration_only")

    def test_invalid_input_exit_codes_and_no_inventory(self):
        for name, code in (("malformed", "malformed_json"),
                           ("duplicate-key", "duplicate_json_key"),
                           ("unsupported-version", "unsupported_schema_version"),
                           ("unsupported-adapter", "unsupported_adapter")):
            with self.subTest(name=name):
                result = self.validate(SOURCE / "tests/fixtures" / f"{name}.hardware.json")
                self.assertEqual(result.returncode, 4)
                output = json.loads(result.stdout)
                self.assertEqual(output["errors"][0]["code"], code)
                self.assertNotIn("inventory", output)

    def test_no_required_argument_is_usage_error(self):
        result = self.run_cli()
        self.assertEqual(result.returncode, 2)
        self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "usage_error")

    def test_missing_file_is_io_error(self):
        result = self.validate(SOURCE / "tests/no-such-file.json")
        self.assertEqual(result.returncode, 3)
        self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "input_io_error")

    def test_large_file_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            file = Path(temp) / "oversized.json"
            file.write_bytes(b" " * (1024 * 1024 + 1))
            result = self.validate(file)
            self.assertEqual(result.returncode, 4)
            self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "input_too_large")

    def test_fifo_is_rejected_without_waiting_for_writer(self):
        with tempfile.TemporaryDirectory() as temp:
            file = Path(temp) / "not-a-regular-file"
            os.mkfifo(file)
            result = self.validate(file)
            self.assertEqual(result.returncode, 3)

    def test_embedded_schema_works_without_source_working_directory(self):
        fixture = SOURCE / "configs/lab/lab-1rs485-1eth.hardware.json"
        with tempfile.TemporaryDirectory() as temp:
            result = subprocess.run([str(BINARY), "--validate-hardware", "--hardware-config",
                                     str(fixture)], cwd=temp, capture_output=True, text=True,
                                    timeout=10, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
