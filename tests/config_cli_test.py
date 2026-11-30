"""Check the shipped CLI contract against the actual executable."""
import json
import fcntl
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

    def test_profile_256_mib_checks_ethernet_before_validation_and_lab_start(self):
        fixtures = SOURCE / "configs/lab"
        valid = fixtures / "lab-2rs485-2eth.hardware.json"
        document = json.loads((fixtures / "lab-3rs485-4eth.hardware.json").read_text())
        document["ethernet_ports"].pop()
        with tempfile.TemporaryDirectory() as temporary:
            oversized = Path(temporary) / "hardware.json"
            oversized.write_text(json.dumps(document), encoding="utf-8")
            for args, errors in ((("--validate-hardware",), "errors"),
                                 (("--run-lab", "--duration-ms", "1"), "profile_errors")):
                with self.subTest(mode=args[0]):
                    accepted = self.run_cli(*args, "--profile-256-mib", "--hardware-config", valid)
                    self.assertEqual(accepted.returncode, 0, accepted.stdout + accepted.stderr)
                    rejected = self.run_cli(*args, "--profile-256-mib", "--hardware-config", oversized)
                    self.assertEqual(rejected.returncode, 4, rejected.stdout + rejected.stderr)
                    final = json.loads(rejected.stdout.splitlines()[-1] if errors == "profile_errors" else rejected.stdout)
                    self.assertEqual(final[errors][0]["code"], "hardware_capacity_exceeded")
                    self.assertEqual(final[errors][0]["path"], "/ethernet_ports")
                    self.assertNotIn("inventory", final)
                    if errors == "profile_errors":
                        self.assertIsNone(final["registry"])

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

    def test_trailing_selector_is_rejected_consistently_by_both_modes(self):
        document = json.loads((SOURCE / "configs/lab/lab-1rs485-1eth.hardware.json").read_text())
        document["rs485_ports"][0]["device"] += "/"
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "hardware.json"
            path.write_text(json.dumps(document))
            result = self.validate(path)
            self.assertEqual(result.returncode, 4)
            self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "noncanonical_device_path")
            lab = self.run_cli("--run-lab", "--hardware-config", path, "--duration-ms", "1")
            self.assertEqual(lab.returncode, 4)
            final = json.loads(lab.stdout.splitlines()[-1])
            self.assertEqual(final["profile_errors"][0]["code"], "noncanonical_device_path")
            self.assertIsNone(final["registry"])

    def test_reserved_interface_names_are_rejected_by_both_modes(self):
        document = json.loads((SOURCE / "configs/lab/lab-1rs485-1eth.hardware.json").read_text())
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "hardware.json"
            for name in (".", ".."):
                with self.subTest(name=name):
                    document["ethernet_ports"][0]["match"] = {"name": name}
                    path.write_text(json.dumps(document))
                    result = self.validate(path)
                    self.assertEqual(result.returncode, 4)
                    self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "schema_violation")
                    lab = self.run_cli("--run-lab", "--hardware-config", path, "--duration-ms", "1")
                    self.assertEqual(lab.returncode, 4)
                    final = json.loads(lab.stdout.splitlines()[-1])
                    self.assertEqual(final["profile_errors"][0]["code"], "schema_violation")
                    self.assertIsNone(final["registry"])

    def test_embedded_schema_works_without_source_working_directory(self):
        fixture = SOURCE / "configs/lab/lab-1rs485-1eth.hardware.json"
        with tempfile.TemporaryDirectory() as temp:
            result = subprocess.run([str(BINARY), "--validate-hardware", "--hardware-config",
                                     str(fixture)], cwd=temp, capture_output=True, text=True,
                                    timeout=10, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_output_failure_is_reported_in_every_nonlab_mode(self):
        fixture = SOURCE / "configs/lab/lab-1rs485-1eth.hardware.json"
        for arguments in (("--help",), ("--version",), (), ("--unknown",),
                          ("--validate-hardware", "--hardware-config", str(fixture)),
                          ("--validate-hardware", "--hardware-config", "/missing/config.json")):
            with self.subTest(arguments=arguments), open("/dev/full", "wb") as output:
                result = subprocess.run([str(BINARY), *arguments], stdout=output,
                                        stderr=subprocess.PIPE, timeout=3, check=False)
                self.assertEqual(result.returncode, 8, result.stderr)

    def test_closed_and_full_pipes_return_output_error(self):
        for full in (False, True):
            with self.subTest(full=full):
                read_fd, write_fd = os.pipe2(os.O_NONBLOCK)
                try:
                    if full:
                        fcntl.fcntl(write_fd, fcntl.F_SETPIPE_SZ, 4096)
                        os.write(write_fd, b"x" * 4096)
                    else:
                        os.close(read_fd)
                        read_fd = -1
                    result = subprocess.run([str(BINARY), "--help"], stdout=write_fd,
                                            stderr=subprocess.PIPE, timeout=3, check=False)
                    self.assertEqual(result.returncode, 8, result.stderr)
                finally:
                    os.close(write_fd)
                    if read_fd >= 0:
                        os.close(read_fd)

    def test_large_inventory_is_output_completely(self):
        document = json.loads((SOURCE / "configs/lab/lab-1rs485-1eth.hardware.json").read_text())
        serial, ethernet = document["rs485_ports"][0], document["ethernet_ports"][0]
        document["rs485_ports"] = [dict(serial, id=f"s{i:02d}" + "s" * 61,
                                           device="/dev/" + str(i) + "s" * 240) for i in range(64)]
        document["ethernet_ports"] = [dict(ethernet, id=f"e{i:02d}" + "e" * 61,
                                              match={"of_path": "/soc/" + str(i) + "e" * 240})
                                      for i in range(64)]
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "hardware.json"
            path.write_text(json.dumps(document))
            result = self.validate(path)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertGreater(len(result.stdout), 32768)
            self.assertEqual(json.loads(result.stdout)["port_counts"], {"rs485": 64, "ethernet": 64})


if __name__ == "__main__":
    unittest.main(verbosity=2)
