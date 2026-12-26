"""Focused checks for production deployment and readiness validation."""

import copy
import fcntl
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from gateway_permissions import module

ROOT = Path(__file__).resolve().parents[2]


class ProductionLauncher(unittest.TestCase):
    def setUp(self):
        self.supervisor = module(ROOT / "packaging/service/sbk-edge-supervisor.py", "production_supervisor")
        self.config = json.loads((ROOT / "packaging/service/production-ports.example.json").read_text())

    def test_invalid_service_declaration_stops_before_service_config(self):
        runtime, manager = self.config["services"]
        for replacement in (
            {"credentials": {"uid": runtime["credentials"]["uid"], "gid": 23102, "groups": [23110]}},
            {"credentials": {"uid": 23102, "gid": 23110, "groups": [23110]}},
            {"credentials": {"uid": 23102, "gid": 23102, "groups": []}},
            {"credentials": {"uid": 0, "gid": 23102, "groups": [23110]}},
            {"command": ["/bin/false", *manager["command"][1:]]},
            {"requires": ["runtime"]},
        ):
            candidate = copy.deepcopy(self.config)
            candidate["services"][1].update(replacement)
            with (self.subTest(replacement=replacement),
                  patch.object(self.supervisor.os, "geteuid", return_value=0),
                  patch.object(self.supervisor, "protected_cow_file", return_value=json.dumps(candidate)),
                  patch.object(self.supervisor, "production_metadata") as metadata,
                  self.assertRaises(ValueError)):
                self.supervisor.production_deployment("/etc/production.json", Path("/usr/bin"))
            metadata.assert_not_called()

    def test_runtime_readiness_requires_production_epoch_and_generation(self):
        runtime = {"event": "production_bootstrap_ready", "bootstrap_ready": True,
                   "runtime_epoch": "7a" * 16, "generation": 1, "ready_for_control": False}
        self.assertEqual(self.supervisor.production_startup("runtime", runtime),
                         {"runtime_epoch": "7a" * 16, "generation": 1})
        for invalid in ({"event": "listening"}, {"runtime_epoch": "123"}, {"generation": True},
                        {"bootstrap_ready": False}, {"ready_for_control": True}):
            with self.subTest(invalid=invalid):
                self.assertIsNone(self.supervisor.production_startup("runtime", runtime | invalid))
        self.assertIsNone(self.supervisor.production_startup("manager-web", runtime))

    def test_manager_reports_start_without_claiming_readiness(self):
        event = {"event": "starting", "port": 8443}
        self.assertEqual(self.supervisor.production_startup("manager-web", event), {"started": True, "port": 8443})
        self.assertIsNone(self.supervisor.production_startup("manager-web", event | {"port": False}))
        self.assertIsNone(self.supervisor.production_startup("runtime", event))

    def test_wan_probe_never_certifies_dataplane_or_write(self):
        agent = {"event": "production_net_agent_status", "config_owner_available": True, "dataplane_ready": False}
        owner = {"event": "production_config_listening", "wan_write_ready": False}
        self.assertEqual(self.supervisor.production_startup("net-agent", agent),
                         {"config_owner_available": True, "dataplane_ready": False})
        self.assertEqual(self.supervisor.production_startup("manager-config", owner),
                         {"listening": True, "wan_write_ready": False})
        self.assertIsNone(self.supervisor.production_startup("net-agent", agent | {"dataplane_ready": True}))
        self.assertIsNone(self.supervisor.production_startup("manager-config", owner | {"wan_write_ready": True}))

        backend = {"event": "production_net_agent_backend", "guard_owned": True, "dataplane_ready": False}
        self.assertEqual(self.supervisor.production_startup("net-agent", backend),
                         {"managed_backend": True, "guard_owned": True, "dataplane_ready": False})
        self.assertIsNone(self.supervisor.production_startup("net-agent", backend | {"guard_owned": False}))
        self.assertIsNone(self.supervisor.production_startup("net-agent", backend | {"dataplane_ready": True}))
        baseline = {"event": "production_wan_baseline_verified", "lan_address": "198.51.100.2", "revision": 3}
        self.assertEqual(self.supervisor.production_startup("manager-config", baseline),
                         {"listening": True, "wan_write_ready": True, "lan_address": "198.51.100.2", "revision": 3})
        self.assertIsNone(self.supervisor.production_startup("manager-config", baseline | {"lan_address": "::1"}))
        self.assertIsNone(self.supervisor.production_startup("manager-config", baseline | {"revision": True}))

    def test_guard_refuses_init_network_namespace(self):
        try:
            init = os.stat("/proc/1/ns/net")
        except PermissionError:
            # Non-root cannot stat PID 1's namespace; any stat result with st_dev/st_ino drives the same guard logic.
            init = os.stat("/proc/self/ns/net")
        with patch.object(self.supervisor.os, "stat", return_value=init):
            with self.assertRaises(ValueError):
                self.supervisor.production_guard_namespace({"device": init.st_dev, "inode": init.st_ino})

    def test_physical_probe_evidence_is_sealed_and_read_only(self):
        profile = {"ethernet_ports": [{"id": "eth_wan"}, {"id": "eth_lan"}]}
        evidence = [{"id": "eth_wan"}, {"id": "eth_lan"}]
        scope = {"device": 1, "inode": 2}
        with (patch.object(self.supervisor, "protected_cow_file", return_value=json.dumps(profile).encode()),
              patch.object(self.supervisor, "production_guard_namespace"),
              patch.object(self.supervisor, "physical_port_evidence", return_value=evidence)):
            with self.supervisor.production_guard_handoff(scope, "/hardware.json", physical_probe=True) as fd:
                sealed = fcntl.F_SEAL_WRITE | fcntl.F_SEAL_GROW | fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_SEAL
                self.assertEqual(fcntl.fcntl(fd, fcntl.F_GET_SEALS) & sealed, sealed)
                document = json.loads(os.pread(fd, 256 * 1024, 0))
                self.assertEqual(document["physical_ports"], evidence)
                self.assertNotIn("backend", document)
            with self.assertRaises(ValueError), self.supervisor.production_guard_handoff(
                    scope, "/hardware.json", {}, physical_probe=True):
                self.fail("a physical probe cannot receive a managed backend")

        empty = {"revision": None, "lan_verified": False, "static_wan_verified": False}
        event = {"event": "production_net_agent_status", "config_owner_available": True, "dataplane_ready": False,
                 "guard_owned": True, "physical_ports_verified": False, "ipv4_readback": empty}
        observed = self.supervisor.production_startup("net-agent", event)
        self.assertFalse(observed["physical_ports_verified"])
        self.assertNotIn("wan_write_ready", observed)
        self.assertIsNone(self.supervisor.production_startup("net-agent", event | {"physical_ports_verified": 1}))
        self.assertIsNone(self.supervisor.production_startup("net-agent", event | {"ipv4_readback": empty | {"revision": 1}}))

    def test_physical_backend_requires_the_pinned_lan_for_https(self):
        scope = {"device": 1, "inode": 2}
        pins = [{"id": "eth_wan", "name": "eth0"}, {"id": "eth_lan", "name": "eth1"}]
        backend = {"physical_roles": {"wan": "eth_wan", "lan": "eth_lan"}, "daemon_fd": 4}
        with (patch.object(self.supervisor, "protected_cow_file", return_value=b"{}"),
              patch.object(self.supervisor, "production_guard_namespace"),
              patch.object(self.supervisor, "physical_port_evidence", return_value=pins)):
            with self.supervisor.production_guard_handoff(scope, "/hardware.json", backend, web_interface="eth1") as fd:
                document = json.loads(os.pread(fd, 256 * 1024, 0))
                self.assertEqual(document["backend"], backend)
                self.assertEqual(document["physical_ports"], pins)
                self.assertNotIn("upstream_fd", document["backend"])
            for interface in (None, "eth0", "veth1"):
                with self.subTest(interface=interface), self.assertRaises(ValueError), \
                        self.supervisor.production_guard_handoff(scope, "/hardware.json", backend, web_interface=interface):
                    self.fail("HTTPS must bind to the pinned physical LAN")

    @unittest.skipUnless(os.geteuid() == 0, "requires ownership checks on a private Linux fixture")
    def test_wan_preflight_checks_real_deployment_without_starting_any_service(self):
        with tempfile.TemporaryDirectory(prefix="sbk-wan-preflight-", dir="/run") as directory:
            root = Path(directory)
            config = json.loads((ROOT / "packaging/service/production-wan.example.json").read_text())

            def owned(path, uid, gid, mode, data=None):
                if data is None:
                    path.mkdir(parents=True, exist_ok=True)
                else:
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(data if isinstance(data, str) else json.dumps(data))
                os.chown(path, uid, gid)
                path.chmod(mode)
                return str(path)

            source = root / "libexec/sbk-edge/sbk-edge-supervisor.py"
            source.parent.mkdir(parents=True)
            prefix = os.environ.get("SBK_TEST_WAN_PREFIX")
            script = Path(prefix) / "libexec/sbk-edge" / source.name if prefix else ROOT / "packaging/service" / source.name
            shutil.copyfile(script, source)
            source.chmod(0o755)
            launcher = [source] if prefix else [sys.executable, "-B", source]
            status = root / "state/status.json"
            owned(status.parent, 0, 0, 0o700)
            config["status_file"] = str(status)
            deployment = root / "production.json"
            runtime, web, owner, agent = config["services"]
            for service in config["services"]:
                command = service["command"]
                command[0] = owned(root / "bin" / Path(command[0]).name, 0, 0, 0o755, "#!/bin/sh\nexit 99\n")
                for index in range(2, len(command), 2):
                    command[index] = str(root / service["id"] / Path(command[index]).name)

            def key(vault, name, uid, gid):
                folder = root / "keys" / vault
                owned(folder, uid, gid, 0o700)
                return owned(folder / name, uid, gid, 0o600, "fixture")

            runtime_endpoint = owned(root / "ports-ipc", 23101, 23110, 0o750)
            wan_endpoint = owned(root / "manager-ipc", 23103, 23103, 0o750)
            owned(Path(runtime["command"][2]), 23101, 23110, 0o600, {})
            owned(Path(runtime["command"][4]), 23101, 23110, 0o600, {
                "schema_version": 1, "endpoint_directory": runtime_endpoint, "resource_profile": "standard",
                "secret_key_file": key("runtime", "private", 23101, 23110),
                "manager_public_key_file": key("runtime", "web", 23101, 23110),
            })

            def client(role, endpoint, uid, gid):
                return {"endpoint_directory": endpoint, **{
                    field: key(role, field, uid, gid) for field in ("secret_key_file", "public_key_file", "server_key_file")}}

            web_settings = {
                "runtime": dict(client("ports", runtime_endpoint, 23102, 23102),
                                resource_profile="standard", capabilities_source="production_runtime"),
                "network_read": client("reader", wan_endpoint, 23102, 23102),
                "wan_write": client("writer", wan_endpoint, 23102, 23102),
            }
            for field, mode in (("tls_key_file", 0o600), ("auth_file", 0o600), ("tls_cert_file", 0o644), ("web_file", 0o644)):
                web_settings[field] = owned(root / "manager-web" / field, 23102, 23102, mode, "fixture")
            owned(root / "manager-web/work", 23102, 23102, 0o700)
            web_path = Path(web["command"][2])
            owned(web_path, 23102, 23102, 0o600, web_settings)
            owner_path = Path(owner["command"][2])
            owner_settings = {"schema_version": 1, "hardware_config": runtime["command"][2], "store": str(root / "store"),
                "config_branches": {"uid": 23103, "gid": 23103}, "ipc": {
                "endpoint_directory": wan_endpoint, "secret_key_file": key("owner", "private", 23103, 23103),
                "peers": {role: key("owner", role, 23103, 23103) for role in ("network_read", "wan_write", "network_owner")},
            }}
            owned(owner_path, 0, 0, 0o600, owner_settings)
            owned(Path(agent["command"][2]), 0, 23104, 0o640, {"ipc": client("agent", wan_endpoint, 23104, 23104)})
            owned(deployment, 0, 0, 0o600, config)

            def invoke(mode="--validate-production-wan"):
                return subprocess.run([*launcher, mode, deployment], capture_output=True, timeout=4)

            ready = invoke()
            if ready.returncode:
                self.supervisor.production_deployment(str(deployment), root / "bin", wan=True)
            self.assertEqual(ready.returncode, 0, ready)
            self.assertEqual(json.loads(ready.stdout)["event"], "production_wan_preflight_passed")
            self.assertEqual(invoke("--run-production-ports").returncode, 1)
            signed_manager = root / "bin/sbk-edge-manager-config-lab"
            bench = copy.deepcopy(config)
            bench["services"][2]["command"][0] = owned(signed_manager, 0, 0, 0o755, "#!/bin/sh\nexit 99\n")
            owned(deployment, 0, 0, 0o600, bench)
            with patch.object(self.supervisor, "HORUS_SIGNED_MANAGER", signed_manager):
                with self.assertRaises(ValueError):
                    self.supervisor.production_deployment(str(deployment), root / "bin", wan=True)
                bench.update(boot_network_guard={"device": 1, "inode": 1}, wan_backend={})
                owned(deployment, 0, 0, 0o600, bench)
                horus_owner = copy.deepcopy(owner_settings)
                horus_owner["root_wan_archive"] = {"mount": str(root / "archive"),
                    "uuid": "20c90cb0-b150-4fa0-a219-4cf7602ac2a2",
                    "partition": {"number": 10, "start_sector": 2048, "sectors": 1024}}
                horus_owner["wan_journal_root"] = owned(root / "horus-wan-journals", 0, 0, 0o755)
                owned(owner_path, 0, 0, 0o600, horus_owner)
                owned(web_path, 23102, 23102, 0o600, web_settings | {"lan": {
                    "address": "198.51.100.2", "interface": "labl2"}})
                with patch.object(self.supervisor, "production_guard_namespace"), patch.object(
                        self.supervisor, "production_backend_settings"):
                    with self.assertRaises(ValueError):
                        self.supervisor.production_deployment(str(deployment), root / "bin", wan=True)
                    horus_owner["config_branches"]["boot_policy"] = {"backend": "horus-emmc-misc-v1"}
                    horus_owner["factory_wan_baseline_sha256"] = "ab" * 32
                    owned(owner_path, 0, 0, 0o600, horus_owner)
                    self.assertEqual(self.supervisor.production_deployment(str(deployment), root / "bin", wan=True), bench)
                    owned(owner_path, 0, 0, 0o600, horus_owner | {"factory_wan_baseline_sha256": "0" * 64})
                    with self.assertRaises(ValueError):
                        self.supervisor.production_deployment(str(deployment), root / "bin", wan=True)
                    horus_runtime = root / "bin/sbk-edge-runtime-service"
                    horus_web = root / "bin/sbk-edge-horus-web"
                    for program in (horus_runtime, horus_web):
                        owned(program, 0, 0, 0o755, "#!/bin/sh\nexit 99\n")
                    shared_hardware = owned(root / "horus-hardware.json", 0, 0, 0o644, {})
                    horus_owner["hardware_config"] = shared_hardware
                    owned(owner_path, 0, 0, 0o600, horus_owner)
                    runtime_ipc = Path(runtime["command"][4])
                    original_ipc = json.loads(runtime_ipc.read_text())
                    owned(runtime_ipc, 23101, 23110, 0o600, original_ipc | {"resource_profile": "low_memory_256_mib"})
                    horus_web_settings = copy.deepcopy(web_settings)
                    del horus_web_settings["web_file"]
                    horus_web_settings.update(lan={"address": "198.51.100.2", "interface": "labl2"}, listen_port=443)
                    horus_web_settings["runtime"].update(capabilities_source="linux_observer", resource_profile="low_memory_256_mib")
                    owned(web_path, 23102, 23102, 0o600, horus_web_settings)
                    bundle = copy.deepcopy(bench)
                    bundle["horus_wan_bundle"] = True
                    bundle["services"][0]["command"] = [str(horus_runtime), "--horus-wan-ports", shared_hardware, str(runtime_ipc)]
                    bundle["services"][1]["command"][0] = str(horus_web)
                    bundle["services"][1]["credentials"]["capabilities"] = ["net_bind_service"]
                    with patch.object(self.supervisor, "HORUS_WAN_RUNTIME", horus_runtime), patch.object(
                            self.supervisor, "HORUS_WAN_WEB", horus_web):
                        owned(deployment, 0, 0, 0o600, bundle)
                        self.assertEqual(self.supervisor.production_deployment(str(deployment), root / "bin", wan=True), bundle)
                        for field, value in (("executable", web["command"][0]), ("capabilities", ["net_raw"])):
                            tampered = copy.deepcopy(bundle)
                            if field == "executable":
                                tampered["services"][1]["command"][0] = value
                            else:
                                tampered["services"][1]["credentials"]["capabilities"] = value
                            owned(deployment, 0, 0, 0o600, tampered)
                            with self.subTest(horus_bundle=field), self.assertRaises(ValueError):
                                self.supervisor.production_deployment(str(deployment), root / "bin", wan=True)
                    owned(runtime_ipc, 23101, 23110, 0o600, original_ipc)
            owned(owner_path, 0, 0, 0o600, owner_settings)
            owned(web_path, 23102, 23102, 0o600, web_settings)
            owned(deployment, 0, 0, 0o600, config)
            for fault in ("shared_uid", "missing_capability", "wrong_endpoint", "wrong_key_mode", "aliased_role_key",
                          "bootstrap_identity", "bootstrap_writer"):
                with self.subTest(fault=fault):
                    manifest = copy.deepcopy(config)
                    settings = copy.deepcopy(web_settings)
                    startup = copy.deepcopy(owner_settings)
                    writer_secret = Path(web_settings["wan_write"]["secret_key_file"])
                    if fault == "shared_uid":
                        manifest["services"][3]["credentials"]["uid"] = 23103
                    elif fault == "missing_capability":
                        manifest["services"][3]["credentials"]["capabilities"] = []
                    elif fault == "wrong_endpoint":
                        settings["wan_write"]["endpoint_directory"] = runtime_endpoint
                    elif fault == "wrong_key_mode":
                        writer_secret.chmod(0o640)
                    elif fault == "aliased_role_key":
                        settings["wan_write"]["secret_key_file"] = settings["network_read"]["secret_key_file"]
                    elif fault == "bootstrap_identity":
                        startup["config_branches"]["uid"] = 23104
                    else:
                        startup["root_writer"] = {}
                    owned(deployment, 0, 0, 0o600, manifest)
                    owned(web_path, 23102, 23102, 0o600, settings)
                    owned(owner_path, 0, 0, 0o600, startup)
                    result = invoke()
                    self.assertEqual(result.returncode, 1, result)
                    self.assertEqual(json.loads(result.stderr)["event"], "production_wan_preflight_failed")
                    writer_secret.chmod(0o600)
            self.assertFalse(status.exists())

            if os.environ.get("SBK_TEST_PHYSICAL_WAN") == "1":
                network, init = (os.stat(path) for path in ("/proc/self/ns/net", "/proc/1/ns/net"))
                self.assertNotEqual((network.st_dev, network.st_ino), (init.st_dev, init.st_ino))
                scope = {"device": network.st_dev, "inode": network.st_ino}
                for extra in ({"wan_physical_probe": True},
                              {"boot_network_guard": scope, "wan_physical_probe": False},
                              {"boot_network_guard": scope, "wan_physical_probe": True, "wan_backend": {}},
                              {"boot_network_guard": scope, "wan_physical_probe": True}):
                    owned(deployment, 0, 0, 0o600, config | extra)
                    self.assertEqual(invoke().returncode, 1)
                owned(web_path, 23102, 23102, 0o600, web_settings)
                probe = copy.deepcopy(config) | {"boot_network_guard": scope, "wan_physical_probe": True}
                next(item for item in probe["services"] if item["id"] == "net-agent")["credentials"]["capabilities"] = ["net_admin"]
                owned(deployment, 0, 0, 0o600, probe)
                fixture = json.loads((ROOT / "board_profiles/sbk-edge-horus/hardware.ota-bench.json").read_text())
                probe_hardware = owned(root / "physical-hardware.json", 0, 0, 0o600, fixture)
                owned(owner_path, 0, 0, 0o600, owner_settings | {"hardware_config": probe_hardware})
                self.assertEqual(invoke().returncode, 0)
                ip = shutil.which("ip")
                subprocess.run([ip, "link", "add", "eth0", "type", "veth", "peer", "name", "eth1"],
                               check=True, timeout=4)
                try:
                    result = invoke("--run-production-wan")
                    self.assertEqual(result.returncode, 1, result)
                    self.assertFalse(status.exists())
                    nft = ["/usr/sbin/nft", "-j", "list", "table", "inet", self.supervisor.WAN_BOOT_GUARD_TABLE]
                    rows = json.loads(subprocess.check_output(nft, timeout=4))["nftables"]
                    self.assertEqual([row["chain"]["policy"] for row in rows if "chain" in row], ["drop"] * 3)
                    print("physical WAN: veth refused before service exec, boot guard stayed closed")
                finally:
                    subprocess.run([ip, "link", "del", "eth0"], check=True, timeout=4)

            if not prefix:
                return
            # Test installed native entrypoints in a namespace with intentionally
            # unverified boot inputs. The actual Web binary must stay gated.
            root.chmod(0o755)
            check_guard = os.environ.get("SBK_TEST_WAN_GUARD") == "1"
            if check_guard:
                network = os.stat("/proc/self/ns/net")
                init = os.stat("/proc/1/ns/net")
                self.assertNotEqual((network.st_dev, network.st_ino), (init.st_dev, init.st_ino))
                config["boot_network_guard"] = {"device": network.st_dev, "inode": network.st_ino}
            owned(deployment, 0, 0, 0o600, config)
            owned(web_path, 23102, 23102, 0o600, web_settings)
            hardware_path = root / "manager-config/hardware.json"
            hardware = ROOT / "tests/fixtures/config/site/lab-2eth.hardware.json"
            owner_settings["hardware_config"] = owned(hardware_path, 0, 0, 0o600, hardware.read_text())
            owner_settings["config_branches"].update({
                "install_context_root": str(root / "install"), "selection_root": str(root / "selection"),
                "registry_root": str(root / "registry"), "branches_root": str(root / "branches"),
                "legacy_branch_id": "a" * 32, "installed_trust": str(root / "missing-trust.json"),
                "boot_policy": {"mtd_name": "boot-env", "mtd_bytes": 65536, "erase_bytes": 4096,
                                "environment_bytes": 4096, "maximum_attempts": 3, "environment_offset": 0,
                                "slots": [{"id": "slot-a", "bootname": "A", "serial": "root-a"},
                                          {"id": "slot-b", "bootname": "B", "serial": "root-b"}]},
            })
            owned(owner_path, 0, 0, 0o600, owner_settings)
            for service in (runtime, web, owner, agent):
                path = Path(service["command"][0])
                shutil.copyfile(Path(prefix) / "bin" / path.name, path)
            with (root / "launcher.log").open("w+") as log:
                proc = subprocess.Popen([*launcher, "--run-production-wan", deployment],
                                        stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline:
                        if status.is_file():
                            services = json.loads(status.read_text())["services"]
                            if (services["manager-config"]["last_exit"] == 1 and
                                    services["net-agent"]["status"].get("config_owner_available") is False and
                                    (not check_guard or services["net-agent"]["status"].get("guard_owned") is True)):
                                break
                        self.assertIsNone(proc.poll())
                        time.sleep(0.05)
                    else:
                        log.seek(0)
                        self.fail(log.read())
                    for service in ("manager-web", "net-agent"):
                        self.assertFalse(services[service]["ready"])
                    self.assertIsNone(services["manager-web"]["pid"])
                    self.assertEqual(services["manager-web"]["restarts"], 0)
                    self.assertIsNone(services["manager-web"]["last_exit"])
                    kernel = dict(line.split(":", 1) for line in
                                  Path(f'/proc/{services["net-agent"]["pid"]}/status').read_text().splitlines() if ":" in line)
                    self.assertEqual(kernel["Uid"].split(), ["23104"] * 4)
                    self.assertEqual(kernel["Gid"].split(), ["23104"] * 4)
                    self.assertEqual(kernel["Groups"].split(), ["23103"])
                    mask = sum(1 << self.supervisor.NETWORK_CAPABILITIES[cap] for cap in agent["credentials"]["capabilities"])
                    for capability_set in ("CapEff", "CapPrm", "CapBnd", "CapAmb"):
                        self.assertEqual(int(kernel[capability_set], 16), mask)
                    self.assertEqual(kernel["NoNewPrivs"].strip(), "1")
                    if check_guard:
                        old_pid = services["net-agent"]["pid"]
                        os.kill(old_pid, signal.SIGKILL)
                        deadline = time.monotonic() + 8
                        while time.monotonic() < deadline:
                            services = json.loads(status.read_text())["services"]
                            new = services["net-agent"]
                            if new["pid"] not in (None, old_pid) and new["status"].get("guard_owned") is True:
                                break
                            self.assertIsNone(proc.poll())
                            time.sleep(0.05)
                        else:
                            log.seek(0)
                            self.fail(log.read())
                        self.assertIsNone(services["manager-web"]["pid"])
                        print("installed CP1: restarted net-agent reclaimed the same closed kernel guard")
                    print("installed CP1: ConfigOwner rejected boot, net-agent ran with declared caps, Web remained stopped")
                finally:
                    proc.terminate()
                    proc.wait(timeout=15)
                self.assertEqual(proc.returncode, 0)
                self.assertFalse(any(row["pid"] for row in json.loads(status.read_text())["services"].values()))
                if check_guard:
                    log.seek(0)
                    guard_event = '{"event":"production_wan_boot_guard_verified"}'
                    self.assertEqual(log.readline().strip(), guard_event)
                    table = self.supervisor.WAN_BOOT_GUARD_TABLE
                    nft = ["/usr/sbin/nft"]
                    verified = subprocess.run([*nft, "-j", "list", "table", "inet", table], check=True,
                                              capture_output=True, timeout=4)
                    objects = json.loads(verified.stdout)["nftables"]
                    self.assertEqual(next(row["table"]["comment"] for row in objects if "table" in row),
                                     self.supervisor.WAN_BOOT_GUARD_OWNER)
                    self.assertEqual([row["chain"]["policy"] for row in objects
                                      if "chain" in row], ["drop", "drop", "drop"])
                    installed_hook = Path(prefix) / "libexec/sbk-edge/dhcp-event"
                    if installed_hook.is_file():
                        hook = source.with_name("dhcp-event")
                        shutil.copyfile(installed_hook, hook)
                        hook.chmod(0o755)
                        vici = Path(owned(root / "vici", 0, 23104, 0o750))
                        endpoint = vici / "c.sock"
                        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as daemon, subprocess.Popen(
                                ["unshare", "--net", "--", "sleep", "30"]) as upstream:
                            try:
                                daemon.bind(str(endpoint))
                                daemon.listen()
                                os.chown(endpoint, 0, 23104)
                                endpoint.chmod(0o660)
                                deadline = time.monotonic() + 3
                                while os.stat(f"/proc/{upstream.pid}/ns/net").st_ino == network.st_ino:
                                    self.assertLess(time.monotonic(), deadline)
                                    time.sleep(0.02)
                                config["services"][3]["credentials"]["capabilities"] = ["net_admin", "net_raw", "net_bind_service"]
                                config["wan_backend"] = {"tag": "7b" * 16, "upstream_pid": upstream.pid,
                                    "upstream_index": 2, "resolver_directory": owned(root / "resolver", 23104, 23104, 0o700),
                                    "dhcp_client": owned(root / "bin/dhcp-unreachable", 0, 0, 0o755, "#!/bin/sh\nexit 99\n"),
                                    "vici": {"pid": os.getpid(), "socket": str(endpoint),
                                    "certificate": owned(vici / "cert", 0, 0, 0o644, "startup fixture"),
                                    "authority": owned(vici / "ca", 0, 0, 0o644, "startup fixture"),
                                    "credential_ref": "gateway", "trust_ref": "ca", "interface_id": 42}}
                                journal_path = root / "wan-journals"
                                owner_settings["wan_journal_root"] = owned(journal_path, 0, 0, 0o755)
                                owner_settings["root_wan_archive"] = {"mount": str(root / "archive"),
                                    "uuid": "20c90cb0-b150-4fa0-a219-4cf7602ac2a2",
                                    "partition": {"number": 10, "start_sector": 2048, "sectors": 1024}}
                                web_settings["lan"] = {"address": "198.51.100.2", "interface": "labl2"}
                                owned(deployment, 0, 0, 0o600, config)
                                owned(owner_path, 0, 0, 0o600, owner_settings)
                                owned(web_path, 23102, 23102, 0o600, web_settings)
                                self.supervisor.production_deployment(str(deployment), root / "bin", wan=True)
                                with (root / "managed.log").open("w+") as managed_log:
                                    managed_proc = subprocess.Popen([*launcher, "--run-production-wan", deployment],
                                                                     stdout=managed_log, stderr=managed_log)
                                    try:
                                        deadline = time.monotonic() + 8
                                        while time.monotonic() < deadline and managed_proc.poll() is None:
                                            rows = json.loads(status.read_text())["services"]
                                            if (rows["net-agent"]["status"].get("managed_backend") is True and
                                                    rows["manager-config"]["last_exit"] == 1):
                                                self.assertFalse(rows["net-agent"]["ready"])
                                                self.assertIsNone(rows["manager-web"]["pid"])
                                                self.assertEqual(list(journal_path.iterdir()), [])
                                                break
                                            time.sleep(0.05)
                                        else:
                                            managed_log.seek(0)
                                            self.fail(managed_log.read())
                                    finally:
                                        if managed_proc.poll() is None:
                                            managed_proc.terminate()
                                        managed_proc.wait(timeout=15)
                                self.assertEqual(managed_proc.returncode, 0)
                                print("installed CP1: launcher handed managed backend its descriptors and kept Web stopped")
                            finally:
                                upstream.terminate()
                        del config["wan_backend"]
                        del owner_settings["wan_journal_root"], owner_settings["root_wan_archive"], web_settings["lan"]
                        owned(owner_path, 0, 0, 0o600, owner_settings)
                        owned(web_path, 23102, 23102, 0o600, web_settings)
                        owned(deployment, 0, 0, 0o600, config)
                    subprocess.run([*nft, "add", "rule", "inet", table, "forward", "accept"], check=True, timeout=4)
                    status.unlink()
                    rejected = invoke("--run-production-wan")
                    self.assertEqual(rejected.returncode, 1, rejected)
                    self.assertFalse(status.exists())
                    self.assertNotIn(guard_event.encode(), rejected.stdout)
                    print("installed CP1: nft guard verified before exec, retained on stop, refused changed kernel rules")


if __name__ == "__main__":
    unittest.main()
