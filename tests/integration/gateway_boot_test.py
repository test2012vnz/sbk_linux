"""Exercise foreground service composition and persistent polling recovery."""

from collections import deque
import copy
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from manager_polling_test import exercise, fixture_profiles
from nb03_iec104_master import Peer


class Gateway:
    def __init__(self, child, state):
        self.child, self.state = child, state
        self.buffer = bytearray()
        self.events = deque(maxlen=512)

    def drain(self, timeout=0.05):
        if select.select([self.child.stdout], [], [], timeout)[0]:
            chunk = os.read(self.child.stdout.fileno(), 4096)
            assert chunk, (self.child.poll(), self.child.stderr.read())
            self.buffer.extend(chunk)
            while b"\n" in self.buffer:
                line, _, rest = self.buffer.partition(b"\n")
                self.buffer[:] = rest
                self.events.append(json.loads(line))

    def snapshot(self):
        return json.loads(self.state.read_text())["services"] if self.state.exists() else {}

    def wait(self, predicate, timeout=12):
        deadline = time.monotonic() + timeout
        while True:
            self.drain()
            state = self.snapshot()
            if predicate(state):
                return state
            assert time.monotonic() < deadline, (state, list(self.events)[-20:])

    def send(self, service, line):
        self.control({"service": service, "line": line})

    def control(self, value):
        self.child.stdin.write((json.dumps(value) + "\n").encode())
        self.child.stdin.flush()

    def maintenance(self):
        return json.loads(self.state.read_text()).get("maintenance") if self.state.exists() else None

    def health(self):
        return json.loads(self.state.read_text()).get("health", {}) if self.state.exists() else {}

    def command(self, service, line, event, timeout=8):
        self.events.clear()
        self.send(service, line)
        deadline = time.monotonic() + timeout
        while True:
            self.drain()
            for item in self.events:
                if item.get("service") == service and item.get("data", {}).get("event") == event:
                    return item["data"]
            assert time.monotonic() < deadline, (service, line, self.snapshot(), list(self.events)[-20:])


def prepare_services(info, supervisor_script, reset=False, provision_script=None,
                     health_reporting=False, time_service=False, update_lab=None, cow_startup=None):
    """Prepare service inputs without starting owners or changing COW selection."""
    root = info["root"]
    info["injected_connector_restarts"] = 0
    manager_file, state_file, deployment = (root / name for name in ("manager.json", "services-status.json", "services.json"))
    maintenance_file = root / "maintenance.json"
    manager_settings = dict(info["manager_settings"])
    manager_stores = None
    if cow_startup is not None:
        if not (provision_script and health_reporting and time_service):
            raise ValueError("COW health composition requires explicit provisioning, health and time")
        for name in ("store", "polling_store", "polling_factory", "config_branches"):
            manager_settings[name] = cow_startup[name]
        info["manager_settings"]["polling_factory"] = cow_startup["polling_factory"]
        manager_stores = {name: Path(cow_startup[name]) for name in ("store", "polling_store")}
    if update_lab is not None:
        if provision_script is None:
            raise ValueError("catalog gateway requires explicit service provisioning")
        from gateway_catalog import prepare_catalog
        prepare_catalog(info, manager_settings)
    if time_service:
        from gateway_time import prepare_time
        prepare_time(info, manager_settings)
        if update_lab is not None:
            from gateway_catalog import prepare_archive_catalog
            prepare_archive_catalog(info, manager_settings)
    if health_reporting:
        manager_settings["health_reporting"] = True
        for path in (info["runtime_settings"], info["connector_settings"]):
            settings = json.loads(path.read_text()); settings["health_reporting"] = True
            path.write_text(json.dumps(settings))
    if reset:
        manager_settings["maintenance_file"] = str(maintenance_file)
    manager_file.write_text(json.dumps(manager_settings))
    connector_options = json.loads(info["connector_settings"].read_text())["iec104"]
    deployment_config = {"schema_version": 1, "status_file": str(state_file), "services": [
        {"id": "manager", "command": [info["manager"], "run-config", str(manager_file)]},
        {"id": "runtime", "requires": ["manager"], "command": [info["runtime"], str(info["runtime_settings"])]},
        {"id": "connector", "requires": ["runtime"], "network_ready": {"interface": connector_options["lan_interface"], "address": connector_options["address"]},
         "command": [info["connector"], str(info["connector_settings"]), "--fixture-stdin"]}]}
    if reset:
        deployment_config["maintenance_file"] = str(maintenance_file)
    if provision_script is not None:
        from gateway_permissions import prepare
        prepare(info, deployment_config, provision_script, supervisor_script, manager_stores=manager_stores)
    if cow_startup is not None:
        deployment_config["services"][0]["command"][1] = "run-config-cow"
        manager_file.chmod(0o600)
    if health_reporting:
        deployment_config["health"] = {"stable_ms": 500}
        for service in deployment_config["services"]:
            service["health"] = {"component": service["id"], "timeout_ms": 3000}
    deployment.write_text(json.dumps(deployment_config))
    deployment.chmod(0o600)
    state_file.unlink(missing_ok=True)
    return deployment, state_file


