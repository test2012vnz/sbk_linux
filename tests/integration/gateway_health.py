"""Shared fault scenarios; health must fail while the process still exists."""
import json
import os
import signal
import socket
import struct
from nb03_iec104_master import Peer


def exercise_health(gateway, info):
    gateway.wait(lambda state: gateway.health().get("trial_candidate"), timeout=12)
    before = gateway.snapshot()
    manager = before["manager"]["pid"]
    os.kill(manager, signal.SIGSTOP)
    try:
        gateway.wait(lambda state: state["manager"]["health"]["state"] == "unavailable" and
                     state["runtime"]["health"]["checks"].get("manager_connected") is False and
                     not gateway.health()["trial_candidate"], timeout=9)
        assert all(gateway.snapshot()[name]["pid"] == item["pid"] for name, item in before.items())
        if info.get("ota_health_probe"):
            from gateway_ota_health import probe_health
            probe_health(gateway, info, "manager_stalled", False)
    finally:
        os.kill(manager, signal.SIGCONT)
    gateway.wait(lambda state: gateway.health().get("state") == "healthy", timeout=12)
    assert not gateway.health()["trial_candidate"], "healthy proof reused time from before stall"
    gateway.wait(lambda state: gateway.health().get("trial_candidate"), timeout=5)
    runtime = gateway.snapshot()["runtime"]["pid"]
    os.kill(runtime, signal.SIGSTOP)
    try:
        gateway.wait(lambda state: state["runtime"]["health"]["state"] == "unavailable" and
                     state["connector"]["health"]["checks"].get("telemetry_good") is False and
                     not gateway.health()["trial_candidate"], timeout=9)
        address = json.loads(info["connector_settings"].read_text())["iec104"]["address"]
        with socket.create_connection((address, info["port"]), timeout=2) as connection:
            peer = Peer(connection); peer.set_started(True); peer.gi(4660)
            value = struct.unpack_from("<fB", peer.asdu(20, 13), 9)
            assert value[1] & 128, value
        if info.get("ota_health_probe"):
            from gateway_ota_health import probe_health
            probe_health(gateway, info, "runtime_stalled", False)
    finally:
        os.kill(runtime, signal.SIGKILL)
    gateway.wait(lambda state: state["runtime"]["pid"] not in (None, runtime) and gateway.health().get("trial_candidate"), timeout=15)
    return {"manager_stalled_without_restart": True, "old_healthy_window_rejected": True,
            "runtime_stall_invalid_quality": True, "runtime_restarted_healthy": True}
