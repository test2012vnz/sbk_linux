"""Virtual clock faults shared by native and QEMU; never changes a kernel clock."""
import json
import subprocess
import time
import uuid


def managed_time_settings(store, seed, device_id):
    """Initial lab enrollment from trusted factory identity, not OTA authority."""
    identity = uuid.UUID(hex=device_id)
    if not identity.int or identity.hex != device_id:
        raise ValueError("invalid factory identity for time-policy provisioning")
    def identifier(label):
        return uuid.uuid5(identity, "sbk-edge.time-policy.v1." + label).hex
    return {"schema_version": 1, "root": str(store), "store_id": identifier("store"), "config_epoch": identifier("initial-epoch"),
        "bootstrap": {"seed_file": str(seed), "operation_id": identifier("enroll-operation"),
            "actor_id": identifier("provisioner"), "trace_id": identifier("enroll-trace")}}


def prepare_time(info, manager):
    keys = info["paths"]["manager-keys"]
    if not (keys / "time-reader.secret").exists():
        subprocess.run([info["manager"], "time-key", str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)
    policy = info["root"] / "time-policy.json"
    policy.write_text(json.dumps({"schema_version": 1, "backend": "fixture", "fixture_utc_ms": 1788393600000,
        "policy": {"source_max_age_ms": 1000, "holdover_ms": 2000, "stable_ms": 500, "trust_rtc": True, "rtc_boot_valid_ms": 2000}}))
    manager["time_policy"] = str(policy)
    connector = json.loads(info["connector_settings"].read_text())
    connector.pop("fixture_utc_ms", None)
    connector["time_ipc"] = {"endpoint_directory": str(info["paths"]["manager-rpc"]),
        "secret_key_file": str(keys / "time-reader.secret"), "public_key_file": str(keys / "time-reader.public"),
        "server_key_file": str(keys / "server.public")}
    info["connector_settings"].write_text(json.dumps(connector))
    info["time_service"] = True


def time_status(gateway):
    return gateway.command("manager", "time-status", "time_status")["status"]


def wait_time(gateway, predicate, timeout=8):
    deadline = time.monotonic() + timeout
    while True:
        view = time_status(gateway)
        if view and predicate(view):
            return view
        assert time.monotonic() < deadline, view
        gateway.drain(0.03)


def mode(gateway, value):
    assert gateway.command("manager", "time-fixture " + value, "time_fixture")["accepted"]


def exercise_time(gateway, info):
    gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=15)
    accepted = wait_time(gateway, lambda s: s["valid"] and s["state"] == 4)
    mode(gateway, "lost")
    wait_time(gateway, lambda s: s["state"] == 5 and s["valid"])
    wait_time(gateway, lambda s: not s["valid"] and s["state"] == 2)
    gateway.wait(lambda s: s["connector"]["health"]["checks"].get("time_ready") is False and not gateway.health()["trial_candidate"])
    if info.get("ota_health_probe"):
        from gateway_ota_health import probe_health
        probe_health(gateway, info, "holdover_expired", False)
    first = gateway.command("connector", '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
    end = time.monotonic() + 0.8
    while time.monotonic() < end:
        gateway.drain()
    second = gateway.command("connector", '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
    assert first["last_sequence"] == second["last_sequence"] and second["faults"] == 0, (first, second)
    mode(gateway, "sync")
    gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=15)
    for fault in ("jump", "suspend"):
        before = time_status(gateway)
        mode(gateway, fault)
        changed = wait_time(gateway, lambda s: s["generation"] > before["generation"])
        assert changed["epoch"] == accepted["epoch"]
        gateway.wait(lambda s: s["manager"]["health"]["scope"].get("time_generation", 0) > before["generation"])
        gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=15)
    mode(gateway, "invalid")
    wait_time(gateway, lambda s: s["state"] == 1 and not s["valid"])
    gateway.wait(lambda s: s["connector"]["health"]["checks"].get("time_ready") is False and not gateway.health()["trial_candidate"])
    mode(gateway, "rtc_bad")
    if info.get("ota_health_probe"):
        from gateway_ota_health import probe_health
        probe_health(gateway, info, "time_invalid", False)
    wait_time(gateway, lambda s: s["rtc_readable"] and not s["rtc_voltage_ok"] and not s["valid"])
    mode(gateway, "rtc")
    wait_time(gateway, lambda s: s["state"] == 6 and s["valid"])
    wait_time(gateway, lambda s: not s["valid"])
    mode(gateway, "sync")
    gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=15)
    return {"acquired_ntp": True, "bounded_holdover": True, "expired_stops_history": True,
            "jump_reacquired": True, "suspend_reacquired": True, "invalid_revokes_health": True,
            "rtc_voltage_required": True, "rtc_window_bounded": True, "clock_backend": "virtual_fixture"}