def launch(info, start, supervisor_script, network_ready=None, reset=False, provision_script=None,
           health_reporting=False, time_service=False, update_lab=None, failure_observer=None, cow_startup=None):
    """Launch the shared composition without running any fault/test scenario."""
    deployment, state_file = prepare_services(info, supervisor_script, reset, provision_script,
        health_reporting, time_service, update_lab, cow_startup)
    arguments = ("--cow-run-services", deployment) if cow_startup is not None else (deployment,)
    child = start(sys.executable, "-B", supervisor_script, *arguments)
    gateway = Gateway(child, state_file)
    try:
        gateway.wait(lambda state: state.get("manager", {}).get("ready"))
        network = network_ready(gateway, info) if network_ready else None
    except BaseException:
        try:
            if failure_observer is not None: failure_observer(gateway)
        finally:
            if child.poll() is None:
                child.send_signal(signal.SIGTERM)
                try: child.wait(timeout=12)
                except subprocess.TimeoutExpired:
                    child.kill(); child.wait(timeout=3)
        raise
    return gateway, network


def boot(info, start, supervisor_script, network_ready=None, observe=None, reboot=False, reset=False, provision_script=None, health_reporting=False, time_service=False, ota_health_probe=None, update_lab=None):
    info["ota_health_probe"] = ota_health_probe
    root = info["root"]
    gateway, network = launch(info, start, supervisor_script, network_ready, reset, provision_script,
                              health_reporting, time_service, update_lab)
    child = gateway.child

    def active(revision, recoveries=0, applied=1):
        return gateway.wait(lambda state: state.get("runtime", {}).get("status", {}).get("active_revision") == revision
            and state["runtime"]["status"]["recoveries"] >= recoveries and state["runtime"]["status"]["applied"] >= applied
            and state.get("connector", {}).get("ready"))

    lineage_reference = root / "archive-lineage-reference.json"
    archive_lineage = {"observations": {}}
    if reboot:
        archive_lineage["lineage"] = json.loads(lineage_reference.read_text())

    def record_archive(phase):
        observed = gateway.command("connector", '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
        lineage = observed["lineage"]
        assert observed["faults"] == 0 and lineage is not None, (phase, observed)
        assert lineage["format"] == 1 and lineage["origin"] == "created" and lineage["operation"] is None
        assert len(lineage["branch"]) == 32 and int(lineage["branch"], 16) != 0
        if "lineage" not in archive_lineage:
            archive_lineage["lineage"] = lineage
            # Test-only reference, never used for admission or service input.
            assert not lineage_reference.exists()
            lineage_reference.write_text(json.dumps(lineage))
        assert lineage == archive_lineage["lineage"], (phase, observed, archive_lineage)
        archive_lineage["observations"][phase] = {name: observed[name] for name in ("cursor", "last_sequence", "records", "expired")}

    def power(phase):
        if health_reporting:
            if phase.startswith("rollback"):
                gateway.wait(lambda state: state["runtime"].get("health", {}).get("checks", {}).get("config_current") is False
                             and not gateway.health().get("trial_candidate"), timeout=10)
            else:
                gateway.wait(lambda state: gateway.health().get("trial_candidate"), timeout=12)
            info.setdefault("health_observations", {})[phase] = dict(gateway.health())
        if ota_health_probe is not None:
            from gateway_ota_health import probe_health
            probe_health(gateway, info, phase, not phase.startswith("rollback"))
        record_archive(phase)
        if observe:
            observe(gateway, phase)
            return
        address = json.loads(info["connector_settings"].read_text())["iec104"]["address"]
        deadline = time.monotonic() + 8
        while True:
            with socket.create_connection((address, info["port"]), timeout=2) as connection:
                peer = Peer(connection)
                peer.set_started(True)
                peer.gi(4660)
                actual = struct.unpack_from("<fB", peer.asdu(20, 13), 9)
            if actual == (2.5, 0):
                return
            assert time.monotonic() < deadline, actual
            gateway.drain()

    initial = (1 if reset else 4) if reboot else 1
    stable = initial if reboot else 4
    active(initial)
    if time_service:
        from gateway_time import exercise_time, time_status
        info["initial_time_epoch"] = time_status(gateway)["epoch"]
        if info.get("time_policy_store"):
            policy = gateway.command("manager", "time-policy-status", "time_policy_status")
            assert policy["phase"] == "ready" and policy["persisted"] == policy["applied"], policy
            info["initial_time_policy"] = {key: policy[key] for key in ("persisted", "applied", "active_sha256")}
        if not reboot:
            info["time_faults"] = exercise_time(gateway, info)
    if health_reporting and not reboot:
        from gateway_health import exercise_health
        info["health_faults"] = exercise_health(gateway, info)
    if provision_script is not None:
        from gateway_permissions import verify
        info["provisioning_check"] = verify(info, gateway.snapshot())
    initial_epoch = gateway.command("manager", "polling-status", "polling_status")["epoch"]
    assert gateway.snapshot()["connector"]["restarts"] == 0
    power("boot_live")
    if reset and reboot:
        power("reset_persisted")
    if not reboot:
        candidate = root / "candidate.json"

        def save(document, expected):
            candidate.write_text(json.dumps(document))
            if provision_script is not None:
                candidate.chmod(0o644)
            return gateway.command("manager", "save-polling " + json.dumps({"path": str(candidate), "expected_revision": expected}), "polling_saved")

        invalid = copy.deepcopy(info["logical"])
        invalid["devices"][0]["profile"]["revision"] = 99
        assert not save(invalid, 1)["saved"]
        assert save(info["logical"] | {"poll_interval_ms": 250}, 0)["conflict"]
        assert save(info["logical"] | {"poll_interval_ms": 250}, 1)["revision"] == 2
        active(2)
        power("config_applied")
        unsupported = copy.deepcopy(info["logical"])
        unsupported["devices"][0]["profile"]["revision"] = 2
        assert save(unsupported, 2)["revision"] == 3
        active(2, recoveries=1, applied=0)
        deadline = time.monotonic() + 5
        while gateway.command("manager", "polling-status", "polling_status")["phase"] != 5:
            assert time.monotonic() < deadline
            gateway.drain()
        power("rollback")
        if reset:
            previous_connector = gateway.snapshot()["connector"]["pid"]
            os.kill(previous_connector, signal.SIGKILL)
            gateway.wait(lambda state: state["connector"]["ready"] and state["connector"]["pid"] not in (None, previous_connector))
            active(2, recoveries=1, applied=0)
            info["injected_connector_restarts"] = 1
            power("rollback_connector_restarted")
        assert save(info["logical"] | {"poll_interval_ms": 300}, 3)["revision"] == 4
        active(4)
        power("config_restored")
    before = gateway.snapshot()
    os.kill(before["manager"]["pid"], signal.SIGKILL)
    gateway.wait(lambda state: state.get("manager", {}).get("ready") and state["manager"]["pid"] != before["manager"]["pid"])
    active(stable, applied=2)
    power("manager_restarted")
    if time_service:
        assert time_status(gateway)["epoch"] != info["initial_time_epoch"], "time epoch survived Manager restart"
        if info.get("initial_time_policy"):
            policy = gateway.command("manager", "time-policy-status", "time_policy_status")
            assert policy["phase"] == "ready" and all(policy[key] == value for key, value in info["initial_time_policy"].items()), policy
    before = gateway.snapshot()
    os.kill(before["runtime"]["pid"], signal.SIGKILL)
    gateway.wait(lambda state: state.get("runtime", {}).get("pid") not in (None, before["runtime"]["pid"]))
    active(stable)
    power("runtime_restarted")
    if network:
        network(gateway, power)
    protected = [path for name in ("manager-keys", "runtime-keys") for path in info["paths"][name].iterdir() if path.is_file()]
    if info.get("time_policy_store"):
        protected.extend(path for path in info["time_policy_store"].rglob("*") if path.is_file())
    protected_bytes = {path: path.read_bytes() for path in protected}
    reset_result = None
    if reset and not reboot:
        assert gateway.command("manager", "factory-reset", "factory_reset")["outcome"] == "denied"
        before_reset = gateway.command("manager", "polling-status", "polling_status")
        gateway.control({"action": "maintenance", "enabled": True, "services": ["runtime", "connector"]})
        gateway.wait(lambda state: gateway.maintenance() and gateway.maintenance()["phase"] == "quiesced"
            and all(state[name]["pid"] is None and state[name]["paused"] for name in ("runtime", "connector")))
        if health_reporting:
            assert gateway.health()["state"] == "maintenance" and not gateway.health()["trial_candidate"]
        if network_ready is None:
            polling_path = info["paths"]["polling-store"]
            quarantined = polling_path.with_name(polling_path.name + "-review-fault")
            polling_path.rename(quarantined)
            try:
                pending = gateway.command("manager", "factory-reset", "factory_reset")
                assert pending["outcome"] == "pending", pending
                pending_pid = gateway.snapshot()["manager"]["pid"]
                retry = gateway.command("manager", "factory-reset", "factory_reset")
                assert retry["outcome"] == "pending" and gateway.snapshot()["manager"]["pid"] == pending_pid, retry
            finally:
                quarantined.rename(polling_path)
            os.kill(pending_pid, signal.SIGKILL)
            gateway.wait(lambda state: state["manager"]["ready"] and state["manager"]["pid"] != pending_pid and gateway.maintenance()["phase"] == "completed")
            reset_result = next(item["data"] for item in reversed(gateway.events) if item.get("service") == "manager" and item.get("data", {}).get("event") == "factory_reset" and item["data"].get("outcome") == "completed")
        else:
            reset_result = gateway.command("manager", "factory-reset", "factory_reset")
        assert reset_result["outcome"] == "completed", reset_result
        assert reset_result["polling_revision"] == 1 and reset_result["polling_epoch"] != before_reset["epoch"], reset_result
        gateway.wait(lambda state: gateway.maintenance()["phase"] == "completed")
        manager_before = gateway.snapshot()["manager"]["pid"]
        os.kill(manager_before, signal.SIGKILL)
        gateway.wait(lambda state: state["manager"]["ready"] and state["manager"]["pid"] != manager_before
            and all(state[name]["pid"] is None and state[name]["paused"] for name in ("runtime", "connector")))
        recovered = gateway.command("manager", "polling-status", "polling_status")
        assert recovered["revision"] == 1 and recovered["epoch"] == reset_result["polling_epoch"], recovered
        gateway.control({"action": "maintenance", "enabled": False})
        if network_ready:
            network = network_ready(gateway, info)
        active(1)
        stable = 1
        power("factory_reset")
        first_reset_epoch = reset_result["polling_epoch"]
        candidate.write_text(json.dumps(info["logical"] | {"poll_interval_ms": 350}))
        if provision_script is not None:
            candidate.chmod(0o644)
        commissioned = gateway.command("manager", "save-polling " + json.dumps({"path": str(candidate), "expected_revision": 1}), "polling_saved")
        assert commissioned["saved"] and commissioned["revision"] == 2
        if network:
            network.close()
        gateway.control({"action": "maintenance", "enabled": True, "services": ["runtime", "connector"]})
        gateway.wait(lambda state: gateway.maintenance() and gateway.maintenance()["phase"] == "quiesced")
        manager_before = gateway.snapshot()["manager"]["pid"]
        os.kill(manager_before, signal.SIGKILL)
        gateway.wait(lambda state: state["manager"]["ready"] and state["manager"]["pid"] != manager_before)
        assert gateway.maintenance()["phase"] == "quiesced", "previous reset confirmed a new maintenance token"
        reset_result = gateway.command("manager", "factory-reset", "factory_reset")
        assert reset_result["outcome"] == "completed" and reset_result["polling_revision"] == 1, reset_result
        assert reset_result["polling_epoch"] != first_reset_epoch
        gateway.wait(lambda state: gateway.maintenance()["phase"] == "completed")
        gateway.control({"action": "maintenance", "enabled": False})
        if network_ready:
            network = network_ready(gateway, info)
        active(1)
        power("factory_reset_again")
        assert all(path.read_bytes() == value for path, value in protected_bytes.items())
        if info.get("initial_time_policy"):
            policy = gateway.command("manager", "time-policy-status", "time_policy_status")
            assert policy["phase"] == "ready" and all(policy[key] == value for key, value in info["initial_time_policy"].items()), policy
    update_result = None
    if update_lab is not None:
        if reboot and network_ready is not None:
            # The WAN/LAN fault callback deliberately stopped its agent after
            # lan_restored. Restore an owned LAN before this additional phase;
            # do not verify a Connector PID from before the network gate closed.
            gateway.wait(lambda state: state["connector"]["pid"] is None, timeout=12)
            network = network_ready(gateway, info)
            active(stable)
            gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=12)
        from gateway_update import exercise_update
        update_result = exercise_update(gateway, info, update_lab, supervisor_script, reboot)
    final = gateway.snapshot()
    record_archive("final")
    if provision_script is not None:
        info["provisioning_check"] = verify(info, final)
    epoch = gateway.command("manager", "polling-status", "polling_status")["epoch"]
    if network and ((reset and not reboot) or update_lab is not None):
        network.close()
    child.send_signal(signal.SIGTERM)
    assert child.wait(timeout=12) == 0
    for service in final.values():
        assert not Path(f"/proc/{service['pid']}").exists(), service
    return {"initial_revision": initial, "revision": stable, "initial_epoch": initial_epoch, "epoch": epoch,
            "injected_connector_restarts": info["injected_connector_restarts"],
            "lan_gate_closed": info.get("lan_gate_closed", False),
            "factory_reset": reset_result, "services": final, "reboot": reboot,
            "provisioning": info.get("provisioning_check"),
            "network_identity_verified": info.get("network_identity_verified", False),
            "health_faults": info.get("health_faults"), "health_observations": info.get("health_observations"),
            "time_faults": info.get("time_faults"), "initial_time_epoch": info.get("initial_time_epoch"),
            "time_policy": info.get("initial_time_policy"),
            "ota_health_observations": info.get("ota_health_observations"),
            "ota_confirmation": update_result,
            "archive_lineage": archive_lineage,
            "telemetry_kw": 2.5, "manager_reopened": True, "runtime_restarted": True}


