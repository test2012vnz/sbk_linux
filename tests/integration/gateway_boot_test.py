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
import sys
import tempfile
import time

from manager_polling_test import exercise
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

    def command(self, service, line, event):
        self.events.clear()
        self.send(service, line)
        deadline = time.monotonic() + 8
        while True:
            self.drain()
            for item in self.events:
                if item.get("service") == service and item.get("data", {}).get("event") == event:
                    return item["data"]
            assert time.monotonic() < deadline, (service, line, self.snapshot(), list(self.events)[-20:])


def boot(info, start, supervisor_script, network_ready=None, observe=None, reboot=False, reset=False):
    root = info["root"]
    info["injected_connector_restarts"] = 0
    manager_file, state_file, deployment = (root / name for name in ("manager.json", "services-status.json", "services.json"))
    maintenance_file = root / "maintenance.json"
    manager_settings = dict(info["manager_settings"])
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
    deployment.write_text(json.dumps(deployment_config))
    state_file.unlink(missing_ok=True)
    child = start(sys.executable, "-B", supervisor_script, deployment)
    gateway = Gateway(child, state_file)
    gateway.wait(lambda state: state.get("manager", {}).get("ready"))
    network = network_ready(gateway, info) if network_ready else None

    def active(revision, recoveries=0, applied=1):
        return gateway.wait(lambda state: state.get("runtime", {}).get("status", {}).get("active_revision") == revision
            and state["runtime"]["status"]["recoveries"] >= recoveries and state["runtime"]["status"]["applied"] >= applied
            and state.get("connector", {}).get("ready"))

    def power(phase):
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
    initial_epoch = gateway.command("manager", "polling-status", "polling_status")["epoch"]
    assert gateway.snapshot()["connector"]["restarts"] == 0
    power("boot_live")
    if reset and reboot:
        power("reset_persisted")
    if not reboot:
        candidate = root / "candidate.json"

        def save(document, expected):
            candidate.write_text(json.dumps(document))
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
    before = gateway.snapshot()
    os.kill(before["runtime"]["pid"], signal.SIGKILL)
    gateway.wait(lambda state: state.get("runtime", {}).get("pid") not in (None, before["runtime"]["pid"]))
    active(stable)
    power("runtime_restarted")
    if network:
        network(gateway, power)
    protected = [path for name in ("manager-keys", "runtime-keys") for path in info["paths"][name].iterdir() if path.is_file()]
    protected_bytes = {path: path.read_bytes() for path in protected}
    reset_result = None
    if reset and not reboot:
        assert gateway.command("manager", "factory-reset", "factory_reset")["outcome"] == "denied"
        before_reset = gateway.command("manager", "polling-status", "polling_status")
        gateway.control({"action": "maintenance", "enabled": True, "services": ["runtime", "connector"]})
        gateway.wait(lambda state: gateway.maintenance() and gateway.maintenance()["phase"] == "quiesced"
            and all(state[name]["pid"] is None and state[name]["paused"] for name in ("runtime", "connector")))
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
    final = gateway.snapshot()
    epoch = gateway.command("manager", "polling-status", "polling_status")["epoch"]
    if network and reset and not reboot:
        network.close()
    child.send_signal(signal.SIGTERM)
    assert child.wait(timeout=12) == 0
    for service in final.values():
        assert not Path(f"/proc/{service['pid']}").exists(), service
    return {"initial_revision": initial, "revision": stable, "initial_epoch": initial_epoch, "epoch": epoch,
            "injected_connector_restarts": info["injected_connector_restarts"],
            "lan_gate_closed": info.get("lan_gate_closed", False),
            "factory_reset": reset_result, "services": final, "reboot": reboot,
            "telemetry_kw": 2.5, "manager_reopened": True, "runtime_restarted": True}


if __name__ == "__main__":
    reset = sys.argv[-1] == "--reset"
    if reset:
        sys.argv.pop()
    supervisor = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"
    with tempfile.TemporaryDirectory(prefix="sbk-gateway-boot-") as directory:
        print(json.dumps(exercise(*sys.argv[1:], Path(directory), bootstrap=lambda info, start: boot(info, start, supervisor, reset=reset))))
