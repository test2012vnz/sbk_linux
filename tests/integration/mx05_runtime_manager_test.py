"""Native MX05 acceptance. Runtime alone reads the simulated SG33CX over RTU."""

from contextlib import ExitStack
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

from runtime_polling_test import cleanup, command, event


def write(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")
    return path


def status(manager):
    return command(manager, "mx05-status", "mx05_status")


def observe(manager, predicate, label, timeout=10):
    deadline = time.monotonic() + timeout
    while True:
        row = status(manager)
        if predicate(row):
            return row
        assert time.monotonic() < deadline, (label, row)
        time.sleep(0.06)


def level(row, kw):
    item = row["reading"]
    return item and item["quality"] == "good" and abs(item["production_kw"] - kw) < 0.001


def retain(manager, predicate, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        row = status(manager)
        assert predicate(row), row
        time.sleep(0.08)


def ack(manager, token, outcome, **changes):
    result = command(manager, "mx05-ack " + json.dumps(token | changes), "mx05_ack")
    assert result["result"] == outcome, result


def maintenance(manager, enabled):
    result = command(manager, "mx05-maintenance " + json.dumps({"enabled": enabled, "budget_ms": 500}), "mx05_maintenance")
    assert result["result"] == "accepted", result


def proof(scenario, **facts):
    print(json.dumps({"scenario": scenario, **facts}, sort_keys=True), flush=True)


def prepare_lab(manager_binary, runtime_binary, key_binary, rtu_binary, hardware, root, children,
                web_actors=None, alarm_storage=None):
    def child(*args):
        process = subprocess.Popen([str(arg) for arg in args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, bufsize=0)
        children.callback(cleanup, process)
        return process

    source = Path(__file__).resolve().parents[2]
    meter = source / "configs/device-profiles/schneider-pm5300-v1.json"
    inverter = source / "configs/device-profiles/sungrow-sg33cx-v1.json"
    directories = {name: root / name for name in ("fixtures", "manager-rpc", "manager-keys", "store", "polling-store",
                                                  "runtime-rpc", "runtime-keys", "alarm-keys")}
    for directory in directories.values():
        directory.mkdir(mode=0o700)
    fixtures, runtime_keys, alarm_keys = (directories[name] for name in ("fixtures", "runtime-keys", "alarm-keys"))
    shutil.copyfile(hardware, fixtures / "lab-2eth.hardware.json")
    shutil.copyfile(source / "tests/fixtures/config/site/site.json", fixtures / "site.json")
    inventory = json.loads(Path(hardware).read_text(encoding="utf-8"))["ethernet_ports"]
    network = write(fixtures / "network-2eth.json", {"schema_version": 1, "ethernet": [
        {"port_id": inventory[0]["id"], "role": "wan", "ipv4": {"mode": "dhcp"}},
        {"port_id": inventory[1]["id"], "role": "lan",
         "ipv4": {"mode": "static", "address": "198.51.100.2", "prefix_length": 24}}]})
    for exe, action, folder in ((manager_binary, "keys", directories["manager-keys"]),
                                 (manager_binary, "runtime-key", directories["manager-keys"]),
                                 (key_binary, "keys", runtime_keys), (key_binary, "telemetry-key", runtime_keys),
                                 (key_binary, "telemetry-key", alarm_keys)):
        subprocess.run([exe, action, str(folder)], check=True, timeout=5, stdout=subprocess.DEVNULL)
    shutil.copy(alarm_keys / "connector.public", runtime_keys / "mx05-alarm.public")
    if web_actors is not None:
        subprocess.run([manager_binary, "mx05-web-key", str(directories["manager-keys"])], check=True, timeout=5)
    peer = child(rtu_binary, "serve-alarm-simulators", hardware, meter, inverter)
    binding = write(root / "bindings.json", {"schema_version": 1, "rs485": event(peer, "rtu_simulators_ready")["bindings"]})

    def power(watts):
        row = command(peer, f"pv-load {watts}", "simulator_changed")
        assert row["pv_w"] == watts, row

    profile = {"id": "sungrow.string-inverter", "revision": 1}
    catalog = write(root / "catalog.json", {"schema_version": 1, "profiles": [profile | {"path": str(inverter)}]})
    factory = write(root / "factory.json", {"schema_version": 1, "poll_interval_ms": 200, "max_age_ms": 1000,
        "max_skew_ms": 500, "tcp_endpoints": [], "devices": [{"id": 102, "role": "pv", "profile": profile,
        "transport": "rtu", "endpoint": "rs485_2", "unit": 1, "power_point": "ac.active_power.total", "inverted": False}]})
    manager_settings = {"schema_version": 1, "endpoint": str(directories["manager-rpc"]),
        "keys": str(directories["manager-keys"]), "store": str(directories["store"]), "network": str(network),
        "fixtures": str(fixtures), "polling_store": str(directories["polling-store"]), "catalog": str(catalog),
        "polling_factory": str(factory)}
    runtime_settings = write(root / "runtime.json", {"schema_version": 1, "hardware": hardware,
        "catalog": str(catalog), "bindings": str(binding), "runtime_endpoint": str(directories["runtime-rpc"]),
        "runtime_keys": str(runtime_keys), "manager_endpoint": str(directories["manager-rpc"]),
        "manager_keys": str(directories["manager-keys"]), "mx05_telemetry_peer": True})

    def start_manager(keys=alarm_keys, principal="connector", actor=12):
        options = {} if keys is None else {"mx05": {"endpoint_directory": str(directories["runtime-rpc"]),
            "secret_key_file": str(keys / f"{principal}.secret"), "public_key_file": str(keys / f"{principal}.public"),
            "server_key_file": str(runtime_keys / "server.public"), "actor": actor}}
        if keys is not None and web_actors is not None:
            options["mx05"]["web_actors"] = web_actors
        if keys is not None and alarm_storage is not None:
            options["mx05"].update(alarm_storage)
        manager = child(manager_binary, "run-config", write(root / "manager.json", manager_settings | options))
        event(manager, "listening")
        return manager

    def start_runtime():
        runtime = child(runtime_binary, runtime_settings)
        event(runtime, "runtime_service_ready")
        return runtime

    def stop_manager(instance):
        instance.stdin.write(b"quit\n")
        assert instance.wait(timeout=5) == 0

    return directories, peer, power, start_manager, start_runtime, stop_manager


def exercise(manager_binary, runtime_binary, key_binary, rtu_binary, hardware, root, children):
    directories, peer, power, start_manager, start_runtime, stop_manager = prepare_lab(
        manager_binary, runtime_binary, key_binary, rtu_binary, hardware, root, children)
    runtime_keys = directories["runtime-keys"]

    power(65000)
    manager, runtime = start_manager(), start_runtime()
    normal = observe(manager, lambda row: level(row, 65), "normal 65 kW")
    assert normal["active"] is None and normal["raised"] == 0
    power(80000)
    candidate = observe(manager, lambda row: level(row, 80), "high before raise")
    assert candidate["active"] is None
    command(peer, "pv-invalid", "simulator_changed")
    observe(manager, lambda row: not row["reading"], "sentinel invalidates candidate")
    retain(manager, lambda row: row["raised"] == 0 and not row["reading"], 1.15)
    command(peer, "pv-restore", "simulator_changed")
    recovered = observe(manager, lambda row: level(row, 80), "fresh high after sentinel")
    assert recovered["active"] is None
    raised = observe(manager, lambda row: row["raised"] == 1, "raise after restored delay")
    assert raised["reading"]["newest_mono_ms"] - recovered["reading"]["newest_mono_ms"] >= 900
    occurrence = raised["active"]
    token = {"manager_epoch": raised["manager_epoch"], "rule_id": occurrence["rule_id"],
             "occurrence_id": occurrence["id"], "budget_ms": 500}
    ack(manager, token, "occurrence_not_active", occurrence_id=occurrence["id"] + 200)
    ack(manager, token, "invalid", actor=44)
    ack(manager, token, "deadline_expired", budget_ms=0)
    ack(manager, token, "accepted")
    acknowledged = status(manager)["active"]
    ack(manager, token, "already_acknowledged")
    assert acknowledged["ack"]["actor"] == 12 and status(manager)["active"] == acknowledged
    power(72000)
    observe(manager, lambda row: level(row, 72), "hysteresis band")
    retain(manager, lambda row: row["active"] == acknowledged and row["cleared"] == 0, 2.1)
    maintenance(manager, True)
    power(65000)
    observe(manager, lambda row: level(row, 65), "low during maintenance")
    retain(manager, lambda row: row["maintenance"] and row["active"] == acknowledged, 2.1)
    assert command(manager, "polling-status", "polling_status")["revision"] == 1
    maintenance(manager, False)
    runtime.terminate()
    runtime_exit = runtime.wait(timeout=5)
    assert runtime_exit == 0
    lost = observe(manager, lambda row: not row["reading"], "Runtime unavailable after stop")
    assert lost["active"] == acknowledged and lost["acknowledged"] == 1
    runtime = start_runtime()
    received = observe(manager, lambda row: level(row, 65), "Runtime reconnect")
    assert received["reading"]["runtime_epoch"] != normal["reading"]["runtime_epoch"] and received["active"] == acknowledged
    cleared = observe(manager, lambda row: row["cleared"] == 1, "clear after new Runtime samples")
    assert cleared["active"] is None and cleared["last_event"]["occurrence"] == acknowledged
    assert cleared["reading"]["newest_mono_ms"] - received["reading"]["newest_mono_ms"] >= 1800
    proof("raise_ack_hysteresis_sentinel_maintenance_runtime_restart_clear", normal=normal, raised=raised,
          acknowledged=acknowledged, unavailable=lost, reconnected=received, cleared=cleared, runtime_exit=runtime_exit)

    power(80000)
    second = observe(manager, lambda row: row["raised"] == 2, "second occurrence")
    assert second["active"]["id"] != occurrence["id"]
    old = token | {"occurrence_id": second["active"]["id"]}
    ack(manager, old, "accepted")
    stop_manager(manager)
    manager = start_manager()
    empty = status(manager)
    assert empty["manager_epoch"] != second["manager_epoch"] and not empty["active"] and not empty["raised"]
    fresh_raise = observe(manager, lambda row: row["raised"] == 1, "rebuild alarm from live Runtime after Manager restart")
    assert fresh_raise["active"]["id"] == occurrence["id"] and fresh_raise["active"]["ack"] is None
    assert fresh_raise["reading"]["runtime_epoch"] == received["reading"]["runtime_epoch"]
    ack(manager, token, "stale_manager")
    assert status(manager)["acknowledged"] == 0
    proof("manager_restart_while_runtime_live_old_token_rejected", old=second, empty=empty, raised=fresh_raise,
          manager_exit=0, old_token="stale_manager")
    stop_manager(manager)

    for principal in ("allowed", "unknown"):
        manager = start_manager(runtime_keys, principal)
        retain(manager, lambda row: row["running"] and not row["reading"] and not row["active"], 1.25)
        assert command(manager, "polling-status", "polling_status")["revision"] == 1
        stop_manager(manager)
    manager = start_manager(None)
    assert command(manager, "polling-status", "polling_status")["revision"] == 1
    stop_manager(manager)
    runtime.terminate()
    assert runtime.wait(timeout=5) == 0
    command(peer, "quit", "rtu_simulators_stopped")
    assert peer.wait(timeout=5) == 0
    proof("telemetry_principal_policy_opt_in_off_teardown", status_only="denied", unknown_key="denied",
          configured_without_mx05="polling_revision_1", runtime_exit=0, manager_exit=0, simulator_exit=0)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="mx05-native-") as temporary, ExitStack() as children:
        exercise(*sys.argv[1:], Path(temporary), children)
