"""Regression for supervisor input, ownership and lifecycle review."""

from contextlib import contextmanager
import json
import importlib.util
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

from gateway_boot_test import Gateway
from runtime_polling_test import cleanup


class SupervisorReview(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="sbk-startup-review-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.supervisor = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"
        script = self.root / "child.py"
        script.write_text('import json,sys\nprint(json.dumps({"event":"listening"}),flush=True)\n'
            'for line in sys.stdin:\n'
            ' value=json.loads(line)\n'
            ' if isinstance(value,dict) and "stderr" in value: print(json.dumps(value["stderr"]),file=sys.stderr,flush=True)\n'
            ' else: print(json.dumps(value),flush=True)\n')
        self.status = self.root / "status.json"
        self.marker = self.root / "maintenance.json"
        self.config = self.root / "services.json"
        self.config.write_text(json.dumps({"schema_version": 1, "status_file": str(self.status), "maintenance_file": str(self.marker),
            "services": [{"id": name, "command": [sys.executable, "-B", str(script)]} for name in ("manager", "runtime", "connector")]}))

    def module(self):
        specification = importlib.util.spec_from_file_location("supervisor_review", self.supervisor)
        module = importlib.util.module_from_spec(specification)
        specification.loader.exec_module(module)
        return module

    @contextmanager
    def process(self, optimized=False):
        child = subprocess.Popen([sys.executable, *( ["-O"] if optimized else []), "-B", self.supervisor, self.config],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        try:
            yield child, Gateway(child, self.status)
        finally:
            cleanup(child)

    def quiesce(self, gateway):
        gateway.wait(lambda state: len(state) == 3 and all(item["ready"] for item in state.values()))
        gateway.control({"action": "maintenance", "enabled": True, "services": ["runtime", "connector"]})
        gateway.wait(lambda state: gateway.maintenance() and gateway.maintenance()["phase"] == "quiesced")

    def drain_for(self, gateway, seconds=0.3):
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            gateway.drain()

    def test_optimized_python_cannot_release_pending_maintenance(self):
        with self.process(optimized=True) as (child, gateway):
            self.quiesce(gateway)
            gateway.control({"action": "maintenance", "enabled": False})
            self.drain_for(gateway)
            self.assertIsNotNone(gateway.maintenance())
            self.assertEqual(gateway.maintenance()["phase"], "quiesced")
            self.assertIsNone(gateway.snapshot()["runtime"]["pid"])

    def test_falsy_marker_is_rejected_before_any_child(self):
        for value in (None, {}, [], False, 0):
            with self.subTest(value=value):
                self.marker.write_text(json.dumps(value))
                with self.process() as (child, _):
                    try:
                        stdout, stderr = child.communicate(input=b"", timeout=1)
                    except subprocess.TimeoutExpired:
                        self.fail("invalid marker started a live supervisor")
                    self.assertNotEqual(child.returncode, 0)
                    self.assertNotIn(b"service_started", stdout)

    def test_second_supervisor_cannot_take_same_deployment(self):
        with self.process() as (_, first):
            first.wait(lambda state: len(state) == 3 and all(item["ready"] for item in state.values()))
            with self.process() as (child, _):
                try:
                    stdout, stderr = child.communicate(input=b"", timeout=1)
                except subprocess.TimeoutExpired:
                    self.fail("second supervisor admitted the same deployment")
                self.assertNotEqual(child.returncode, 0)
                self.assertNotIn(b"service_started", stdout)

    def test_partial_runtime_log_cannot_stop_other_services(self):
        with self.process() as (child, gateway):
            gateway.wait(lambda state: len(state) == 3 and all(item["ready"] for item in state.values()))
            manager = gateway.snapshot()["manager"]["pid"]
            gateway.send("runtime", '{"event":"runtime_config_status","active_revision":1}')
            self.drain_for(gateway)
            self.assertIsNone(child.poll())
            self.assertEqual(gateway.snapshot()["manager"]["pid"], manager)
            self.assertFalse(gateway.snapshot()["runtime"]["ready"])

    def test_stderr_cannot_confirm_reset(self):
        with self.process() as (_, gateway):
            self.quiesce(gateway)
            token = gateway.maintenance()["token"]
            gateway.send("manager", json.dumps({"stderr": {"event": "factory_reset", "outcome": "completed", "token": token}}))
            self.drain_for(gateway)
            self.assertEqual(gateway.maintenance()["phase"], "quiesced")

    def test_confirmed_fallback_is_ready_to_start_consumers(self):
        with self.process() as (_, gateway):
            gateway.wait(lambda state: len(state) == 3 and all(item["ready"] for item in state.values()))
            gateway.send("runtime", json.dumps({"event": "runtime_config_status", "desired_revision": 3, "active_revision": 2,
                "applied": 0, "failures": 1, "recoveries": 1}))
            gateway.wait(lambda state: state["runtime"]["status"].get("active_revision") == 2)
            self.assertTrue(gateway.snapshot()["runtime"]["ready"])

    def test_marker_io_failure_is_fatal_even_after_rename(self):
        module = self.module()
        with mock.patch.object(module.os, "fsync", side_effect=OSError("fixture sync fault")):
            with self.assertRaises(module.MarkerWriteError):
                module.write_marker(self.marker, {"phase": "held"})
        self.assertFalse(self.marker.exists())
        with mock.patch.object(module, "sync_directory", side_effect=OSError("fixture directory sync fault")):
            with self.assertRaises(module.MarkerWriteError):
                module.write_marker(self.marker, {"phase": "held"})
        self.assertEqual(json.loads(self.marker.read_text())["phase"], "held")

    def test_deployment_size_is_bounded(self):
        self.config.write_text(" " * (256 * 1024 + 1))
        with self.process(optimized=True) as (child, _):
            stdout, stderr = child.communicate(input=b"", timeout=1)
            self.assertNotEqual(child.returncode, 0)
            self.assertNotIn(b"service_started", stdout)

    def test_regular_file_reader_rejects_fifo_without_waiting(self):
        module = self.module()
        fifo = self.root / "fifo"
        import os
        os.mkfifo(fifo)
        with self.assertRaises(ValueError):
            module.read_json_file(fifo, 8192)


if __name__ == "__main__":
    unittest.main()
