"""Native IPC model using Test ConfigOwner and separate observer/network processes."""
from contextlib import ExitStack
import json
import os
import pathlib
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import unittest

from gateway_permissions import module

LAB = pathlib.Path(sys.argv.pop(1)).resolve()
NET_AGENT = os.environ.get("SBK_TEST_NET_AGENT")


class ManagerConfigProcess(unittest.TestCase):
    def line(self, child, event, timeout=10):
        self.assertTrue(select.select([child.stdout], [], [], timeout)[0], event)
        line = child.stdout.readline()
        self.assertTrue(line, (event, child.poll()))
        value = json.loads(line)
        self.assertEqual(value["event"], event, value)
        return value

    def start(self, *args):
        child = subprocess.Popen([str(LAB), *map(str, args)], stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(self.cleanup_child, child)
        return child

    @staticmethod
    def cleanup_child(child):
        if child.poll() is None:
            child.kill()
        child.communicate(timeout=3)

    @staticmethod
    def send(child, command):
        child.stdin.write(command + "\n")
        child.stdin.flush()

    @unittest.skipUnless(os.geteuid() == 0 and NET_AGENT, "requires installed production agent and isolated root")
    def test_production_agent_authenticates_config_owner_and_loses_readiness_after_exit(self):
        with tempfile.TemporaryDirectory(prefix="sbk-net-probe-") as folder, ExitStack() as cleanup:
            base = pathlib.Path(folder)
            base.chmod(0o755)
            endpoint, keys, store, vault = (base / name for name in ("i", "k", "c", "v"))
            owner = {"user": 23103, "group": 23103, "extra_groups": []}
            agent = {"user": 23104, "group": 23104, "extra_groups": [23103]}
            for path, identity, mode in ((endpoint, owner, 0o750), (keys, owner, 0o700),
                                         (store, owner, 0o700), (vault, agent, 0o700)):
                path.mkdir(mode=mode)
                os.chown(path, identity["user"], identity["group"])
                path.chmod(mode)
            subprocess.run([str(LAB), "keys", str(keys)], check=True, timeout=4, **owner)
            for name in ("network.secret", "network.public", "server.public"):
                target = vault / name
                shutil.copyfile(keys / name, target)
                os.chown(target, agent["user"], agent["group"])
                target.chmod(0o600)
            settings = base / "net-agent.json"
            settings.write_text(json.dumps({"ipc": {"endpoint_directory": str(endpoint),
                "secret_key_file": str(vault / "network.secret"), "public_key_file": str(vault / "network.public"),
                "server_key_file": str(vault / "server.public")}}))
            os.chown(settings, 0, agent["group"])
            settings.chmod(0o640)

            command = [NET_AGENT, "--config", settings]
            test_guard = os.environ.get("SBK_TEST_NET_AGENT_GUARD") == "1"
            launch = agent
            if test_guard:
                source = pathlib.Path(__file__).resolve().parents[2]
                supervisor = module(source / "packaging/service/sbk-edge-supervisor.py", "probe_supervisor")
                here = os.stat("/proc/self/ns/net")
                scope = {"device": here.st_dev, "inode": here.st_ino}
                # Refuse any host or populated network namespace before the test creates its link.
                supervisor.production_guard_namespace(scope)
                links = json.loads(subprocess.check_output(["ip", "-j", "link", "show"], timeout=3))
                self.assertEqual([link["ifname"] for link in links], ["lo"])
                lab = "labeth1"
                address = "192.168.10.1/24"
                subprocess.run(["ip", "link", "add", lab, "type", "veth", "peer", "name", "sbk-test-peer"], check=True, timeout=3)
                cleanup.callback(subprocess.run, ["ip", "link", "del", "dev", lab], check=True, timeout=3)
                subprocess.run(["ip", "link", "set", "dev", lab, "up"], check=True, timeout=3)
                subprocess.run(["ip", "addr", "add", address, "dev", lab], check=True, timeout=3)
                protected = cleanup.enter_context(tempfile.TemporaryDirectory(prefix="sbk-net-guard-", dir="/run"))
                hardware = pathlib.Path(protected) / "hardware.json"
                shutil.copyfile(source / "tests/fixtures/config/site/lab-2eth.hardware.json", hardware)
                hardware.chmod(0o600)
                supervisor.install_production_boot_guard(scope)
                descriptor = cleanup.enter_context(supervisor.production_guard_handoff(scope, str(hardware)))
                command += ["--wan-guard-fd", str(descriptor)]
                identity = {"uid": agent["user"], "gid": agent["group"], "groups": agent["extra_groups"], "capabilities": ["net_admin"]}
                launch = {"preexec_fn": lambda: supervisor.enter_credentials(identity, drop_bounding=True), "pass_fds": (descriptor,)}

            reader = subprocess.Popen(command, stdin=subprocess.DEVNULL,
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **launch)
            try:
                def probe(available, *, lan_matches=True):
                    expected = {"event": "production_net_agent_status", "config_owner_available": available, "dataplane_ready": False}
                    if test_guard:
                        expected.update(guard_owned=True, ipv4_readback={"revision": 1 if available else None,
                            "lan_verified": available and lan_matches, "static_wan_verified": False})
                    self.assertEqual(self.line(reader, "production_net_agent_status"), expected)

                probe(False)
                manager = subprocess.Popen([LAB, "serve", endpoint, keys, store], stdin=subprocess.PIPE,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **owner)
                try:
                    self.line(manager, "listening")
                    probe(True)
                    if test_guard:
                        subprocess.run(["ip", "addr", "del", address, "dev", lab], check=True, timeout=3)
                        probe(True, lan_matches=False)
                        print("production net-agent verified LAN IPv4, fenced drift and left DHCP unverified under the closed guard")
                    self.send(manager, "quit")
                    self.assertEqual(manager.wait(timeout=4), 0)
                    probe(False)
                finally:
                    self.cleanup_child(manager)
            finally:
                reader.terminate()
                reader.communicate(timeout=4)
            self.assertEqual(reader.returncode, 0)

    def test_wan_journal_startup_preserves_residue_when_any_version_has_a_wrong_binding(self):
        with tempfile.TemporaryDirectory(prefix="sbk-wan-binding-") as folder:
            base = pathlib.Path(folder)
            endpoint, keys, store, journal = (base / name for name in ("i", "k", "s", "j"))
            for path in (endpoint, keys, store, journal):
                path.mkdir(mode=0o700)
            for action in ("keys", "network-reader-key", "wan-writer-key"):
                subprocess.run([LAB, action, keys], check=True, capture_output=True, timeout=4)

            fixtures = pathlib.Path(__file__).resolve().parents[1] / "fixtures/config/site"
            command = [LAB, "serve-wan-v2", endpoint, keys, store, keys / "network-web.public",
                       keys / "wan-web.public", journal, fixtures / "network-vp02-recovery.json", fixtures]

            def start():
                return subprocess.run(command, input="", capture_output=True, text=True, timeout=8)

            initial = start()
            self.assertEqual(initial.returncode, 0, initial)
            [manifest_path] = store.glob("generations/*/manifest.json")
            manifest = json.loads(manifest_path.read_bytes())
            current = [manifest["store_id"], "local", manifest["config_epoch"],
                       int(manifest["revision"]), manifest["generation_id"]]
            record = {"key": "01" * 16, "account": "admin", "request": {}, "state": 7}  # rolled_back
            residue = journal / "wan-operations.next"
            residue.touch(mode=0o600)
            residue.write_bytes(b"interrupted write")
            committed = journal / "wan-operations.json"
            committed.touch(mode=0o600)
            for invalid in ("expected", "candidate", "restored", None):
                with self.subTest(invalid=invalid):
                    versions = dict.fromkeys(("expected", "candidate", "restored"), current)
                    if invalid:
                        versions[invalid] = [current[0], "other", *current[2:]]
                    envelope = {"schema_version": 2, "profile": manifest["hardware_profile_digest"],
                                "records": [record | versions]}
                    saved = json.dumps(envelope).encode()
                    committed.write_bytes(saved)
                    result = start()
                    self.assertEqual(committed.read_bytes(), saved)
                    if invalid:
                        self.assertEqual(result.returncode, 3, result)
                        self.assertEqual(json.loads(result.stdout.splitlines()[-1])["reason"], "wan_journal_binding")
                        self.assertEqual(residue.read_bytes(), b"interrupted write")
                    else:
                        self.assertEqual(result.returncode, 0, result)
                        self.assertFalse(residue.exists())

    def test_explicit_native_branch_mode_refuses_missing_proofs_before_opening_service_paths(self):
        with tempfile.TemporaryDirectory(prefix="sbk-cow-") as folder:
            base = pathlib.Path(folder)
            config = base / "manager.json"
            service = base / "service"
            store = base / "store"
            config.write_text(json.dumps({
                "schema_version": 1, "endpoint": str(service), "store": str(store),
                "config_branches": {
                    "uid": 21006, "gid": 21006, "install_context_root": str(base / "context"),
                    "selection_root": str(base / "selection"), "registry_root": str(base / "registry"),
                    "branches_root": str(base / "branches"), "legacy_branch_id": "a" * 32,
                    "installed_trust": str(base / "missing-trust.json"),
                    "boot_policy": {
                        "mtd_name": "boot-env", "mtd_bytes": 65536, "erase_bytes": 4096,
                        "environment_bytes": 4096, "maximum_attempts": 3, "environment_offset": 0,
                        "slots": [{"id": "slot-a", "bootname": "A", "serial": "root-a"},
                                  {"id": "slot-b", "bootname": "B", "serial": "root-b"}],
                    },
                },
            }), encoding="utf-8")
            config.chmod(0o600)

            def rejected(mode, reason, descriptors=()):
                call = subprocess.run([str(LAB), mode, str(config)], capture_output=True, text=True, timeout=4,
                                      pass_fds=descriptors)
                self.assertEqual(call.returncode, 3, call)
                self.assertEqual(json.loads(call.stdout), {"event": "lab_failure", "reason": reason})
                self.assertFalse(service.exists())
                self.assertFalse(store.exists())

            rejected("run-config", "manager_branch_mode_required")
            if os.getuid() == 0 and os.geteuid() == 0:
                rejected("run-config-cow", "manager_branch_installed_trust")
                config.chmod(0o666)
                rejected("run-config-cow", "manager_branch_startup_input")
                config.chmod(0o600)
                fixture = pathlib.Path(__file__).resolve().parents[1] / "fixtures/storage/config-branch-plan-v1.json"
                plan_file = base / "plan.json"
                plan_file.write_bytes(fixture.read_bytes())
                plan_file.chmod(0o600)
                plan = json.loads(plan_file.read_bytes())
                active = plan["source"]["expected"]
                active["revision"] = int(active["revision"])
                settings = json.loads(config.read_bytes())
                root, manager_fd = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
                with root, manager_fd:
                    settings["root_writer"] = {
                        "descriptor": manager_fd.fileno(), "root_pid": os.getpid(), "peer_key": str(base / "root.public"),
                        "actor_id": "b" * 32, "plan_path": str(plan_file), "operation": "hold_source",
                        "operation_id": plan["operation_id"], "trace_id": "e" * 32,
                        "registry_id": "c" * 32, "reset_epoch": "d" * 32,
                        "reset_generation": 1, "registry_revision": 1, "active_branch_id": plan["source"]["branch_id"],
                        "active_version": active,
                    }
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    rejected("run-config-cow", "manager_branch_writer_descriptor", (manager_fd.fileno(),))
                    for side in (root, manager_fd):
                        side.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
                    rejected("run-config-cow", "manager_branch_installed_trust", (manager_fd.fileno(),))
                    self.assertFalse(select.select([root], [], [], 0)[0])
                    settings["root_activation"] = {
                        key: settings["root_writer"][key] for key in ("descriptor", "root_pid", "peer_key", "actor_id", "plan_path")
                    }
                    settings["root_activation"]["prepared_peer_key"] = str(base / "prepared.public")
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    rejected("run-config-cow", "manager_branch_root_mode_conflict", (manager_fd.fileno(),))
                    del settings["root_writer"]
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    rejected("run-config-cow", "manager_branch_installed_trust", (manager_fd.fileno(),))
                    self.assertFalse(select.select([root], [], [], 0)[0])
                    settings["root_activation"]["prepared_peer_key"] = settings["root_activation"]["peer_key"]
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    rejected("run-config-cow", "manager_branch_activation_distinct_peers", (manager_fd.fileno(),))
                    settings["root_install"] = {key: settings["root_activation"][key] for key in
                                                ("peer_key", "prepared_peer_key", "actor_id", "plan_path")}
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    rejected("run-config-cow", "manager_branch_root_mode_conflict")
                    del settings["root_activation"]
                    settings["root_install"]["prepared_peer_key"] = str(base / "prepared.public")
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    rejected("run-config-cow", "manager_branch_installed_trust")
            else:
                rejected("run-config-cow", "manager_branch_root_required")

    def test_separate_processes_delivery_receipts_permissions_and_liveness(self):
        with tempfile.TemporaryDirectory(prefix="sbk-mc-") as folder:
            base = pathlib.Path(folder)
            endpoint, keys, root = (base / name for name in ("i", "k", "c"))
            for path in (endpoint, keys, root):
                os.mkdir(path, 0o700)
            subprocess.run([str(LAB), "keys", str(keys)], check=True, timeout=4)
            manager = self.start("serve", endpoint, keys, root)
            self.line(manager, "listening")
            observer = self.start("observe", endpoint, keys)
            self.assertEqual(self.line(observer, "site")["revision"], 1)
            denied = self.start("denied", endpoint, keys)
            self.line(denied, "forbidden")
            self.assertEqual(denied.wait(timeout=3), 0)
            unknown = self.start("unknown", endpoint, keys)
            self.line(unknown, "auth_timeout")
            self.assertEqual(unknown.wait(timeout=3), 0)
            network = self.start("network", endpoint, keys)
            self.line(network, "registered")
            self.send(manager, "apply")
            self.assertTrue(self.line(manager, "apply")["accepted"])
            self.line(network, "receipt")
            self.send(manager, "status")
            self.assertTrue(self.line(manager, "status")["applied"])
            self.send(network, "close")
            self.line(network, "closed")
            self.assertEqual(network.wait(timeout=3), 0)
            self.send(manager, "status")
            self.assertFalse(self.line(manager, "status")["applied"])
            self.send(manager, "save new-site-name")
            self.assertTrue(self.line(manager, "save")["saved"])
            manager.kill()
            self.assertLess(manager.wait(timeout=3), 0)
            self.line(observer, "stale", timeout=4)
            manager2 = self.start("serve", endpoint, keys, root)
            self.line(manager2, "listening")
            self.assertEqual(self.line(observer, "reconnected", timeout=6)["revision"], 2)
            self.assertEqual(observer.wait(timeout=3), 0)
            self.send(manager2, "status")
            self.assertFalse(self.line(manager2, "status")["applied"])
            self.send(manager2, "quit")
            self.assertEqual(manager2.wait(timeout=3), 0)


if __name__ == "__main__":
    unittest.main()
