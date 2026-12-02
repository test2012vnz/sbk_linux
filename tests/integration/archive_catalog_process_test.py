"""Real Connector worker -> Manager -> updater, with three private service UIDs."""
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import time
import unittest

import manager_catalog_test as base
from gateway_catalog import CatalogClient, persistent_owners
from runtime_polling_test import command, event


class ArchiveCatalogProcess(base.ManagerCatalogFixture):
    def configure(self, settings):
        self.connector_id = {"uid": 21003, "gid": 21003, "groups": [21001]}
        for action in ("time-key", "archive-key"):
            subprocess.run([base.MANAGER, action, self.seed], check=True, timeout=5, stdout=subprocess.DEVNULL)
        for name in ("time-reader.public", "connector-catalog.public"):
            shutil.copyfile(self.seed / name, self.keys / name)
            (self.keys / name).chmod(0o600); os.chown(self.keys / name, 21001, 21001)
        self.connector_vault = self.root / "connector-keys"; self.connector_vault.mkdir(mode=0o700)
        os.chown(self.connector_vault, 21003, 21003)
        self.copy_connector_key("connector-catalog")
        policy = self.root / "time.json"
        policy.write_text(json.dumps({"schema_version": 1, "backend": "fixture", "fixture_utc_ms": 1788393600000,
            "policy": {"source_max_age_ms": 1000, "holdover_ms": 2000, "stable_ms": 500, "trust_rtc": True, "rtc_boot_valid_ms": 2000}}))
        policy.chmod(0o644); settings["time_policy"] = str(policy)
        self.data = self.root / "connector-data"; self.data.mkdir(mode=0o700); os.chown(self.data, 21003, 21003)
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0)); port = probe.getsockname()[1]
        self.connector_settings = self.root / "connector.json"
        self.connector_config = {"schema_version": 1, "iec104": {
            "address": "127.0.0.1", "lan_interface": "lo", "port": port, "common_address": 4660,
            "profile": "evn.2026-v1", "utc_offset_minutes": 420, "period_ms": 100, "max_clients": 1,
            "archive": {"path": str(self.data / "archive.db"), "identity": [1] + [0] * 15,
                "replay_address": "127.0.0.1", "max_records": 16, "max_db_pages": 64, "retention_ms": 864000000}},
            "time_ipc": {"endpoint_directory": str(self.endpoint), "secret_key_file": str(self.connector_vault / "catalog.secret"),
                "public_key_file": str(self.connector_vault / "catalog.public"), "server_key_file": str(self.connector_vault / "server.public")},
            "archive_catalog": {"hardware": str(self.hardware)}}
        self.write_connector_settings()
        settings["archive_catalog"] = {"connector_config": str(self.connector_settings)}
        self.connector = None; self.addCleanup(self.stop_connector)

    def copy_connector_key(self, principal):
        for original, final in ((principal + ".secret", "catalog.secret"), (principal + ".public", "catalog.public"), ("server.public", "server.public")):
            path = self.connector_vault / final; shutil.copyfile(self.seed / original, path)
            path.chmod(0o600); os.chown(path, 21003, 21003)

    def write_connector_settings(self):
        self.connector_settings.write_text(json.dumps(self.connector_config)); self.connector_settings.chmod(0o644)

    def start_connector(self):
        self.connector = subprocess.Popen([CONNECTOR, self.connector_settings, "--fixture-stdin"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
            preexec_fn=lambda: self.credentials.enter_credentials(self.connector_id))
        self.assertEqual(event(self.connector, "connector_ready")["archive_faults"], 0)

    def stop_connector(self):
        if self.connector is not None:
            if self.connector.poll() is None:
                self.connector.send_signal(signal.SIGCONT); self.connector.send_signal(signal.SIGTERM)
                try: self.connector.wait(timeout=5)
                except subprocess.TimeoutExpired: self.connector.kill(); self.connector.wait(timeout=3)
            for stream in (self.connector.stdin, self.connector.stdout, self.connector.stderr): stream.close()
            self.connector = None

    def client(self):
        client = CatalogClient(base.UPDATER, self.endpoint, self.vault, self.hardware,
            self.updater_id, self.credentials, require_archive=True)
        self.addCleanup(client.stop); client.start(); return client

    def test_stall_expiry_recovery_restarts_and_branch_persistence(self):
        client = self.client(); self.assertFalse(client.capture()["ready"])
        self.start_connector(); first = client.healthy(); original = first["archive"]
        self.assertEqual(original["station_identity"], "01" + "00" * 15)
        self.assertEqual(original["common_address"], 4660)
        previous = original
        # Poll across many publication cycles, retaining exact source windows.
        for _ in range(12):
            time.sleep(0.05); current = client.healthy()["archive"]
            if current["sequence"] == previous["sequence"]: self.assertEqual(current, previous)
            else: self.assertGreater(current["sequence"], previous["sequence"])
            previous = current
        os.kill(self.connector.pid, signal.SIGSTOP)
        try:
            time.sleep(0.65)
            expired = client.capture(); self.assertFalse(expired["ready"]); self.assertNotIn("archive", expired)
        finally: os.kill(self.connector.pid, signal.SIGCONT)
        recovered = client.healthy(); self.assertGreater(recovered["archive"]["sequence"], previous["sequence"])
        self.assertEqual(recovered["archive"]["branch"], original["branch"])
        self.connector.kill(); self.connector.wait(timeout=3); self.stop_connector()
        time.sleep(0.65); self.assertFalse(client.capture()["ready"])
        self.start_connector(); restarted = client.healthy()
        self.assertEqual(restarted["archive"]["branch"], original["branch"])
        self.assertNotEqual(restarted["archive"]["producer"], original["producer"])
        self.manager.kill(); self.manager.wait(timeout=3); self.stop_manager()
        self.assertFalse(client.capture()["ready"])
        self.start_manager(); again = client.healthy()
        self.assertNotEqual(again["manager_instance"], restarted["manager_instance"])
        self.assertEqual(persistent_owners(again), persistent_owners(restarted))
        self.assertEqual(again["archive"]["branch"], original["branch"])
        self.assertEqual(again["archive"]["producer"], restarted["archive"]["producer"])
        self.assertGreater(again["archive"]["sequence"], restarted["archive"]["sequence"])
        code = 'import os,sys\ntry:\n fd=os.open(sys.argv[1],os.O_RDONLY); os.close(fd)\nexcept PermissionError: sys.exit(0)\nsys.exit(1)'
        for identity, path in ((self.updater_id, self.connector_vault / "catalog.secret"),
                               (self.manager_id, self.data / "archive.db"),
                               (self.connector_id, self.keys / "server.secret")):
            probe = subprocess.run([sys.executable, "-B", "-c", code, str(path)], timeout=3, capture_output=True,
                preexec_fn=lambda: self.credentials.enter_credentials(identity))
            self.assertEqual(probe.returncode, 0, path.name)

    def test_time_only_principal_cannot_publish_archive(self):
        self.copy_connector_key("time-reader"); self.start_connector(); client = self.client()
        deadline = time.monotonic() + 4
        while True:
            status = command(self.connector, '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
            if status["catalog"]["failures"]: break
            self.assertLess(time.monotonic(), deadline, status); time.sleep(0.05)
        self.assertEqual(status["catalog"]["published_sequence"], 0)
        self.assertFalse(client.capture()["ready"])
        self.stop_connector(); self.copy_connector_key("connector-catalog"); self.start_connector()
        self.assertTrue(client.healthy()["ready"])

    def test_relative_or_nul_hardware_path_rejected_before_database_open(self):
        for hardware in ("relative.json", str(self.hardware) + "\0ignored"):
            self.connector_config["archive_catalog"]["hardware"] = hardware; self.write_connector_settings()
            child = subprocess.run([CONNECTOR, self.connector_settings, "--fixture-stdin"], input=b"quit\n", timeout=5,
                capture_output=True, preexec_fn=lambda: self.credentials.enter_credentials(self.connector_id))
            self.assertEqual(child.returncode, 1); self.assertFalse((self.data / "archive.db").exists())

    def test_duplicate_time_policy_rejected_before_manager_listens(self):
        self.stop_manager()
        path = self.root / "time.json"; original = path.read_text()
        for old, replacement in (( '"backend": "fixture"', '"backend":"linux","backend":"fixture"'),
                                  ('"trust_rtc": true', '"trust_rtc":false,"trust_rtc":true')):
            self.assertEqual(original.count(old), 1)
            path.write_text(original.replace(old, replacement, 1))
            child = subprocess.run([base.MANAGER, "run-config", self.settings], input=b"quit\n", timeout=5, capture_output=True,
                preexec_fn=lambda: self.credentials.enter_credentials(self.manager_id))
            self.assertEqual(child.returncode, 3)
            events = [json.loads(line) for line in child.stdout.splitlines()]
            self.assertEqual(events, [{"event": "lab_failure", "reason": "time_policy_invalid"}])


if __name__ == "__main__":
    if os.geteuid() != 0: sys.exit(77)
    base.MANAGER, base.UPDATER, CONNECTOR = map(Path, sys.argv[1:4]); sys.argv = [sys.argv[0], *sys.argv[4:]]
    unittest.main()
