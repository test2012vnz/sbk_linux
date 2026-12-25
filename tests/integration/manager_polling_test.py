"""Manager file owner -> polling IPC -> foreground Runtime -> Connector."""

from contextlib import ExitStack
import copy
import json
from pathlib import Path
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from runtime_polling_test import cleanup, command, event
from nb03_iec104_master import Peer


def fixture_profiles():
    source = Path(__file__).resolve().parents[2]
    return [source / "configs/device-profiles" / name for name in
            ("schneider-pm5300-v1.json", "sungrow-sg33cx-v1.json", "eh12-emu-v1.json")]


def exercise(manager_binary, runtime_binary, key_binary, connector_binary, rtu_binary, tcp_binary, hardware, root,
             bootstrap=None, profiles_override=None, site_fixture=None, tcp_port=None, interface="lo", address="127.0.0.1",
             simulator_hardware=None):
    profiles = list(profiles_override) if profiles_override else fixture_profiles()
    with ExitStack() as cleanups:
        def start(*args):
            child = subprocess.Popen([str(value) for value in args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, bufsize=0)
            cleanups.callback(cleanup, child)
            return child

        rtu = start(rtu_binary, "serve-simulators", simulator_hardware or hardware, *profiles[:2])
        bindings = event(rtu, "rtu_simulators_ready")["bindings"]
        tcp = start(tcp_binary, "serve-simulator", *(() if tcp_port is None else (tcp_port,)))
        endpoint = event(tcp, "tcp_simulator_ready")["endpoint"]
        fixtures = root / "fixtures"
        fixtures.mkdir(mode=0o700, exist_ok=True)
        shutil.copyfile(hardware, fixtures / "lab-2eth.hardware.json")
        site_source = site_fixture if site_fixture is not None else (
            Path(__file__).resolve().parents[2] / "tests/fixtures/config/site/site.json")
        shutil.copyfile(site_source, fixtures / "site.json")
        inventory = json.loads(Path(hardware).read_text())
        if simulator_hardware is not None:
            # Explicit LAB server topology may include unused simulated buses.
            # Runtime only receives bindings declared by its own hardware profile.
            allowed = {port["id"] for port in inventory["rs485_ports"]}
            bindings = [binding for binding in bindings if binding["port_id"] in allowed]
            if {binding["port_id"] for binding in bindings} != allowed:
                raise ValueError("simulator lacks a declared Runtime bus")
        network = {"schema_version": 1, "ethernet": [
            {"port_id": inventory["ethernet_ports"][0]["id"], "role": "wan", "ipv4": {"mode": "dhcp"}},
            {"port_id": inventory["ethernet_ports"][1]["id"], "role": "lan",
             "ipv4": {"mode": "static", "address": "198.51.100.2", "prefix_length": 24}}]}
        network_file = fixtures / "network-2eth.json"
        network_file.write_text(json.dumps(network))
        paths = {name: root / name for name in ("manager-rpc", "manager-keys", "store", "polling-store", "runtime-rpc", "runtime-keys")}
        for path in paths.values():
            path.mkdir(mode=0o700, exist_ok=True)
        for executable, action, keys in ((manager_binary, "keys", paths["manager-keys"]),
                                         (manager_binary, "runtime-key", paths["manager-keys"]),
                                         (key_binary, "keys", paths["runtime-keys"]),
                                         (key_binary, "telemetry-key", paths["runtime-keys"])):
            if not (keys / ("runtime.secret" if action == "runtime-key" else "connector.secret" if action == "telemetry-key" else "server.secret")).exists():
                subprocess.run([executable, action, str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)
        profile_ids = ("schneider.pm5300", "sungrow.string-inverter", "eh12.emu")
        catalog = root / "catalog.json"
        catalog.write_text(json.dumps({"schema_version": 1, "profiles": [
            {"id": name, "revision": 1, "path": str(file)} for name, file in zip(profile_ids, profiles)]}))
        runtime_catalog = root / "runtime-catalog.json"
        shutil.copyfile(catalog, runtime_catalog)
        upgraded_profile = root / "meter-v2.json"
        upgraded_profile.write_text(json.dumps(json.loads(profiles[0].read_text()) | {"profile_revision": 2}))
        manager_catalog = json.loads(catalog.read_text())
        manager_catalog["profiles"].append({"id": profile_ids[0], "revision": 2, "path": str(upgraded_profile)})
        catalog.write_text(json.dumps(manager_catalog))
        logical = {"schema_version": 1, "poll_interval_ms": 200, "max_age_ms": 1000, "max_skew_ms": 500,
            "tcp_endpoints": [endpoint], "devices": [
                {"id": 101, "role": "pcc", "profile": {"id": profile_ids[0], "revision": 1}, "transport": "rtu",
                 "endpoint": "rs485_1", "unit": 1, "power_point": "ac.active_power.total", "inverted": False},
                {"id": 102, "role": "pv", "profile": {"id": profile_ids[1], "revision": 1}, "transport": "rtu",
                 "endpoint": "rs485_2", "unit": 1, "power_point": "ac.active_power.total", "inverted": False},
                {"id": 203, "role": "pcs", "profile": {"id": profile_ids[2], "revision": 1}, "transport": "tcp",
                 "endpoint": endpoint["id"], "unit": 1, "power_point": "battery.active_power", "inverted": False}]}
        factory = root / "factory.json"
        if not factory.exists():
            factory.write_text(json.dumps(logical))
        binding_file = root / "bindings.json"
        binding_file.write_text(json.dumps({"schema_version": 1, "rs485": bindings}))

        def start_manager():
            child = start(manager_binary, "serve-256mib-polling", paths["manager-rpc"], paths["manager-keys"], paths["store"],
                          network_file, fixtures, paths["polling-store"], catalog, factory)
            event(child, "listening")
            return child

        settings = root / "runtime.json"
        settings.write_text(json.dumps({"schema_version": 1, "hardware": str(hardware), "catalog": str(runtime_catalog), "bindings": str(binding_file),
            "runtime_endpoint": str(paths["runtime-rpc"]), "runtime_keys": str(paths["runtime-keys"]),
            "manager_endpoint": str(paths["manager-rpc"]), "manager_keys": str(paths["manager-keys"])}))

        def start_runtime():
            child = start(runtime_binary, settings)
            event(child, "runtime_service_ready")
            return child

        port = 2404
        if bootstrap is None or interface == "lo":
            with socket.socket() as probe:
                probe.bind((address, 0))
                port = probe.getsockname()[1]
        connector_file = root / "connector.json"
        connector_file.write_text(json.dumps({"schema_version": 1, "fixture_utc_ms": 1788393600000,
            "runtime_ipc": {"endpoint_directory": str(paths["runtime-rpc"]), "secret_key_file": str(paths["runtime-keys"] / "connector.secret"),
                "public_key_file": str(paths["runtime-keys"] / "connector.public"), "server_key_file": str(paths["runtime-keys"] / "server.public")},
            "iec104": {"address": address, "lan_interface": interface, "port": port, "common_address": 4660, "profile": "evn.2026-v1",
                "utc_offset_minutes": 420, "period_ms": 100, "max_clients": 2, "archive": {"path": str(root / "archive.db"),
                    "identity": [1] + [0] * 15, "replay_address": "127.0.0.1", "max_records": 256,
                    "max_db_pages": 128, "retention_ms": 864000000, "fixture_capture_ms": 200, "fixture_flush_ms": 100}}}))
        if bootstrap is not None:
            manager_settings = {"schema_version": 1, "endpoint": str(paths["manager-rpc"]), "keys": str(paths["manager-keys"]),
                "store": str(paths["store"]), "network": str(network_file), "fixtures": str(fixtures),
                "polling_store": str(paths["polling-store"]), "catalog": str(catalog), "polling_factory": str(factory)}
            return bootstrap({"manager": str(manager_binary), "runtime": str(runtime_binary), "connector": str(connector_binary),
                "manager_settings": manager_settings, "runtime_settings": settings, "connector_settings": connector_file,
                "logical": logical, "paths": paths, "root": root, "port": port}, start)
        manager = start_manager()
        runtime = start_runtime()
        connector = start(connector_binary, connector_file, "--fixture-stdin")
        event(connector, "connector_ready")

        def power(expected):
            deadline = time.monotonic() + 8
            while True:
                with socket.create_connection(("127.0.0.1", port), timeout=2) as connection:
                    peer = Peer(connection)
                    peer.set_started(True)
                    peer.gi(4660)
                    actual = struct.unpack_from("<fB", peer.asdu(20, 13), 9)
                if actual == expected:
                    return
                assert time.monotonic() < deadline, (actual, expected)
                time.sleep(0.05)

        def runtime_status(active, applied=1, recoveries=0):
            deadline = time.monotonic() + 8
            while True:
                state = event(runtime, "runtime_config_status")
                if state["active_revision"] == active and state["applied"] >= applied and state["recoveries"] >= recoveries:
                    return state
                assert time.monotonic() < deadline, state

        runtime_status(1)
        power((2.5, 0))
        candidate = root / "candidate.json"
        invalid = copy.deepcopy(logical)
        invalid["devices"][0]["profile"]["revision"] = 99
        candidate.write_text(json.dumps(invalid))

        def save(expected):
            return command(manager, "save-polling " + json.dumps({"path": str(candidate), "expected_revision": expected}), "polling_saved")

        assert not save(1)["saved"]
        assert command(manager, "polling-status", "polling_status")["revision"] == 1
        candidate.write_text(json.dumps(logical | {"poll_interval_ms": 250}))
        assert save(0)["conflict"]
        assert save(1)["revision"] == 2
        assert runtime.wait(timeout=8) == 75
        runtime = start_runtime()
        runtime_status(2)
        power((2.5, 0))
        manager.kill()
        assert manager.wait(timeout=4) == -signal.SIGKILL
        power((2.5, 0))
        manager = start_manager()
        assert command(manager, "polling-status", "polling_status")["revision"] == 2
        runtime_status(2, applied=2)
        power((2.5, 0))
        unsupported = copy.deepcopy(logical)
        unsupported["devices"][0]["profile"]["revision"] = 2
        candidate.write_text(json.dumps(unsupported))
        assert save(2)["revision"] == 3
        assert runtime.wait(timeout=8) == 75
        runtime = start_runtime()
        runtime_status(2, applied=0, recoveries=1)
        deadline = time.monotonic() + 5
        while command(manager, "polling-status", "polling_status")["phase"] != 5:
            assert time.monotonic() < deadline
            time.sleep(0.05)
        power((2.5, 0))
        candidate.write_text(json.dumps(logical | {"poll_interval_ms": 300}))
        assert save(3)["revision"] == 4
        assert runtime.wait(timeout=8) == 75
        runtime = start_runtime()
        runtime_status(4)
        power((2.5, 0))
        runtime.send_signal(signal.SIGTERM)
        assert runtime.wait(timeout=5) == 0
        command(connector, "quit", "connector_stopped")
        assert connector.wait(timeout=4) == 0
        manager.stdin.write(b"quit\n")
        assert manager.wait(timeout=5) == 0
        command(rtu, "quit", "rtu_simulators_stopped")
        assert rtu.wait(timeout=4) == 0
        command(tcp, "quit", "tcp_simulator_stopped")
        assert tcp.wait(timeout=4) == 0
        return {"revision": 4, "manager_reopened": True, "runtime_restarts": 3, "telemetry_kw": 2.5,
                "invalid_rejected": True, "cas_conflict": True, "failed_revision": 3, "restored_revision": 2}


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="sbk-managed-polling-") as directory:
        print(json.dumps(exercise(*sys.argv[1:], Path(directory))))
