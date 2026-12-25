"""MX06 CP2 live LAB: Runtime SG33CX PTY polling -> opt-in PV peer deviation analytics."""

from contextlib import ExitStack
import json
import math
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import time


def read_event(child, expected, timeout=6.0):
    assert select.select([child.stdout], [], [], timeout)[0], (expected, child.poll())
    line = child.stdout.readline()
    assert line, (expected, child.poll(), child.stderr.read() if child.poll() is not None else b"")
    value = json.loads(line)
    assert value["event"] == expected, value
    return value


def send_cmd(child, text, expected, timeout=6.0):
    child.stdin.write(text.encode() + b"\n")
    return read_event(child, expected, timeout=timeout)


def cleanup(child):
    if child.poll() is None:
        child.kill()
    child.communicate(timeout=4)


def by_id(report):
    return {row["device_id"]: row for row in report["assessments"]}


def wait_eval(runtime, predicate, timeout=6.0):
    deadline = time.monotonic() + timeout
    last = None
    while True:
        last = send_cmd(runtime, "pv-analytics-eval", "pv_analytics")
        if predicate(last):
            return last
        assert time.monotonic() < deadline, last
        time.sleep(0.08)


def exercise(runtime_binary, rtu_binary, hardware, sg33cx_profile, root):
    with ExitStack() as stack:
        def start(*args):
            proc = subprocess.Popen([str(a) for a in args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, bufsize=0)
            stack.callback(cleanup, proc)
            return proc

        rtu = start(rtu_binary, "serve-fleet", hardware)
        bindings = read_event(rtu, "rtu_simulators_ready")["bindings"]
        assert len(bindings) == 1, bindings

        # 5 SG33CX Unit IDs: A(10kWp->8kW), B(20->16), C(40->32), D(20->16), E(group_b 20->16)
        initial_watts = {1: 8000, 2: 16000, 3: 32000, 4: 16000, 5: 16000}
        for unit, watts in initial_watts.items():
            send_cmd(rtu, "unit-power " + json.dumps({"unit": unit, "watts": watts}), "simulator_changed")

        keys, rpc = root / "keys", root / "rpc"
        keys.mkdir(mode=0o700)
        rpc.mkdir(mode=0o700)
        for action in ("keys", "telemetry-key"):
            subprocess.run([runtime_binary, action, str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)

        polling_cfg = {
            "schema_version": 1,
            "site_revision": 3,
            "poll_interval_ms": 150,
            "max_age_ms": 1000,
            "max_skew_ms": 500,
            "rs485": bindings,
            "tcp_endpoints": [],
            "devices": [
                {"id": 100 + u, "role": "pv", "profile": str(sg33cx_profile), "transport": "rtu",
                 "endpoint": bindings[0]["port_id"], "unit": u, "power_point": "ac.active_power.total",
                 "inverted": False}
                for u in (1, 2, 3, 4, 5)
            ],
        }
        polling_path = root / "polling.json"
        polling_path.write_text(json.dumps(polling_cfg))

        meta_cfg = {
            "schema_version": 1,
            "min_peers": 3,
            "min_reference_ratio_kw_per_kwp": 0.20,
            "relative_deviation_threshold": 0.20,
            "devices": [
                {"device_id": 101, "group_id": "array_a", "installed_dc_kwp": 10.0},
                {"device_id": 102, "group_id": "array_a", "installed_dc_kwp": 20.0},
                {"device_id": 103, "group_id": "array_a", "installed_dc_kwp": 40.0},
                {"device_id": 104, "group_id": "array_a", "installed_dc_kwp": 20.0},
                {"device_id": 105, "group_id": "array_b", "installed_dc_kwp": 20.0},
            ],
        }
        meta_path = root / "mx06-meta.json"
        meta_path.write_text(json.dumps(meta_cfg))

        def start_runtime():
            child = start(runtime_binary, "serve-256mib-polling", rpc, keys, hardware)
            read_event(child, "listening")
            assert send_cmd(child, "start", "runtime_started")["started"]
            assert send_cmd(child, "polling-start " + str(polling_path), "polling_started")["started"]
            loaded = send_cmd(child, "pv-analytics-load " + str(meta_path), "pv_analytics_loaded")
            assert loaded["loaded"] and loaded["devices"] == 5, loaded
            return child

        def set_all_normal(child, ttl_ms=10000):
            for dev_id in (101, 102, 103, 104, 105):
                res = send_cmd(child, "pv-suppression " + json.dumps(
                    {"device_id": dev_id, "state": "normal", "ttl_ms": ttl_ms}), "pv_suppression_set")
                assert res["updated"], res

        runtime = start_runtime()

        # Phase 1: Without suppression fixture, fail closed to suppression_unavailable once snapshots exist.
        no_supp = wait_eval(runtime, lambda r: all(
            row["sequence"] > 0 and row["status"] == "unavailable" and row["reason"] == "suppression_unavailable"
            for row in r["assessments"]))
        assert no_supp["error"] is None and no_supp["config_revision"] == 3, no_supp
        first_epoch = no_supp["runtime_epoch"]
        assert isinstance(first_epoch, str) and len(first_epoch) == 32, first_epoch

        # Phase 2: Healthy normalized baseline (all 0.80 kW/kWp; E isolated in array_b).
        set_all_normal(runtime)
        healthy = wait_eval(runtime, lambda r: all(
            by_id(r)[i]["status"] == "within_threshold" for i in (101, 102, 103, 104)))
        rows = by_id(healthy)
        for i, kw in ((101, 8.0), (102, 16.0), (103, 32.0), (104, 16.0)):
            assert math.isclose(rows[i]["active_power_kw"], kw, abs_tol=1e-6), rows[i]
            assert math.isclose(rows[i]["ratio"], 0.80, abs_tol=1e-6), rows[i]
            assert math.isclose(rows[i]["reference"], 0.80, abs_tol=1e-6), rows[i]
            assert rows[i]["valid_peer_count"] == 3, rows[i]
        assert rows[105]["status"] == "unavailable" and rows[105]["reason"] == "insufficient_peers"
        assert rows[105]["valid_peer_count"] == 0

        # Phase 3: Unit 4 drops 16 kW -> 10 kW (ratio 0.50, -37.5% vs 0.80 reference).
        send_cmd(rtu, "unit-power " + json.dumps({"unit": 4, "watts": 10000}), "simulator_changed")
        dev_rep = wait_eval(runtime, lambda r: by_id(r)[104]["status"] == "deviation")
        rows = by_id(dev_rep)
        assert rows[104]["reason"] == "below_peer_median", rows[104]
        assert math.isclose(rows[104]["active_power_kw"], 10.0, abs_tol=1e-6), rows[104]
        assert math.isclose(rows[104]["ratio"], 0.50, abs_tol=1e-6), rows[104]
        assert math.isclose(rows[104]["reference"], 0.80, abs_tol=1e-6), rows[104]
        assert math.isclose(rows[104]["relative_deviation"], -0.375, abs_tol=1e-6), rows[104]
        for i in (101, 102, 103):
            assert rows[i]["status"] == "within_threshold", rows[i]

        # Phase 4: Curtailment fixture ON for Unit 4 -> excluded from both scoring and peer set.
        assert send_cmd(runtime, "pv-suppression " + json.dumps(
            {"device_id": 104, "state": "curtailed", "ttl_ms": 10000}), "pv_suppression_set")["updated"]
        curt_rep = wait_eval(runtime, lambda r: by_id(r)[104]["status"] == "excluded")
        rows = by_id(curt_rep)
        assert rows[104]["reason"] == "curtailed", rows[104]
        for i in (101, 102, 103):
            assert rows[i]["status"] == "unavailable" and rows[i]["reason"] == "insufficient_peers", rows[i]
            assert rows[i]["valid_peer_count"] == 2, rows[i]

        # Phase 5: Curtailment OFF + sentinel invalid register on Unit 4 -> invalid_power_sample.
        assert send_cmd(runtime, "pv-suppression " + json.dumps(
            {"device_id": 104, "state": "normal", "ttl_ms": 10000}), "pv_suppression_set")["updated"]
        send_cmd(rtu, "unit-invalid " + json.dumps({"unit": 4, "invalid": True}), "simulator_changed")
        inv_rep = wait_eval(runtime, lambda r: by_id(r)[104]["reason"] == "invalid_power_sample")
        rows = by_id(inv_rep)
        assert rows[104]["status"] == "unavailable" and rows[104]["active_power_kw"] is None, rows[104]

        # Phase 6: Modbus exception on Unit 4 -> unavailable; peers continue polling.
        send_cmd(rtu, "unit-invalid " + json.dumps({"unit": 4, "invalid": False}), "simulator_changed")
        send_cmd(rtu, "unit-exception " + json.dumps({"unit": 4, "exception": True}), "simulator_changed")
        exc_rep = wait_eval(runtime, lambda r: by_id(r)[104]["reason"] == "invalid_power_sample")
        assert by_id(exc_rep)[101]["active_power_kw"] == 8.0, exc_rep

        # Phase 7: Restore Unit 4 to 16 kW -> back to within_threshold.
        send_cmd(rtu, "unit-power " + json.dumps({"unit": 4, "watts": 16000}), "simulator_changed")
        restored = wait_eval(runtime, lambda r: by_id(r)[104]["status"] == "within_threshold")
        assert math.isclose(by_id(restored)[104]["relative_deviation"], 0.0, abs_tol=1e-6), restored

        # Phase 8: Restart Runtime -> new epoch, starts unavailable without suppression/fresh samples, then recovers.
        old_pid = runtime.pid
        runtime.kill()
        assert runtime.wait(timeout=4) == -signal.SIGKILL
        runtime = start_runtime()
        post_restart_unavail = send_cmd(runtime, "pv-analytics-eval", "pv_analytics")
        second_epoch = post_restart_unavail["runtime_epoch"]
        assert isinstance(second_epoch, str) and len(second_epoch) == 32 and second_epoch != first_epoch, (
            first_epoch, second_epoch)
        assert all(row["status"] == "unavailable" for row in post_restart_unavail["assessments"]), post_restart_unavail

        set_all_normal(runtime)
        recovered = wait_eval(runtime, lambda r: all(
            by_id(r)[i]["status"] == "within_threshold" for i in (101, 102, 103, 104)))

        send_cmd(runtime, "quit", "stopped")
        assert runtime.wait(timeout=4) == 0
        fleet_stats = send_cmd(rtu, "stats", "fleet_simulator_stats")
        send_cmd(rtu, "quit", "rtu_simulators_stopped")
        assert rtu.wait(timeout=4) == 0
        return {
            "devices": 5,
            "first_epoch": first_epoch,
            "second_epoch": second_epoch,
            "old_runtime_pid": old_pid,
            "new_runtime_pid": runtime.pid,
            "phases": {
                "no_suppression_fail_closed": True,
                "healthy_normalized_ratio": 0.80,
                "deviation_unit4_relative": by_id(dev_rep)[104]["relative_deviation"],
                "curtailed_excluded_peer_count": by_id(curt_rep)[101]["valid_peer_count"],
                "sentinel_invalid_rejected": True,
                "exception_isolated": True,
                "restored_within_threshold": True,
                "restart_epoch_changed_and_recovered": True,
            },
            "telemetry_replies_bus0": fleet_stats["ports"][0]["telemetry_replies"][:5],
        }


if __name__ == "__main__":
    source = Path(__file__).resolve().parents[2]
    sg33cx = source / "configs/device-profiles/sungrow-sg33cx-v1.json"
    with tempfile.TemporaryDirectory(prefix="sbk-mx06-") as directory:
        print(json.dumps(exercise(sys.argv[1], sys.argv[2], sys.argv[3], sg33cx, Path(directory))))
