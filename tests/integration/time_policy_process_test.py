"""Real managed TimeOwner, filesystem provisioning, separate service credentials."""
import copy
import hashlib
import json
import os
from pathlib import Path
import select
import shutil
import signal
import subprocess
import sys
import time
import unittest

import manager_catalog_test as base
from gateway_time import managed_time_settings
from gateway_permissions import module
from gateway_catalog import CatalogClient


def policy(stable=500):
    return {"schema_version": 1, "backend": "fixture", "policy": {"stable_ms": stable}}


def catalog_version(value):
    return {"store": value["store_id"], "binding": value["binding_id"], "epoch": value["config_epoch"],
            "revision": value["revision"], "generation": value["generation_id"]}


class TimePolicyProcess(base.ManagerCatalogFixture):
    def configure(self, settings):
        subprocess.run([base.MANAGER, "time-key", self.seed], check=True, timeout=5, stdout=subprocess.DEVNULL)
        path = self.keys / "time-reader.public"; shutil.copyfile(self.seed / path.name, path)
        path.chmod(0o600); os.chown(path, 21001, 21001)
        self.target = self.root / "deployment"; self.target.mkdir(mode=0o755)
        self.policy_seed = self.root / "seed-policy.json"; self.policy_seed.write_text(json.dumps(policy())); self.policy_seed.chmod(0o644)
        self.provisioner = module(base.SOURCE / "packaging/service/sbk-edge-provision.py", "time_policy_provisioner")
        self.manifest = {"schema_version": 1, "root": str(self.target), "entries": [
            {"path": "time-store", "kind": "directory", "uid": 21001, "gid": 21001, "mode": 0o700},
            {"path": "time-seed.json", "kind": "file", "uid": 0, "gid": 0, "mode": 0o644,
             "source": str(self.policy_seed), "policy": "preserve"}]}
        self.provisioner.provision(self.manifest)
        identity = (self.target / "identity.json").read_bytes()
        self.provisioner.provision(self.manifest); self.assertEqual((self.target / "identity.json").read_bytes(), identity)
        self.time_store = self.target / "time-store"
        settings["schema_version"] = 2
        settings["time_store"] = managed_time_settings(self.time_store, self.target / "time-seed.json", json.loads(identity)["device_id"])
        settings["health_reporting"] = True
        self.original_config = copy.deepcopy(settings)
        self.latest_health = None

    def start_manager(self):
        self.manager = subprocess.Popen([base.MANAGER, "run-config", self.settings], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, bufsize=0, preexec_fn=lambda: self.credentials.enter_credentials(self.manager_id))
        self.receive("listening")

    def receive(self, expected):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            self.assertTrue(select.select([self.manager.stdout], [], [], max(0, deadline - time.monotonic()))[0], (expected, self.manager.poll()))
            line = self.manager.stdout.readline()
            self.assertTrue(line, (expected, self.manager.poll(), self.manager.stderr.read() if self.manager.poll() is not None else b""))
            value = json.loads(line)
            if value["event"] == "service_health": self.latest_health = value
            if value["event"] == expected: return value
            self.assertEqual(value["event"], "service_health", value)
        self.fail("missing event " + expected)

    def send(self, line, event="time_policy_reply"):
        self.manager.stdin.write((line + "\n").encode()); self.manager.stdin.flush()
        return self.receive(event)

    def status(self, phase=None):
        deadline = time.monotonic() + 5
        while True:
            value = self.send("time-policy-status", "time_policy_status")
            if phase is None or value["phase"] == phase: return value
            self.assertLess(time.monotonic(), deadline, value); time.sleep(0.02)

    def health(self, applied):
        deadline = time.monotonic() + 5
        while True:
            value = self.receive("service_health")
            if value["checks"].get("time_policy_applied") is applied: return value
            self.assertLess(time.monotonic(), deadline, value)

    def request_file(self, expected, candidate=None, operation=20):
        candidate_file = self.root / "candidate-policy.json"; candidate_file.write_text(json.dumps(candidate or policy(600))); candidate_file.chmod(0o644)
        path = self.root / "save-request.json"
        value = {"schema_version": 1, "policy_file": str(candidate_file), "expected": expected,
            "operation_id": f"{operation:032x}", "actor_id": f"{100:032x}", "trace_id": f"{101:032x}"}
        path.write_text(json.dumps(value)); path.chmod(0o644); return path

    def restart(self, config=None, crash=False):
        if crash:
            self.manager.kill(); self.manager.wait(timeout=3)
        self.stop_manager()
        if config is not None:
            self.settings.write_text(json.dumps(config)); self.settings.chmod(0o644)
        self.start_manager()

    def fingerprints(self):
        return {str(path.relative_to(self.time_store)): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in self.time_store.rglob("*") if path.is_file()}

    def time_catalog_client(self, keys=None):
        client = CatalogClient(base.UPDATER, self.endpoint, keys or self.vault, self.hardware,
            self.updater_id, self.credentials, require_time_policy=True)
        self.addCleanup(client.stop); client.start(); return client

    def test_actual_time_catalog_pending_reconcile_crash_reopen_and_original_source_progress(self):
        initial = self.status("ready"); client = self.time_catalog_client()
        first = client.healthy(); again = client.healthy()
        self.assertEqual(first["time_policy"]["version"], catalog_version(initial["applied"]))
        self.assertEqual(first["time_policy"]["producer"], initial["instance"])
        self.assertGreater(again["time_policy"]["sequence"], first["time_policy"]["sequence"])
        os.kill(self.manager.pid, signal.SIGSTOP)
        try: self.assertFalse(client.capture()["ready"])
        finally: os.kill(self.manager.pid, signal.SIGCONT)
        self.assertTrue(client.healthy()["ready"])
        saved = self.send("time-policy-save " + str(self.request_file(initial["persisted"])))
        self.assertEqual(saved["outcome"], "saved"); self.assertFalse(client.capture()["ready"])
        self.assertEqual(self.send("time-policy-reconcile")["status"]["phase"], "pending_restart")
        self.assertFalse(client.capture()["ready"])
        self.restart(crash=True); applied = self.status("ready"); restarted = client.healthy()
        self.assertEqual(restarted["time_policy"]["version"], catalog_version(applied["applied"]))
        self.assertEqual(applied["applied"], saved["status"]["persisted"])
        self.assertNotEqual(restarted["manager_instance"], first["manager_instance"])
        self.assertNotEqual(restarted["time_policy"]["producer"], first["time_policy"]["producer"])

    def test_required_time_catalog_denies_utc_reader_and_raw_legacy_without_partial_reply(self):
        self.status("ready"); vault = self.root / "utc-reader-vault"; vault.mkdir(mode=0o700); self.make_vault(vault, "time-reader")
        denied = self.time_catalog_client(vault).capture(); self.assertFalse(denied["ready"])
        self.assertNotIn("time_policy", denied); self.assertNotIn("owners", denied)
        client = self.time_catalog_client(); self.assertTrue(client.healthy()["ready"])
        raw = copy.deepcopy(self.original_config); raw.pop("time_store"); raw["schema_version"] = 1
        raw["time_policy"] = str(self.policy_seed); self.restart(raw)
        self.assertFalse(client.capture()["ready"])

    def test_required_time_catalog_unenrolled_managed_source_is_unavailable(self):
        self.status("ready"); config = copy.deepcopy(self.original_config)
        self.manifest["entries"].append({"path": "catalog-empty", "kind": "directory", "uid": 21001, "gid": 21001, "mode": 0o700})
        self.provisioner.provision(self.manifest)
        config["time_store"]["root"] = str(self.target / "catalog-empty"); config["time_store"].pop("bootstrap")
        self.restart(config); self.status("unavailable"); client = self.time_catalog_client()
        self.assertFalse(client.capture()["ready"]); self.assertFalse((self.target / "catalog-empty/store.json").exists())

    def test_save_pending_health_reconcile_crash_reopen_and_idempotent_receipt(self):
        first = self.status("ready"); self.assertEqual(first["persisted"], first["applied"])
        self.health(True)
        request = self.request_file(first["persisted"])
        saved = self.send("time-policy-save " + str(request))
        self.assertEqual(saved["outcome"], "saved"); self.assertTrue(saved["saved"])
        pending = saved["status"]; self.assertEqual(pending["phase"], "pending_restart")
        self.assertEqual(pending["applied"], first["applied"]); self.assertEqual(pending["active_sha256"], first["active_sha256"])
        self.assertEqual(pending["persisted"]["revision"], 2)
        health = self.health(False); self.assertEqual(health["scope"]["time_policy_revision"], 1)
        self.assertEqual(self.send("time-policy-reconcile")["status"]["phase"], "pending_restart")
        self.restart(crash=True); loaded = self.status("ready")
        self.assertEqual(loaded["applied"], pending["persisted"]); self.assertNotEqual(loaded["instance"], first["instance"])
        self.assertNotEqual(loaded["active_sha256"], first["active_sha256"])
        self.health(True); before = self.fingerprints()
        retry = self.send("time-policy-save " + str(request))
        self.assertEqual(retry["outcome"], "saved"); self.assertEqual(retry["operation_version"], loaded["applied"])
        self.assertEqual(retry["status"]["persisted"], loaded["persisted"]); self.assertEqual(self.fingerprints(), before)
        request = self.request_file(first["persisted"], policy(700), 21)
        self.assertEqual(self.send("time-policy-save " + str(request))["outcome"], "conflict")

    def test_loaded_store_survives_missing_seed_and_reprovision_does_not_reset_it(self):
        first = self.status("ready"); before = self.fingerprints()
        (self.target / "time-seed.json").unlink(); self.restart(crash=True)
        loaded = self.status("ready"); self.assertEqual(loaded["persisted"], first["persisted"])
        self.policy_seed.write_text(json.dumps(policy(1000)))
        self.provisioner.provision(self.manifest); self.assertEqual(self.fingerprints(), before)
        self.restart(); self.assertEqual(self.status("ready")["active_sha256"], first["active_sha256"])

    def test_empty_store_without_bootstrap_remains_unavailable(self):
        self.status("ready"); config = copy.deepcopy(self.original_config)
        self.manifest["entries"].append({"path": "empty-time-store", "kind": "directory", "uid": 21001, "gid": 21001, "mode": 0o700})
        self.provisioner.provision(self.manifest)
        config["time_store"]["root"] = str(self.target / "empty-time-store"); config["time_store"].pop("bootstrap")
        self.restart(config); value = self.status("unavailable")
        self.assertIsNone(value["applied"]); self.assertFalse((self.target / "empty-time-store/store.json").exists())
        self.assertIsNone(self.send("time-status", "time_status")["status"]); self.health(False)
        fifo = self.root / "bootstrap-fifo"; os.mkfifo(fifo, 0o644)
        for seed in (fifo, self.root / "too-large-seed.json"):
            if seed != fifo: seed.write_text("x" * 8193); seed.chmod(0o644)
            config["time_store"]["bootstrap"] = self.original_config["time_store"]["bootstrap"] | {"seed_file": str(seed)}
            self.restart(config); self.status("unavailable")
            self.assertFalse((self.target / "empty-time-store/store.json").exists())

    def test_wrong_identity_cannot_publish_applied_and_recovers_only_with_right_options(self):
        first = self.status("ready"); config = copy.deepcopy(self.original_config)
        config["time_store"]["store_id"] = "1" * 32; config["time_store"].pop("bootstrap")
        self.restart(config); self.assertIsNone(self.status("unavailable")["applied"])
        self.assertIsNone(self.send("time-status", "time_status")["status"]); self.health(False)
        self.restart(self.original_config); self.assertEqual(self.status("ready")["persisted"], first["persisted"])

    def test_invalid_run_config_rejects_before_listening_and_preserves_store(self):
        self.status("ready"); before = self.fingerprints(); self.stop_manager()
        candidates = []
        for mutate in (lambda c: c.update(time_policy=str(self.policy_seed)),
                       lambda c: c.update(schema_version=1),
                       lambda c: c.pop("time_store"),
                       lambda c: c["time_store"].update(root=c["store"]),
                       lambda c: c["time_store"].update(root=c["polling_store"] + "/nested"),
                       lambda c: c["time_store"].update(store_id="0" * 32),
                       lambda c: c["time_store"].update(schema_version=2),
                       lambda c: c["time_store"].update(unknown=True)):
            value = copy.deepcopy(self.original_config); mutate(value); candidates.append(json.dumps(value))
        original = json.dumps(self.original_config)
        candidates.append(original[:-1] + ',"time_store":' + json.dumps(self.original_config["time_store"]) + '}')
        candidates.append(original.replace('"root":', '"root":"/unused","\\u0072oot":', 1))
        candidates += [" " * (16 * 1024 + 1), original + '\0']
        for text in candidates:
            with self.subTest(text=text[:40]):
                path = self.root / "invalid.json"; path.write_text(text); path.chmod(0o644)
                child = subprocess.run([base.MANAGER, "run-config", path], input=b"quit\n", capture_output=True, timeout=5,
                    preexec_fn=lambda: self.credentials.enter_credentials(self.manager_id))
                self.assertEqual(child.returncode, 3, child.stderr)
                lines = [json.loads(line) for line in child.stdout.splitlines()]
                self.assertEqual([item["event"] for item in lines], ["lab_failure"]); self.assertEqual(self.fingerprints(), before)

    def test_save_source_is_immutable_and_invalid_files_do_not_block_or_stop_manager(self):
        first = self.status("ready"); before = self.fingerprints()
        for key, value in (("backend", "linux"), ("chronyc", "/other/chronyc"), ("monitor_port", 123), ("fixture_utc_ms", 1788393600001)):
            request = self.request_file(first["persisted"], policy() | {key: value})
            self.assertEqual(self.send("time-policy-save " + str(request))["outcome"], "unsupported")
        request = self.request_file(first["persisted"])
        value = json.loads(request.read_text()); fifo = self.root / "input-fifo"; os.mkfifo(fifo, 0o644)
        for candidate in (str(fifo), str(self.root / "missing")):
            self.assertEqual(self.send("time-policy-save " + candidate)["outcome"], "invalid")
        value["policy_file"] = str(fifo); request.write_text(json.dumps(value))
        self.assertEqual(self.send("time-policy-save " + str(request))["outcome"], "invalid")
        request = self.request_file(first["persisted"]); Path(json.loads(request.read_text())["policy_file"]).write_text("x" * 8193)
        self.assertEqual(self.send("time-policy-save " + str(request))["outcome"], "invalid")
        request = self.request_file(first["persisted"])
        original = request.read_text()
        for invalid in (" " * 4097, original[:-1] + ',"operation_id":"' + "2" * 32 + '"}',
                        original.replace('"revision": 1', '"revision": -1'),
                        original[:-1] + ',"credential":"must-not-echo"}'):
            request.write_text(invalid)
            rejected = self.send("time-policy-save " + str(request))
            self.assertEqual(rejected["outcome"], "invalid"); self.assertNotIn("must-not-echo", json.dumps(rejected))
        self.assertEqual(self.status("ready")["persisted"], first["persisted"]); self.assertEqual(self.fingerprints(), before)

    def test_batched_commands_are_drained_and_partial_line_does_not_block_sigterm(self):
        first = self.status("ready")
        self.manager.stdin.write(b"time-policy-status\ntime-policy-status\ntime-policy-status\n")
        for _ in range(3): self.assertEqual(self.receive("time_policy_status")["persisted"], first["persisted"])
        self.manager.stdin.write(b"time-policy-status"); self.manager.stdin.close()
        self.assertEqual(self.receive("time_policy_status")["persisted"], first["persisted"]); self.health(True)
        self.restart(); self.status("ready")
        self.manager.stdin.write(b"time-policy-"); self.manager.send_signal(signal.SIGTERM)
        self.assertEqual(self.manager.wait(timeout=3), 0)

    def test_oversized_command_is_bounded_and_rejected(self):
        self.status("ready"); self.manager.stdin.write(b"x" * 8193)
        self.assertEqual(self.manager.wait(timeout=3), 3)
        self.assertEqual(self.receive("lab_failure")["reason"], "manager_lab_command")

    def test_other_service_uids_cannot_read_or_mutate_time_store(self):
        self.status("ready"); info = self.time_store.stat()
        self.assertEqual(info.st_uid, 21001); self.assertEqual(info.st_mode & 0o777, 0o700)
        for identity in (self.updater_id, {"uid": 21003, "gid": 21003, "groups": [21001]}):
            for path, flags in ((self.time_store / "store.json", os.O_RDONLY),
                                (self.time_store / "unauthorized.tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL)):
                code = 'import os,sys\ntry:\n os.open(sys.argv[1],int(sys.argv[2]))\nexcept PermissionError: sys.exit(0)\nsys.exit(1)'
                child = subprocess.run([sys.executable, "-B", "-c", code, str(path), str(flags)], timeout=3, capture_output=True,
                    preexec_fn=lambda: self.credentials.enter_credentials(identity))
                self.assertEqual(child.returncode, 0, path.name)
        status = Path(f"/proc/{self.manager.pid}/status").read_text()
        self.assertIn("Uid:\t21001\t21001\t21001\t21001", status)
        self.assertIn("CapEff:\t0000000000000000", status); self.assertIn("NoNewPrivs:\t1", status)


if __name__ == "__main__":
    if os.geteuid() != 0: sys.exit(77)
    base.MANAGER, base.UPDATER = map(Path, sys.argv[1:3]); sys.argv = [sys.argv[0], *sys.argv[3:]]
    unittest.main()
