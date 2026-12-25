"""Runtime owns polling clients. Simulators expose registers and never publish telemetry."""

from contextlib import ExitStack, closing
import copy
import json
from pathlib import Path
import select
import signal
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "qemu"))
from nb03_iec104_master import Peer


def event(child, expected):
    assert select.select([child.stdout], [], [], 5)[0], (expected, child.poll())
    line = child.stdout.readline()
    assert line, (expected, child.poll(), child.stderr.read() if child.poll() is not None else b"")
    value = json.loads(line)
    assert value["event"] == expected, value
    return value


def command(child, text, expected):
    child.stdin.write(text.encode() + b"\n")
    return event(child, expected)


def cleanup(child):
    if child.poll() is None:
        child.kill()
    child.communicate(timeout=4)


def exercise(runtime_binary, connector_binary, rtu_binary, tcp_binary, hardware, profiles, root,
             interface="lo", address="127.0.0.1", external=False, wan_loss=None, wan_restore=None):
    with ExitStack() as cleanups:
        def start(*args):
            process = subprocess.Popen([str(item) for item in args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, bufsize=0)
            cleanups.callback(cleanup, process)
            return process

        rtu = start(rtu_binary, "serve-simulators", hardware, profiles[0], profiles[1])
        bindings = event(rtu, "rtu_simulators_ready")["bindings"]
        tcp = start(tcp_binary, "serve-simulator")
        endpoint = event(tcp, "tcp_simulator_ready")["endpoint"]
        keys, rpc = root / "keys", root / "rpc"
        for path in (keys, rpc):
            path.mkdir(mode=0o700)
        for action in ("keys", "telemetry-key"):
            subprocess.run([runtime_binary, action, str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)
        polling_path = root / "polling.json"
        devices = [
            {"id": 101, "role": "pcc", "profile": str(profiles[0]), "transport": "rtu", "endpoint": "rs485_1",
             "unit": 1, "power_point": "ac.active_power.total", "inverted": False},
            {"id": 102, "role": "pv", "profile": str(profiles[1]), "transport": "rtu", "endpoint": "rs485_2",
             "unit": 1, "power_point": "ac.active_power.total", "inverted": False},
            {"id": 203, "role": "pcs", "profile": str(profiles[2]), "transport": "tcp", "endpoint": endpoint["id"],
             "unit": 1, "power_point": "battery.active_power", "inverted": False},
        ]
        config = {"schema_version": 1, "site_revision": 1, "poll_interval_ms": 200, "max_age_ms": 1000,
                  "max_skew_ms": 500, "rs485": bindings, "tcp_endpoints": [endpoint], "devices": devices}
        polling_path.write_text(json.dumps(config))

        def start_runtime(directory=rpc):
            child = start(runtime_binary, "serve-256mib-polling", directory, keys, hardware)
            event(child, "listening")
            assert command(child, "start", "runtime_started")["started"]
            return child

        runtime = start_runtime()
        bad_path = root / "bad-polling.json"
        invalid = copy.deepcopy(config)
        invalid["devices"].append(copy.deepcopy(devices[0]))
        invalid_documents = [json.dumps(invalid), json.dumps(config | {"schema_version": 2}),
                             json.dumps(config | {"devices": devices * 11}),
                             json.dumps(config | {"devices": [devices[0] | {"endpoint": "missing"}] + devices[1:]}),
                             '{"schema_version":1,' + json.dumps(config)[1:]]
        for document in invalid_documents:
            bad_path.write_text(document)
            assert not command(runtime, "polling-start " + str(bad_path), "polling_started")["started"]
        assert command(runtime, "polling-start " + str(polling_path), "polling_started")["started"]
        descriptors = []
        for path in Path(f"/proc/{runtime.pid}/fd").iterdir():
            try:
                descriptors.append(str(path.readlink()))
            except FileNotFoundError:
                pass
        assert all(descriptors.count(binding["path"]) == 1 for binding in bindings), descriptors
        command(runtime, "telemetry {}", "invalid_command")
        other_rpc = root / "other-rpc"
        other_rpc.mkdir(mode=0o700)
        other = start_runtime(other_rpc)
        assert not command(other, "polling-start " + str(polling_path), "polling_started")["started"], "second RTU owner accepted"
        command(other, "quit", "stopped")
        assert other.wait(timeout=4) == 0

        with socket.socket() as probe:
            probe.bind((address, 0))
            port = 2404 if external else probe.getsockname()[1]
        database = root / "archive.db"
        connector_config = {"schema_version": 1, "fixture_utc_ms": 1788393600000,
            "runtime_ipc": {"endpoint_directory": str(rpc), "secret_key_file": str(keys / "connector.secret"),
                            "public_key_file": str(keys / "connector.public"), "server_key_file": str(keys / "server.public")},
            "iec104": {"address": address, "lan_interface": interface, "port": port, "common_address": 4660,
                "profile": "evn.2026-v1", "utc_offset_minutes": 420, "period_ms": 100, "max_clients": 2,
                "archive": {"path": str(database), "identity": [1] + [0] * 15, "replay_address": "127.0.0.1",
                    "max_records": 256, "max_db_pages": 128, "retention_ms": 864000000,
                    "fixture_capture_ms": 100, "fixture_flush_ms": 50}}}
        connector_path = root / "connector.json"
        connector_path.write_text(json.dumps(connector_config))
        connector = start(connector_binary, connector_path, "--fixture-stdin")
        assert event(connector, "connector_ready")["archive_faults"] == 0

        def stats():
            return command(connector, '{"mode":"iec104_stats"}', "iec104_stats")

        def measurements():
            with socket.create_connection((address, port), timeout=2) as connection:
                peer = Peer(connection)
                peer.set_started(True)
                peer.gi(4660)
                data = peer.asdu(20, 13)
                return struct.unpack_from("<fB", data, 9), struct.unpack_from("<fB", data, 17)

        def wait_power(expected):
            deadline = time.monotonic() + 5
            while True:
                actual, _ = measurements()
                if actual == expected:
                    return
                assert time.monotonic() < deadline, (expected, actual)
                time.sleep(0.05)

        memory = []

        def phase(name):
            counters = {key: int(value.split()[0]) for line in Path("/proc/meminfo").read_text().splitlines()
                        for key, value in [line.split(":", 1)] if key in {"MemTotal", "MemAvailable", "SwapTotal"}}
            assert counters["MemAvailable"] * 4 >= counters["MemTotal"], counters
            if external:
                assert counters["SwapTotal"] == 0, counters
            pss = {}
            for key, child in (("runtime", runtime), ("connector", connector)):
                if child.poll() is None:
                    pss[key] = next(int(line.split()[1]) for line in Path(f"/proc/{child.pid}/smaps_rollup").read_text().splitlines()
                                    if line.startswith("Pss:"))
            memory.append({"phase": name, "available_kib": counters["MemAvailable"], "pss_kib": pss})
            if external:
                before = stats()["interrogations"]
                print("RUNTIME_POLL_PHASE " + name, flush=True)
                deadline = time.monotonic() + 5
                while True:
                    status = stats()
                    if status["interrogations"] > before and status["closed"] == status["opened"]:
                        break
                    assert time.monotonic() < deadline, (name, status)
                    time.sleep(0.05)

        wait_power((2.5, 0))
        deadline = time.monotonic() + 5
        while True:
            _, production = measurements()
            if production[1] == 0 and 27 <= production[0] <= 30:
                break
            assert time.monotonic() < deadline, production
            time.sleep(0.05)
        phase("live")
        if not external:
            # Three 325 ms replies cannot complete under the old 700 ms device deadline.
            assert command(rtu, "pcc-slow", "simulator_timing")["slow_replies"] == 0
            deadline = time.monotonic() + 6
            while command(rtu, "pcc-timing", "simulator_timing")["slow_replies"] < 6:
                assert time.monotonic() < deadline, "three-block RTU scans did not finish"
                time.sleep(0.05)
            wait_power((2.5, 0))
            phase("three_slow_blocks")
        command(rtu, "pcc-fault", "simulator_changed")
        wait_power((0, 0x80))
        phase("fault")
        command(rtu, "pcc-restore", "simulator_changed")
        wait_power((2.5, 0))
        phase("restored")
        if wan_loss:
            wan_loss()
            wait_power((2.5, 0))
            phase("wan_down")
            wan_restore()
            wait_power((2.5, 0))
            phase("wan_restored")
        command(rtu, "pcc-silence", "simulator_changed")
        wait_power((0, 0x80))
        phase("device_offline")
        command(rtu, "pcc-restore", "simulator_changed")
        time.sleep(0.25)
        wait_power((0, 0x80))  # RTU stays quarantined until its owner is reopened.
        before = command(runtime, "stats", "stats")["polling"]
        assert before["devices"] == 3 and before["reads"] > 0 and before["unsuccessful_reads"] > 0 and not before["failed"], before
        assert before["identity_rejections"] > 0, before
        old_pid = runtime.pid
        runtime.kill()
        assert runtime.wait(timeout=4) == -signal.SIGKILL
        wait_power((0, 0x80))
        phase("runtime_down")
        runtime = start_runtime()
        assert command(runtime, "polling-start " + str(polling_path), "polling_started")["started"]
        wait_power((2.5, 0))
        phase("runtime_restarted")
        status = stats()
        assert status["ipc_epoch_changes"] == 1, status
        after = command(runtime, "stats", "stats")["polling"]
        assert after["reads"] > 0 and not after["failed"], after
        command(connector, "quit", "connector_stopped")
        assert connector.wait(timeout=4) == 0
        with closing(sqlite3.connect(database)) as db:
            good = db.execute("SELECT payload FROM sample WHERE valid & 1 = 1 ORDER BY seq LIMIT 1").fetchone()
            assert good and struct.unpack_from("<f", good[0])[0] == 2.5
        command(runtime, "quit", "stopped")
        assert runtime.wait(timeout=4) == 0
        command(rtu, "quit", "rtu_simulators_stopped")
        assert rtu.wait(timeout=4) == 0
        tcp_status = command(tcp, "quit", "tcp_simulator_stopped")
        assert tcp_status["received"] > 0, tcp_status
        assert tcp.wait(timeout=4) == 0
        return {"devices": 3, "rtu_buses": len(bindings), "polling_before": before, "polling_after": after,
                "runtime_serial_descriptors": len(bindings), "memory": memory,
                "old_runtime_pid": old_pid, "new_runtime_pid": runtime.pid, "connector_pid": connector.pid,
                "epoch_changes": status["ipc_epoch_changes"], "tcp_requests": tcp_status["received"],
                "production_kw": production[0], "rtu_timeout_quarantine_checked": True, "direct_telemetry_rejected": True,
                "second_bus_owner_rejected": True, "archive_live_kw": 2.5, "invalid_config_rejected": True}


if __name__ == "__main__":
    source = Path(__file__).resolve().parents[2]
    profiles = [source / "configs/device-profiles" / name for name in
                ("schneider-pm5300-v1.json", "sungrow-sg33cx-v1.json", "eh12-emu-v1.json")]
    with tempfile.TemporaryDirectory(prefix="sbk-polling-") as directory:
        print(json.dumps(exercise(*sys.argv[1:], profiles, Path(directory))))
