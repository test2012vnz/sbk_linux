"""CLI behavior on offline captures and Linux file descriptors."""

import itertools
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from diagnostic_bundle import AVAILABILITY, MAX_LINE_BYTES, PORT_HEALTH, PORT_KINDS


ROOT = Path(__file__).resolve().parent
COMMAND = [sys.executable, str(ROOT / "diagnostic_bundle.py")]
FIXTURE = ROOT / "fixtures" / "runtime-lab.jsonl"


class DiagnosticBundleTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)
        self.capture = self.work / "capture.jsonl"
        self.events = [json.loads(line) for line in FIXTURE.read_text(encoding="utf-8").splitlines()]

    def invoke(self, *args):
        return subprocess.run([*COMMAND, *map(str, args)], capture_output=True, timeout=5)

    def write_events(self, *events):
        self.capture.write_text("\n".join(map(json.dumps, events)) + "\n", encoding="utf-8")
        return self.invoke(self.capture)

    def report(self, result):
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b"")
        return json.loads(result.stdout)

    def assert_error(self, result, status, code):
        self.assertEqual(result.returncode, status)
        self.assertEqual(result.stdout, b"")
        self.assertEqual(result.stderr, f"diagnostic_bundle: {code}\n".encode())

    def test_capture_trace_and_observed_health(self):
        report = self.report(self.invoke(FIXTURE))
        self.assertEqual(report["format"], "sbk.edge.diagnostic-bundle")
        self.assertEqual(report["version"], 1)
        self.assertEqual(report["freshness"], "not_evaluated")
        starting, started, failed = report["events"]
        self.assertIsNone(starting["view"])
        view = started["view"]
        self.assertEqual((view["profile_revision"], view["generation"], view["status_revision"]), (12, 2, 20))
        self.assertEqual(view["port_counts"], {"rs485": 2, "ethernet": 1})
        self.assertEqual({group["availability"] for group in view["port_status"]["rs485"]},
                         {"available", "unavailable"})
        self.assertIsNone(view["port_status"]["ethernet"][0]["health"])
        self.assertEqual(failed["health"]["failure_code"], "heartbeat_expired")
        self.assertEqual(failed["health"]["exit_code"], 7)
        self.assertIsNone(failed["view"])

    def test_older_v1_has_no_observed_port_status(self):
        started = self.events[1]
        del started["ports"]
        self.capture.write_text(json.dumps(started), encoding="utf-8")
        view = self.report(self.invoke(self.capture))["events"][0]["view"]
        self.assertIsNone(view["port_status"])
        self.assertEqual(view["port_counts"]["rs485"], 2)

    def test_redacts_even_ids_and_diagnostics(self):
        token = "op02_synthetic_token"
        started, failed = self.events[1:]
        started["profile"].update(id=token, sha256="a" * 64, password=token)
        started["ports"][0].update(id=token, selector=token)
        started["profile_errors"] = [{"message": token, "path": token}]
        started["configuration"] = {"private_key": token, "access_token": token}
        failed["failure"]["resource"]["id"] = token
        failed["failure"]["detail"] = token
        result = self.write_events(started, failed)
        self.report(result)
        for marker in (token.encode(), b"a" * 64, b"private_key", b"access_token", b"selector"):
            self.assertNotIn(marker, result.stdout + result.stderr)

    def test_malformed_enum_and_filename_are_not_echoed(self):
        token = "op02_synthetic_bad_token"
        self.capture = self.work / (token + ".jsonl")
        self.events[2]["failure"]["code"] = token
        self.assert_error(self.write_events(*self.events), 4, "invalid_capture")
        self.assert_error(self.invoke(self.work / token), 3, "input_io_error")
        self.assert_error(self.invoke("--" + token), 2, "usage_error (use --help)")

    def test_bad_format_and_strict_json(self):
        for overrides in ({"format_version": 2}, {"format_version": True}, {"simulated": False},
                          {"scope": "production"}, {"ready_for_control": True}):
            with self.subTest(overrides=overrides):
                self.assert_error(self.write_events(self.events[0] | overrides), 4, "unsupported_capture")
        for data in (b"", b"\xff", b"{", b'{"x":1,"x":2}', b'{"x":NaN}',
                     b"[" * 1100 + b"]" * 1100):
            with self.subTest(size=len(data)):
                self.capture.write_bytes(data)
                self.assert_error(self.invoke(self.capture), 4, "invalid_capture")

    def test_counters_view_and_event_order_are_validated(self):
        started = self.events[1]
        started["port_counts"]["rs485"] = 1
        self.assert_error(self.write_events(started), 4, "invalid_capture")
        started["port_counts"]["rs485"] = 2
        started["ports"][1]["id"] = started["ports"][0]["id"]
        self.assert_error(self.write_events(started), 4, "invalid_capture")
        self.assert_error(self.write_events(started | {"registry": None}), 4, "invalid_capture")
        self.assert_error(self.write_events(self.events[2], self.events[0]), 4, "invalid_capture")

    def test_size_and_event_limits_do_not_publish_partial_reports(self):
        line = json.dumps(self.events[0]).encode()
        self.capture.write_bytes(line + b" " * (MAX_LINE_BYTES - len(line) - 1) + b"\n")
        self.report(self.invoke(self.capture))
        self.capture.write_bytes(line + b" " * (MAX_LINE_BYTES - len(line)) + b"\n")
        self.assert_error(self.invoke(self.capture), 4, "capture_limit")
        self.assert_error(self.write_events(*self.events, self.events[2]), 4, "capture_limit")

    def test_full_port_matrix_fits_report(self):
        states = list(itertools.product((False, True), (None, *sorted(AVAILABILITY)),
                                       (None, *sorted(PORT_HEALTH))))[:64]
        ports = [dict(kind=kind, id=f"port{idx}", required=r, availability=a, health=h)
                 for kind in PORT_KINDS for idx, (r, a, h) in enumerate(states)]
        view = self.events[1] | {"ports": ports, "port_counts": dict.fromkeys(PORT_KINDS, 64)}
        result = self.write_events(*(view | {"event": name} for name in ("starting", "started", "stopped")))
        for report in self.report(result)["events"]:
            for groups in report["view"]["port_status"].values():
                self.assertEqual(len(groups), 64)

    def test_open_only_regular_files(self):
        os.mkfifo(self.capture)
        self.assert_error(self.invoke(self.capture), 3, "input_not_regular")
        self.capture.unlink()
        self.capture.symlink_to(FIXTURE)
        self.assert_error(self.invoke(self.capture), 3, "input_not_regular")
        self.assert_error(self.invoke(self.work), 3, "input_not_regular")
        self.assert_error(self.invoke("/dev/null"), 3, "input_not_regular")

    def test_output_error(self):
        with open("/dev/full", "wb") as full:
            result = subprocess.run([*COMMAND, str(FIXTURE)], stdout=full, stderr=subprocess.PIPE, timeout=5)
        self.assertEqual(result.returncode, 5)
        self.assertEqual(result.stderr, b"diagnostic_bundle: output_io_error\n")


if __name__ == "__main__":
    unittest.main()