if __name__ == "__main__":
    optional_field = '--optional-field-offline' in sys.argv
    if optional_field:
        sys.argv.remove('--optional-field-offline')
    update_lab = None
    if "--update" in sys.argv:
        index = sys.argv.index("--update")
        update_lab = sys.argv[index + 1]
        del sys.argv[index:index + 2]
    ota_health_probe = None
    if "--ota-health" in sys.argv:
        index = sys.argv.index("--ota-health")
        ota_health_probe = sys.argv[index + 1]
        del sys.argv[index:index + 2]
    time_service = sys.argv[-1] == "--time"
    if time_service:
        sys.argv.pop()
    health = sys.argv[-1] == "--health"
    if health:
        sys.argv.pop()
    provision = sys.argv[-1] == "--provision"
    if provision:
        sys.argv.pop()
        if os.geteuid() != 0:
            sys.exit(77)
    reset = sys.argv[-1] == "--reset"
    if reset:
        sys.argv.pop()
    supervisor = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"
    with tempfile.TemporaryDirectory(prefix="sbk-gateway-boot-", dir="/tmp" if provision else None) as directory:
        root = Path(directory)
        *binaries, hardware = sys.argv[1:]
        profiles = None
        if provision:
            from gateway_permissions import stage_native_inputs
            extra = [path for path in (ota_health_probe, update_lab) if path is not None]
            staged, hardware, profiles = stage_native_inputs(root, binaries + extra, hardware, fixture_profiles())
            binaries, extra = staged[:len(binaries)], iter(staged[len(binaries):])
            if ota_health_probe is not None:
                ota_health_probe = next(extra)
            if update_lab is not None:
                update_lab = next(extra)
        if optional_field:
            if not (reset and provision and health) or (ota_health_probe or update_lab or time_service):
                raise ValueError('optional field outage requires its own provisioned native LAB')
            from gateway_ota_trial_faults import optional_field_outage
            from gateway_persistence_test import stop

            def check_field(info, start):
                gateway, _ = launch(info, start, supervisor, reset=True, health_reporting=True,
                                    provision_script=supervisor.with_name('sbk-edge-provision.py'))
                try:
                    return optional_field_outage(gateway, info, binaries[-1])
                finally:
                    stop(gateway)

            print(json.dumps(exercise(*binaries, hardware, root, profiles_override=profiles, bootstrap=check_field)))
            sys.exit(0)
        print(json.dumps(exercise(*binaries, hardware, root, profiles_override=profiles, bootstrap=lambda info, start: boot(info, start, supervisor, reset=reset,
            provision_script=supervisor.with_name("sbk-edge-provision.py") if provision else None, health_reporting=health, time_service=time_service,
            ota_health_probe=ota_health_probe, update_lab=update_lab))))
