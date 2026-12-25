"""Exercise the actual development process, JSONL, signals and output failures."""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import selectors
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest

BINARY = Path(sys.argv[1]).resolve()
SOURCE = Path(sys.argv[2]).resolve()
VALIDATION_ONLY = Path(sys.argv[3]).resolve()
sys.argv = [sys.argv[0]]


def fixture(name="lab-1rs485-1eth.hardware.json"):
    return SOURCE / "configs/lab" / name


class RuntimeLabProcessTest(unittest.TestCase):
    def setUp(self):
        self.children = []
        self.buffers = {}

    def tearDown(self):
        for child in self.children:
            if child.poll() is None:
                child.kill()
            child.wait(timeout=5)
            for stream in (child.stdout, child.stderr):
                if stream is not None:
                    stream.close()

    def spawn(self, path=None, *arguments, stdout=subprocess.PIPE, env=None):
        child = subprocess.Popen(
            [str(BINARY), "--run-lab", "--hardware-config", str(path or fixture()), *arguments],
            stdin=subprocess.DEVNULL, stdout=stdout, stderr=subprocess.PIPE, bufsize=0,
            start_new_session=True, env=env)
        self.children.append(child)
        self.buffers[child] = b""
        return child

    def event(self, child, timeout=5):
        deadline = time.monotonic() + timeout
        with selectors.DefaultSelector() as selector:
            selector.register(child.stdout, selectors.EVENT_READ)
            while True:
                pending = self.buffers[child]
                if b"\n" in pending:
                    line, self.buffers[child] = pending.split(b"\n", 1)
                    return json.loads(line)
                self.assertLess(len(pending), 256 * 1024)
                remaining = deadline - time.monotonic()
                self.assertGreater(remaining, 0, "Timed out waiting for JSONL")
                self.assertTrue(selector.select(remaining), "Timed out waiting for stdout")
                chunk = os.read(child.stdout.fileno(), 4096)
                self.assertTrue(chunk, "Process exited without the expected event")
                self.buffers[child] += chunk

    def started(self, child):
        self.assertEqual(self.event(child)["event"], "starting")
        event = self.event(child)
        self.assertEqual(event["event"], "started")
        return event

    def assert_simulated(self, event):
        self.assertEqual(event["format_version"], 1)
        self.assertEqual(event["mode"], "lab")
        self.assertEqual(event["scope"], "runtime_lab")
        self.assertTrue(event["simulated"])
        self.assertFalse(event["resources_verified"])
        self.assertFalse(event["ready_for_control"])

    def test_duration_and_port_matrix_use_one_executable(self):
        for serial, ethernet, phase in ((1, 1, "running"), (2, 2, "degraded"), (3, 4, "running")):
            with self.subTest(serial=serial, ethernet=ethernet):
                path = fixture(f"lab-{serial}rs485-{ethernet}eth.hardware.json")
                before = time.monotonic()
                child = self.spawn(path, "--duration-ms", "120")
                start = self.started(child)
                self.assert_simulated(start)
                self.assertEqual(start["lifecycle"], phase)
                self.assertEqual(start["port_counts"], {"rs485": serial, "ethernet": ethernet})
                self.assertEqual(start["worker_count"], serial + ethernet)
                profile_bytes = path.read_bytes()
                self.assertEqual(start["profile"]["sha256"], hashlib.sha256(profile_bytes).hexdigest())
                inventory = json.loads(profile_bytes)
                expected_ports = sorted((kind, port["id"], port["required"])
                                        for kind in ("rs485", "ethernet") for port in inventory[f"{kind}_ports"])
                self.assert_ports(start, expected_ports, "healthy")
                self.assertRegex(start["registry"]["epoch"], r"^[0-9a-f]{32}$")
                self.assertNotEqual(start["registry"]["epoch"], "0" * 32)
                self.assertEqual(start["registry"]["generation"], 1)
                self.assertEqual(start["resource_error_total"], 5 if serial == 2 else 0)
                final = self.event(child)
                self.assertEqual(child.wait(timeout=5), 0)
                self.assert_simulated(final)
                self.assertEqual(final["event"], "stopped")
                self.assertEqual(final["stop_reason"], "duration")
                self.assertEqual(final["lifecycle"], "stopped")
                self.assertTrue(final["cleanup_complete"])
                self.assertEqual(final["workers_finished"], serial + ethernet)
                self.assert_ports(final, expected_ports, "stopped")
                self.assertEqual(final["registry"]["epoch"], start["registry"]["epoch"])
                self.assertGreater(final["registry"]["status_revision"], start["registry"]["status_revision"])
                self.assertGreaterEqual(time.monotonic() - before, 0.12)
                self.assertEqual(child.stdout.read(), b"")

    def assert_ports(self, event, expected, health):
        ports = event["ports"]
        self.assertEqual(sorted((port["kind"], port["id"], port["required"]) for port in ports), expected)
        for port in ports:
            self.assertEqual(set(port), {"kind", "id", "required", "availability", "health"})
            self.assertIsInstance(port["required"], bool)
            self.assertEqual(port["health"], health)
            if health == "healthy":
                self.assertEqual(port["availability"], "available")

    def test_sigint_and_sigterm_stop_within_budget(self):
        for requested, name in ((signal.SIGINT, "sigint"), (signal.SIGTERM, "sigterm")):
            with self.subTest(signal=name):
                child = self.spawn()
                self.started(child)
                # Every runtime thread must inherit the blocked signal mask.
                tasks = list((Path("/proc") / str(child.pid) / "task").iterdir())
                self.assertGreaterEqual(len(tasks), 4)
                blocked = 0
                for task in tasks:
                    line = next(line for line in (task / "status").read_text().splitlines() if line.startswith("SigBlk:"))
                    mask = int(line.split()[1], 16)
                    has_both = bool(mask & (1 << (signal.SIGINT - 1))) and bool(mask & (1 << (signal.SIGTERM - 1)))
                    blocked += int(has_both)
                    if task.name == str(child.pid):
                        self.assertTrue(has_both)
                # Linux temporarily adjusts the synchronous waiter's mask while
                # it waits. Main, workers and coordinator must remain blocked.
                self.assertGreaterEqual(blocked, len(tasks) - 1)
                before = time.monotonic()
                child.send_signal(requested)
                final = self.event(child)
                self.assertEqual(child.wait(timeout=5), 0)
                self.assertLess(time.monotonic() - before, 5)
                self.assertEqual(final["event"], "stopped")
                self.assertEqual(final["stop_reason"], name)
                self.assertEqual(final["received_signal"], requested)
                self.assertTrue(final["cleanup_complete"])

    def test_signal_after_starting_event_cancels_or_stops_cleanly(self):
        child = self.spawn(fixture("lab-3rs485-4eth.hardware.json"))
        self.assertEqual(self.event(child)["event"], "starting")
        before = time.monotonic()
        child.send_signal(signal.SIGTERM)
        final = self.event(child)
        if final["event"] == "started":
            final = self.event(child)
        self.assertEqual(child.wait(timeout=5), 0)
        self.assertLess(time.monotonic() - before, 5)
        self.assertEqual(final["event"], "stopped")
        self.assertEqual(final["stop_reason"], "sigterm")
        self.assertTrue(final["cleanup_complete"])

    def test_repeated_signals_are_consumed_during_cleanup(self):
        child = self.spawn()
        self.started(child)
        child.send_signal(signal.SIGINT)
        child.send_signal(signal.SIGTERM)
        final = self.event(child)
        self.assertEqual(child.wait(timeout=5), 0)
        self.assertIn(final["stop_reason"], ("sigint", "sigterm"))
        self.assertTrue(final["cleanup_complete"])

    def failed_start(self, path, exit_code, failure):
        child = self.spawn(path, "--duration-ms", "50")
        self.assertEqual(self.event(child)["event"], "starting")
        final = self.event(child)
        self.assertEqual(child.wait(timeout=5), exit_code)
        self.assertEqual(final["event"], "failed")
        self.assertEqual(final["failure"]["code"], failure)
        self.assertIsNone(final["registry"])
        self.assertIsNone(final["port_counts"])
        self.assertIsNone(final["ports"])
        self.assertTrue(final["cleanup_complete"])
        self.assert_simulated(final)
        return final

    def test_config_failures_keep_io_and_validation_exit_codes(self):
        self.failed_start(SOURCE / "tests/no-such-file.json", 3, "profile_failed")
        result = self.failed_start(SOURCE / "tests/fixtures/malformed.hardware.json", 4, "profile_failed")
        self.assertTrue(result["profile_errors"])
        with tempfile.TemporaryDirectory() as temporary:
            fifo = Path(temporary) / "input.fifo"
            os.mkfifo(fifo)
            self.failed_start(fifo, 3, "profile_failed")

    def test_untrusted_diagnostics_remain_bounded_utf8_and_redacted(self):
        document = json.loads(fixture().read_text())
        document["rs485_ports"][0]["extra_" + "x" * 240 + "ệ" * 100] = "private_value_should_not_be_echoed"
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "invalid-unicode.json"
            path.write_text(json.dumps(document, ensure_ascii=False), encoding="utf-8")
            result = self.failed_start(path, 4, "profile_failed")
            self.assertNotIn("private_value_should_not_be_echoed", json.dumps(result))
            for diagnostic in result["profile_errors"]:
                self.assertLessEqual(len(diagnostic["path"].encode("utf-8")), 256)
                self.assertLessEqual(len(diagnostic["message"].encode("utf-8")), 256)

    def test_production_profile_is_rejected_without_mock_fallback(self):
        document = json.loads(fixture().read_text())
        document["rs485_ports"][0]["adapter"] = "linux_termios"
        document["rs485_ports"][0]["direction"] = {"backend": "kernel_rs485", "rts_active_high": True}
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "production.json"
            document["environment"] = "production"
            path.write_text(json.dumps(document))
            self.failed_start(path, 6, "lab_required")
            document["environment"] = "lab"
            path.write_text(json.dumps(document))
            result = self.failed_start(path, 6, "resolution_failed")
            self.assertEqual(result["failure"]["detail"], "adapter_not_supported")

    def test_missing_required_backend_blocks_startup(self):
        document = json.loads(fixture("lab-2rs485-2eth.hardware.json").read_text())
        document["wifi"]["required"] = True
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "required-wifi.json"
            path.write_text(json.dumps(document))
            result = self.failed_start(path, 6, "resolution_failed")
            self.assertEqual(result["failure"]["detail"], "adapter_not_supported")

    def test_restarted_process_gets_a_new_epoch(self):
        epochs = []
        for _ in range(2):
            child = self.spawn(None, "--duration-ms", "20")
            epochs.append(self.started(child)["registry"]["epoch"])
            self.assertEqual(self.event(child)["event"], "stopped")
            self.assertEqual(child.wait(timeout=5), 0)
        self.assertNotEqual(*epochs)

    def test_hash_provider_failure_is_internal_not_invalid_input(self):
        with tempfile.TemporaryDirectory() as temporary:
            config = Path(temporary) / "openssl.cnf"
            config.write_text("openssl_conf = openssl_init\n[openssl_init]\nalg_section = algorithm_sect\n"
                              "[algorithm_sect]\ndefault_properties = provider=unavailable_for_test\n")
            environment = os.environ.copy()
            environment["OPENSSL_CONF"] = str(config)
            child = self.spawn(None, "--duration-ms", "1", env=environment)
            self.assertEqual(self.event(child)["event"], "starting")
            final = self.event(child)
            self.assertEqual(child.wait(timeout=5), 5)
            self.assertEqual(final["failure"]["code"], "internal_error")
            self.assertEqual(final["profile_errors"], [])
            self.assertIsNone(final["registry"])
            self.assertTrue(final["cleanup_complete"])

    def test_regular_file_fifo_replacement_never_blocks_input(self):
        with tempfile.TemporaryDirectory() as temporary:
            current = Path(temporary) / "hardware.json"
            alternate = Path(temporary) / "alternate"
            transit = Path(temporary) / "transit"
            current.write_bytes(fixture().read_bytes())
            os.mkfifo(alternate)
            stop = threading.Event()

            def swap():
                while not stop.is_set():
                    os.rename(current, transit)
                    os.rename(alternate, current)
                    os.rename(transit, alternate)

            changing = threading.Thread(target=swap)
            changing.start()
            try:
                for _ in range(20):
                    child = self.spawn(current, "--duration-ms", "1")
                    try:
                        stdout, stderr = child.communicate(timeout=5)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.communicate(timeout=3)
                        self.fail("Regular/FIFO replacement blocked startup beyond the lab budget")
                    self.assertIn(child.returncode, (0, 3), (stdout, stderr))
                    self.assertTrue(json.loads(stdout.splitlines()[-1])["cleanup_complete"])
            finally:
                stop.set()
                changing.join(timeout=2)
            self.assertFalse(changing.is_alive())

    def test_usage_modes_duplicates_and_duration_bounds(self):
        common = ["--run-lab", "--hardware-config", str(fixture())]
        invalid = [[], ["--run-lab"], common + ["--validate-hardware"], common + ["--run-lab"],
                   common + ["--hardware-config", str(fixture())], common + ["--duration-ms"],
                   common + ["--duration-ms", "10", "--duration-ms", "20"],
                   ["--validate-hardware", "--hardware-config", str(fixture()), "--duration-ms", "10"]]
        invalid += [common + ["--duration-ms", value]
                    for value in ("0", "-1", "+1", "1.5", "1x", "", " 2", "86400001", "9999999999999999999999")]
        for arguments in invalid:
            with self.subTest(arguments=arguments):
                result = subprocess.run([str(BINARY), *arguments], capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "usage_error")

    def test_validation_only_build_has_no_lab_handler(self):
        result = subprocess.run([str(VALIDATION_ONLY), "--run-lab", "--hardware-config", str(fixture())],
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(json.loads(result.stdout)["errors"][0]["code"], "usage_error")
        help_result = subprocess.run([str(VALIDATION_ONLY), "--help"], capture_output=True, text=True, timeout=5)
        self.assertNotIn("--run-lab", help_result.stdout)

    def test_closed_stdout_returns_output_error_after_cleanup(self):
        child = self.spawn()
        self.started(child)
        child.stdout.close()
        child.send_signal(signal.SIGTERM)
        self.assertEqual(child.wait(timeout=5), 8)

    def test_full_stdout_pipe_does_not_hold_process(self):
        reader, writer = os.pipe()
        try:
            capacity = fcntl.fcntl(writer, fcntl.F_SETPIPE_SZ, 4096)
            self.assertEqual(os.write(writer, b"x" * capacity), capacity)
            before = time.monotonic()
            child = self.spawn(stdout=writer)
            os.close(writer)
            writer = -1
            self.assertEqual(child.wait(timeout=5), 8)
            self.assertLess(time.monotonic() - before, 5)
        finally:
            os.close(reader)
            if writer != -1:
                os.close(writer)


    def test_primary_resolution_failure_uses_full_fatal_entry(self):
        for optional_count in (1, 32):
            for reverse in (False, True):
                with self.subTest(optional_count=optional_count, reverse=reverse):
                    document = json.loads(fixture().read_text())
                    template = document["rs485_ports"][0]
                    ports = [dict(template, id=f"optional_{i:02d}", device=f"/dev/optional_{i:02d}",
                                  adapter="linux_termios", direction={"backend": "kernel_rs485", "rts_active_high": True}, required=False)
                             for i in range(optional_count)]
                    # Optional-only failures remain usable in degraded mode.
                    with tempfile.TemporaryDirectory() as temporary:
                        path = Path(temporary) / "hardware.json"
                        document["rs485_ports"] = ports
                        path.write_text(json.dumps(document))
                        child = self.spawn(path, "--duration-ms", "1")
                        self.assertEqual(self.started(child)["lifecycle"], "degraded")
                        self.event(child)
                        self.assertEqual(child.wait(timeout=5), 0)
                        ports.append(dict(template, id="required_bus", device="/dev/required_bus",
                                          adapter="linux_termios", direction={"backend": "kernel_rs485", "rts_active_high": True}))
                        if reverse:
                            ports.reverse()
                        path.write_text(json.dumps(document))
                        child = self.spawn(path, "--duration-ms", "1")
                        self.assertEqual(self.event(child)["event"], "starting")
                        final = self.event(child)
                        self.assertEqual(child.wait(timeout=5), 6)
                        self.assertEqual(final["failure"]["detail"], "adapter_not_supported")
                        self.assertEqual(final["failure"]["resource"]["id"], "required_bus")


if __name__ == "__main__":
    unittest.main(verbosity=2)
