"""Actual Manager/updater processes with private keys and separate numeric UIDs."""
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

from gateway_catalog import CatalogClient, persistent_owners
from gateway_permissions import module
from runtime_polling_test import event, command

MANAGER = UPDATER = None
SOURCE = Path(__file__).resolve().parents[2]


class ManagerCatalogFixture(unittest.TestCase):
    def setUp(self):
        if os.geteuid() != 0:
            self.skipTest("isolated Linux root required for numeric service UIDs")
        temporary = tempfile.TemporaryDirectory(prefix="sbk-manager-catalog-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name); self.root.chmod(0o755)
        self.credentials = module(SOURCE / "packaging/service/sbk-edge-supervisor.py", "catalog_credentials")
        self.manager_id = {"uid": 21001, "gid": 21001, "groups": []}
        self.updater_id = {"uid": 21005, "gid": 21005, "groups": [21001]}
        self.endpoint, self.keys, self.vault, self.seed = (self.root / name for name in ("rpc", "manager-keys", "catalog-keys", "seed"))
        for path in (self.endpoint, self.keys, self.vault, self.seed): path.mkdir(mode=0o700)
        for action in ("keys", "runtime-key", "catalog-key"):
            subprocess.run([MANAGER, action, self.seed], check=True, timeout=5, stdout=subprocess.DEVNULL)
        for name in ("server.secret", "server.public", "observer.public", "network.public", "runtime.public", "catalog.public"):
            shutil.copyfile(self.seed / name, self.keys / name); (self.keys / name).chmod(0o600); os.chown(self.keys / name, 21001, 21001)
        self.make_vault(self.vault)
        for path in (self.endpoint, self.keys): os.chown(path, 21001, 21001)
        self.endpoint.chmod(0o750)
        fixtures = self.root / "fixtures"; fixtures.mkdir(mode=0o755)
        self.hardware = fixtures / "lab-2eth.hardware.json"
        shutil.copyfile(SOURCE / "configs/lab/lab-2rs485-2eth.hardware.json", self.hardware)
        shutil.copyfile(SOURCE / "tests/fixtures/config/site/site.json", fixtures / "site.json")
        ports = json.loads(self.hardware.read_text())["ethernet_ports"]
        network = {"schema_version": 1, "ethernet": [
            {"port_id": ports[0]["id"], "role": "wan", "ipv4": {"mode": "dhcp"}},
            {"port_id": ports[1]["id"], "role": "lan", "ipv4": {"mode": "static", "address": "198.51.100.2", "prefix_length": 24}}]}
        (fixtures / "network-2eth.json").write_text(json.dumps(network))
        catalog, factory = self.root / "profiles.json", self.root / "factory.json"
        catalog.write_text(json.dumps({"schema_version": 1, "profiles": [{"id": "schneider.pm5300", "revision": 1,
            "path": str(SOURCE / "configs/device-profiles/schneider-pm5300-v1.json")}]}))
        self.logical = {"schema_version": 1, "poll_interval_ms": 200, "max_age_ms": 1000, "max_skew_ms": 500, "tcp_endpoints": [],
            "devices": [{"id": 101, "role": "pcc", "profile": {"id": "schneider.pm5300", "revision": 1}, "transport": "rtu",
                "endpoint": "rs485_1", "unit": 1, "power_point": "ac.active_power.total", "inverted": False}]}
        factory.write_text(json.dumps(self.logical))
        for path in (*fixtures.glob("*.json"), catalog, factory): path.chmod(0o644)
        self.stores = [self.root / name for name in ("site-store", "polling-store")]
        for path in self.stores: path.mkdir(mode=0o700); os.chown(path, 21001, 21001)
        settings = {"schema_version": 1, "endpoint": str(self.endpoint), "keys": str(self.keys), "store": str(self.stores[0]),
            "network": str(fixtures / "network-2eth.json"), "fixtures": str(fixtures), "polling_store": str(self.stores[1]),
            "catalog": str(catalog), "polling_factory": str(factory), "catalog_ipc": True}
        self.configure(settings)
        self.settings = self.root / "manager.json"; self.settings.write_text(json.dumps(settings)); self.settings.chmod(0o644)
        self.manager = None; self.addCleanup(self.stop_manager)
        self.start_manager()

    def configure(self, settings):
        pass

    def make_vault(self, path, principal="catalog"):
        for original, final in ((principal + ".secret", "catalog.secret"), (principal + ".public", "catalog.public"), ("server.public", "server.public")):
            shutil.copyfile(self.seed / original, path / final); (path / final).chmod(0o600); os.chown(path / final, 21005, 21005)
        os.chown(path, 21005, 21005)

    def start_manager(self):
        self.manager = subprocess.Popen([MANAGER, "run-config", self.settings], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
            preexec_fn=lambda: self.credentials.enter_credentials(self.manager_id))
        event(self.manager, "listening")

    def stop_manager(self):
        if self.manager is not None:
            if self.manager.poll() is None:
                self.manager.send_signal(signal.SIGCONT); self.manager.send_signal(signal.SIGTERM)
                try: self.manager.wait(timeout=5)
                except subprocess.TimeoutExpired: self.manager.kill(); self.manager.wait(timeout=3)
            for stream in (self.manager.stdin, self.manager.stdout, self.manager.stderr): stream.close()
            self.manager = None

    def client(self, vault=None):
        result = CatalogClient(UPDATER, self.endpoint, vault or self.vault, self.hardware, self.updater_id, self.credentials)
        self.addCleanup(result.stop); result.start(); return result

class ManagerCatalogProcess(ManagerCatalogFixture):
    def test_progress_stall_config_save_crash_restart_and_private_ownership(self):
        client = self.client(); first = client.healthy(); second = client.healthy()
        self.assertEqual(persistent_owners(first), persistent_owners(second))
        for a, b in zip(first["owners"], second["owners"]): self.assertGreater(b["sequence"], a["sequence"])
        os.kill(self.manager.pid, signal.SIGSTOP)
        try: self.assertFalse(client.capture()["ready"])
        finally: os.kill(self.manager.pid, signal.SIGCONT)
        recovered = client.healthy(); self.assertEqual(persistent_owners(first), persistent_owners(recovered))
        self.assertTrue(command(self.manager, "save catalog-site-change", "save")["saved"])
        candidate = self.root / "candidate.json"; candidate.write_text(json.dumps(self.logical | {"poll_interval_ms": 250})); candidate.chmod(0o644)
        saved = command(self.manager, "save-polling " + json.dumps({"path": str(candidate), "expected_revision": 1}), "polling_saved")
        self.assertTrue(saved["saved"])
        changed = client.healthy()
        for old, new in zip(first["owners"], changed["owners"]):
            self.assertEqual(new["version"]["revision"], old["version"]["revision"] + 1)
            self.assertNotEqual(new["content_sha256"], old["content_sha256"])
        self.manager.kill(); self.manager.wait(timeout=3); self.stop_manager()
        self.assertFalse(client.capture()["ready"])
        self.start_manager(); restarted = client.healthy()
        self.assertNotEqual(changed["manager_instance"], restarted["manager_instance"])
        self.assertEqual(changed["host_boot"], restarted["host_boot"])
        self.assertEqual(persistent_owners(changed), persistent_owners(restarted))
        for old, new in zip(changed["owners"], restarted["owners"]): self.assertNotEqual(new["producer"], old["producer"])
        checks = [(self.updater_id, self.keys / "server.secret", os.O_RDONLY), (self.manager_id, self.vault / "catalog.secret", os.O_RDONLY),
            (self.updater_id, self.stores[1] / "unauthorized.tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL)]
        code = 'import os,sys\ntry:\n os.open(sys.argv[1],int(sys.argv[2]))\nexcept PermissionError: sys.exit(0)\nsys.exit(1)'
        for identity, path, flags in checks:
            child = subprocess.run([sys.executable, "-B", "-c", code, str(path), str(flags)], preexec_fn=lambda: self.credentials.enter_credentials(identity), timeout=3, capture_output=True)
            self.assertEqual(child.returncode, 0, path.name)

    def test_authenticated_observer_does_not_gain_catalog_role(self):
        other = self.root / "observer-vault"; other.mkdir(mode=0o700); self.make_vault(other, "observer")
        forbidden = self.client(other).capture(); self.assertFalse(forbidden["ready"]); self.assertNotIn("owners", forbidden)
        positive = self.client().healthy(); self.assertTrue(all(item["sequence"] == 1 for item in positive["owners"]))

    def test_cli_rejects_oversized_commands_and_non_pipe_input(self):
        client = self.client(); client.child.stdin.write(b"x" * 33 + b"\n"); client.child.stdin.flush()
        self.assertEqual(client.child.wait(timeout=3), 2)
        child = subprocess.run([UPDATER, "--development-catalog", self.endpoint, self.vault, self.hardware], stdin=subprocess.DEVNULL, capture_output=True, timeout=3)
        self.assertEqual(child.returncode, 2); self.assertEqual(child.stdout, b"")

    def test_signal_during_batched_requests_stops_without_drain_or_force_kill(self):
        client = self.client(); os.kill(self.manager.pid, signal.SIGSTOP)
        try:
            client.child.stdin.write(b"capture\n" * 16); client.child.stdin.flush()
            time.sleep(0.1); client.child.send_signal(signal.SIGTERM)
            self.assertEqual(client.child.wait(timeout=2), 0)
        finally:
            os.kill(self.manager.pid, signal.SIGCONT)


if __name__ == "__main__":
    if os.geteuid() != 0: sys.exit(77)
    MANAGER, UPDATER = map(Path, sys.argv[1:3])
    sys.argv = sys.argv[:1]
    unittest.main()
