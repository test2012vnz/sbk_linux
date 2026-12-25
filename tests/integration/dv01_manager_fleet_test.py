"""DV01: release-pair compatibility and real Manager -> Runtime RTU polling."""

import argparse
from collections import deque
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import threading
import time


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.write_text(json.dumps(value, separators=(",", ":")), encoding="utf-8")
    return path


def load(path):
    return json.loads(path.read_bytes())


def until(probe, seconds=18):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        result = probe()
        if result is not None:
            return result
        time.sleep(0.07)
    raise AssertionError("DV01 observation timed out")


class Child:
    def __init__(self, *args):
        self.started_at = time.monotonic()
        self.rows = deque(maxlen=384)
        self.version = 0
        self.lock = threading.Condition()
        self.proc = subprocess.Popen(list(map(str, args)), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=None, bufsize=0, text=True)
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        try:
            for line in self.proc.stdout:
                try:
                    value = json.loads(line)
                except json.JSONDecodeError:
                    continue
                with self.lock:
                    self.version += 1
                    self.rows.append((self.version, value))
                    self.lock.notify_all()
        finally:
            with self.lock:
                self.lock.notify_all()

    def wait(self, event, predicate=lambda row: True, after=0, timeout=18):
        deadline = time.monotonic() + timeout
        with self.lock:
            while True:
                for number, row in self.rows:
                    if number > after and row.get("event") == event and predicate(row):
                        return row
                remaining = deadline - time.monotonic()
                if remaining <= 0 or self.proc.poll() is not None:
                    raise AssertionError((event, self.proc.poll(), list(self.rows)[-4:]))
                self.lock.wait(min(remaining, 0.25))

    def command(self, text, event):
        with self.lock:
            before = self.version
        self.proc.stdin.write(text + "\n")
        self.proc.stdin.flush()
        return self.wait(event, after=before)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        self.reader.join(timeout=3)
        self.proc.stdin.close()
        self.proc.stdout.close()


def config(version, count, revision=1, split=False):
    return {"schema_version": version, "poll_interval_ms": 200, "max_age_ms": 1000, "max_skew_ms": 500,
            "tcp_endpoints": [], "devices": [
                {"id": 1000 + unit, "role": "pv", "transport": "rtu",
                 "endpoint": "rs485_2" if split and unit == count else "rs485_1", "unit": unit,
                 "profile": {"id": "sungrow.string-inverter", "revision": revision},
                 "power_point": "ac.active_power.total", "inverted": False}
                for unit in range(1, count + 1)]}


def on_disk(root, mode):
    path = root / f"polling-v{mode}"
    binding = load(path / "bindings" / f"polling-v{mode}.json")
    result = {key: binding[key] for key in ("store_id", "config_epoch", "binding_id")}
    for name in ("active", "confirmed"):
        item = binding[name]
        if item is None:
            result[name] = None
            continue
        generation = path / "generations" / item["generation_id"]
        assert digest(generation / "manifest.json") == item["manifest_sha256"]
        document = generation / "devices.json"
        metadata, = load(generation / "manifest.json")["files"]
        assert metadata["schema_id"] == "sbk.polling" and metadata["schema_version"] == str(mode)
        assert digest(document) == metadata["sha256"]
        value = load(document)
        assert value["schema_version"] == mode
        result[name] = item | {"document_sha256": digest(document), "bytes": document.stat().st_size,
                               "devices": len(value["devices"])}
    return result


class Fleet:
    def __init__(self, args, resources):
        self.a, self.root, self.resources = args, args.root, resources
        self.live_memory = []
        self.root.mkdir(mode=0o700, parents=True, exist_ok=True)
        paths = ("fixtures", "site-store", "polling-v1", "polling-v2", "runtime-ipc",
                 "runtime-keys", "manager-ipc-v1", "manager-ipc-v2", "manager-keys-v1", "manager-keys-v2")
        for directory in paths:
            (self.root / directory).mkdir(mode=0o700, exist_ok=True)
        shutil.copyfile(args.hardware, self.root / "fixtures/lab-2eth.hardware.json")
        shutil.copyfile(args.site, self.root / "fixtures/site.json")
        for mode in (1, 2):
            keys = self.root / f"manager-keys-v{mode}"
            self.keys(args.manager, "keys", keys, "server.secret")
            self.keys(args.manager, "runtime-key", keys, "runtime.secret")
            factory = self.root / f"factory-v{mode}.json"
            if not factory.exists():
                write(factory, config(mode, 32 if mode == 1 else 33))
        keys = self.root / "runtime-keys"
        self.keys(args.keys, "keys", keys, "server.secret")
        self.keys(args.keys, "telemetry-key", keys, "connector.secret")
        inventory = load(args.hardware)
        write(self.root / "fixtures/network-2eth.json", {"schema_version": 1, "ethernet": [
            {"port_id": inventory["ethernet_ports"][0]["id"], "role": "wan", "ipv4": {"mode": "dhcp"}},
            {"port_id": inventory["ethernet_ports"][1]["id"], "role": "lan",
             "ipv4": {"mode": "static", "address": "198.51.100.2", "prefix_length": 24}}]})
        profile = load(args.profile)
        profile_v2 = write(self.root / "inverter-profile-r2.json", profile | {"profile_revision": 2})
        entry = {"id": profile["profile_id"], "revision": 1, "path": str(args.profile)}
        write(self.root / "runtime-catalog.json", {"schema_version": 1, "profiles": [entry]})
        write(self.root / "manager-catalog.json", {"schema_version": 1,
                                                  "profiles": [entry, entry | {"revision": 2, "path": str(profile_v2)}]})
        self.peer = self.peer_start()

    @staticmethod
    def keys(exe, action, directory, anchor):
        if not (directory / anchor).exists():
            subprocess.run([exe, action, directory], check=True, timeout=10, stdout=subprocess.DEVNULL)

    def child(self, *args):
        child = Child(*args)
        self.resources.callback(child.stop)
        return child

    def peer_start(self):
        peer = self.child(self.a.rtu, "serve-fleet", self.a.hardware)
        binding = peer.wait("rtu_simulators_ready")["bindings"]
        write(self.root / "bindings.json", {"schema_version": 1, "rs485": binding})
        return peer

    def replace_peer(self):
        old = self.peer
        paths = {entry["path"] for entry in load(self.root / "bindings.json")["rs485"]}
        self.peer = self.peer_start()
        assert paths.isdisjoint(entry["path"] for entry in load(self.root / "bindings.json")["rs485"])
        old.command("quit", "rtu_simulators_stopped")
        assert old.proc.wait(timeout=5) == 0

    def manager(self, mode, old=False, reject_v1_root=False):
        r = self.root
        body = {"schema_version": 1, "endpoint": str(r / f"manager-ipc-v{mode}"),
                "keys": str(r / f"manager-keys-v{mode}"), "store": str(r / "site-store"),
                "network": str(r / "fixtures/network-2eth.json"), "fixtures": str(r / "fixtures"),
                "polling_store": str(r / f"polling-v{1 if reject_v1_root else mode}"),
                "catalog": str(r / "manager-catalog.json"),
                "polling_factory": str(r / f"factory-v{mode}.json")}
        if mode == 2:
            body["polling_version"] = 2
        settings = write(r / "manager.json", body)
        child = self.child(self.a.old_manager if old else self.a.manager, "run-config", settings)
        if reject_v1_root:
            child.wait("lab_failure", lambda row: row.get("reason") == "manager_polling_v2_lab_scope")
            assert child.proc.wait(timeout=5) != 0
            assert all(row["event"] != "listening" for _, row in child.rows)
            return child
        child.wait("listening")
        return child

    def runtime(self, mode, old=False, endpoint=None):
        r = self.root
        destination = mode if endpoint is None else endpoint
        body = {"schema_version": 1, "hardware": str(self.a.hardware), "catalog": str(r / "runtime-catalog.json"),
                "bindings": str(r / "bindings.json"), "runtime_endpoint": str(r / "runtime-ipc"),
                "runtime_keys": str(r / "runtime-keys"), "manager_endpoint": str(r / f"manager-ipc-v{destination}"),
                "manager_keys": str(r / f"manager-keys-v{destination}")}
        if not old:
            body |= {"polling_version": mode, "polling_lab_probe": True}
        settings = write(r / "runtime.json", body)
        child = self.child(self.a.old_runtime if old else self.a.runtime, settings)
        child.wait("runtime_service_ready")
        return child

    def save(self, manager, value, expected, saved=True):
        candidate = self.root / "candidate.json"
        if isinstance(value, str):
            candidate.write_text(value, encoding="utf-8")
        else:
            write(candidate, value)
        result = manager.command("save-polling " + json.dumps({"path": str(candidate), "expected_revision": expected}),
                                 "polling_saved")
        assert result["saved"] is saved, result
        return result["revision"]

    def compatible(self, runtime, expected, recovered=False):
        return runtime.wait("runtime_config_status", lambda event: event["active_revision"] == expected and
                            (event["recoveries"] if recovered else event["applied"]) > 0)

    def measure_live_memory(self, scenario):
        if self.a.phase == "native":
            return
        values = {}
        for line in Path("/proc/meminfo").read_text().splitlines():
            key, amount = line.split(":", 1)
            if key in {"MemTotal", "MemAvailable", "SwapTotal"}:
                values[key] = int(amount.split()[0])
        assert values["MemAvailable"] * 4 >= values["MemTotal"] and values["SwapTotal"] == 0, values
        self.live_memory.append({"scenario": scenario} | values)

    def observe(self, runtime, revision, count, good=True, after=0, partial=False):
        def matching():
            groups = {}
            with runtime.lock:
                events = list(runtime.rows)
            for number, event in events:
                if number <= after or event.get("event") != "polling_lab_observations" or event["revision"] != revision:
                    continue
                report = groups.setdefault(event["report"], (event, {}))[1]
                report.update({event["offset"] + i: row for i, row in enumerate(event["rows"])})
            for event, page in reversed(list(groups.values())):
                if len(page) != count or event["total"] != count:
                    continue
                rows = sorted(page.values(), key=lambda row: row["unit"])
                assert [(row["id"], row["unit"]) for row in rows] == [(1000 + unit, unit) for unit in range(1, count + 1)]
                valid = [row["quality"] == 1 and row["seq"] > 0 and row["age_ms"] <= 1000 and
                         row["power_w"] == (0 if row["unit"] == 1 else 70000 + 101 * row["unit"]) for row in rows]
                absent = [row["power_w"] is None and row["quality"] != 1 for row in rows]
                if (good and all(valid)) or (not good and (all(absent) or
                        (partial and all(absent[:-1]) and valid[-1]))):
                    return {"revision": revision, "generation": event["config_generation"],
                            "runtime_epoch": event["runtime_epoch"], "rows": rows}
            return None
        result = until(matching, 23)
        result["observed_after_start_ms"] = round((time.monotonic() - runtime.started_at) * 1000)
        self.measure_live_memory(f"revision-{revision}-{count}-{'good' if good else 'degraded'}")
        return result

    def stats(self):
        result = self.peer.command("stats", "fleet_simulator_stats")
        assert not result["failed"], result
        return result

    def old_samples(self, runtime, revision):
        self.compatible(runtime, revision)
        before = self.stats()["ports"][0]["telemetry_replies"]
        def samples():
            counts = self.stats()["ports"][0]["telemetry_replies"]
            assert counts[32:] == before[32:]
            return counts[:32] if all(a > b for a, b in zip(counts[:32], before[:32])) else None
        result = until(samples)
        self.measure_live_memory("old-v1-32-good")
        return result

    def mixed(self, mode, endpoint):
        before = self.stats()["ports"]
        runtime = self.runtime(mode, endpoint=endpoint)
        for _ in range(2):
            event = runtime.wait("runtime_config_status", after=runtime.version)
            assert event["active_revision"] == 0 and event["applied"] == 0, event
        runtime.stop()
        assert runtime.proc.returncode == 0
        assert self.stats()["ports"] == before

    def fault(self, runtime, revision, partial=False):
        self.peer.command("silence", "simulator_changed")
        self.observe(runtime, revision, 60, good=False, after=runtime.version, partial=partial)
        before = self.stats()
        assert before["suppressed"] == 1, before
        self.peer.command("late", "simulator_changed")
        until(lambda: True if self.stats()["late"] == 1 else None)
        self.peer.command("restore", "simulator_changed")
        self.observe(runtime, revision, 60, good=False, after=runtime.version, partial=partial)
        after = self.stats()
        assert after["ports"][0] == before["ports"][0] and after["suppressed"] == 1, after
        runtime.stop()
        assert runtime.proc.returncode == 0
        self.replace_peer()

    def apply(self, native):
        manager = self.manager(1, old=True)
        runtime = self.runtime(1, old=True)
        old_rows = self.old_samples(runtime, 1)
        self.save(manager, config(1, 33), 1, saved=False)
        runtime.stop()
        manager.stop()
        v1 = on_disk(self.root, 1)
        assert v1["active"] == v1["confirmed"] and v1["active"]["devices"] == 32
        manager = self.manager(1)
        self.mixed(2, 1)
        runtime = self.runtime(1)
        self.compatible(runtime, 1)
        compatible = self.observe(runtime, 1, 32)
        runtime.stop()
        manager.stop()
        assert on_disk(self.root, 1) == v1
        self.manager(2, reject_v1_root=True)
        assert on_disk(self.root, 1) == v1

        manager = self.manager(2)
        self.mixed(1, 2)
        runtime = self.runtime(2)
        self.compatible(runtime, 1)
        rows_33 = self.observe(runtime, 1, 33)
        duplicate = config(2, 60)
        duplicate["devices"][-1]["unit"] = 1
        duplicate_id = config(2, 60)
        duplicate_id["devices"][-1]["id"] = 1001
        for candidate in (config(2, 61), config(1, 32), duplicate, duplicate_id,
                          json.dumps(config(2, 60)) + " " * 16384):
            assert self.save(manager, candidate, 1, saved=False) == 1
        active = self.save(manager, config(2, 60), 1)
        assert runtime.proc.wait(timeout=10) == 75
        runtime = self.runtime(2)
        self.compatible(runtime, active)
        fleet = self.observe(runtime, active, 60)
        if native:
            split = self.save(manager, config(2, 60, split=True), active)
            assert runtime.proc.wait(timeout=10) == 75
            runtime = self.runtime(2)
            self.compatible(runtime, split)
            self.observe(runtime, split, 60)
            self.fault(runtime, split, partial=True)
            runtime = self.runtime(2)
            self.compatible(runtime, split)
            self.observe(runtime, split, 60)
            active = self.save(manager, config(2, 60), split)
            assert runtime.proc.wait(timeout=10) == 75
            runtime = self.runtime(2)
            self.compatible(runtime, active)
            fleet = self.observe(runtime, active, 60)
        good_disk = on_disk(self.root, 2)
        assert good_disk["active"] == good_disk["confirmed"] and good_disk["active"]["devices"] == 60
        desired = self.save(manager, config(2, 60, revision=2), active)
        assert runtime.proc.wait(timeout=10) == 75
        runtime = self.runtime(2)
        self.compatible(runtime, active, recovered=True)
        recovered = self.observe(runtime, active, 60)
        until(lambda: True if manager.command("polling-status", "polling_status")["phase"] == 5 else None)
        runtime.stop()
        manager.stop()
        v2 = on_disk(self.root, 2)
        assert v2["confirmed"] == good_disk["confirmed"] and int(v2["active"]["revision"]) == desired
        assert v2["confirmed"]["generation_id"] == recovered["generation"]
        assert on_disk(self.root, 1) == v1
        write(self.root / "dv01-anchors.json", {"v1": v1, "v2": v2})
        return {"v1_reads": old_rows, "v1_compatible": compatible, "v2_33": rows_33, "v2_60": fleet,
                "failed_desired_revision": desired, "recovered_confirmed": recovered, "v1": v1, "v2": v2,
                "mixed_rejected": [1, 2], "wrong_root_rejected": True, "isolation_and_reopen": native}

    def reopen(self):
        anchors = load(self.root / "dv01-anchors.json")
        assert on_disk(self.root, 2) == anchors["v2"]
        manager = self.manager(2)
        revision = int(anchors["v2"]["confirmed"]["revision"])
        runtime = self.runtime(2)
        self.compatible(runtime, revision, recovered=True)
        first = self.observe(runtime, revision, 60)
        self.fault(runtime, revision)
        runtime = self.runtime(2)
        self.compatible(runtime, revision, recovered=True)
        restored = self.observe(runtime, revision, 60)
        assert restored["runtime_epoch"] != first["runtime_epoch"]
        assert first["generation"] == restored["generation"] == anchors["v2"]["confirmed"]["generation_id"]
        runtime.stop()
        manager.stop()
        assert on_disk(self.root, 2) == anchors["v2"]
        return {"reopened": first, "after_timeout": restored, "late_reply_blocked": True}

    def rollback(self):
        anchors = load(self.root / "dv01-anchors.json")
        assert on_disk(self.root, 1) == anchors["v1"] and on_disk(self.root, 2) == anchors["v2"]
        manager = self.manager(1, old=True)
        runtime = self.runtime(1, old=True)
        rows = self.old_samples(runtime, int(anchors["v1"]["confirmed"]["revision"]))
        runtime.stop()
        manager.stop()
        assert on_disk(self.root, 1) == anchors["v1"] and on_disk(self.root, 2) == anchors["v2"]
        return {"old_v1_reads": rows, "v1": anchors["v1"], "v2": anchors["v2"]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--phase", choices=("native", "apply", "reopen", "rollback"), required=True)
    for name in ("root", "manager", "runtime", "old-manager", "old-runtime", "keys", "rtu", "hardware", "profile", "site"):
        parser.add_argument("--" + name, type=lambda path: Path(path).resolve(), required=True)
    args = parser.parse_args()
    results = {}
    phases = ("apply", "reopen", "rollback") if args.phase == "native" else (args.phase,)
    for phase in phases:
        with ExitStack() as stack:
            fleet = Fleet(args, stack)
            result = fleet.apply(args.phase == "native") if phase == "apply" else getattr(fleet, phase)()
            fleet.peer.command("quit", "rtu_simulators_stopped")
            assert fleet.peer.proc.wait(timeout=5) == 0
            result["live_memory_kib"] = fleet.live_memory
            results[phase] = result
    print(json.dumps(results, separators=(",", ":")), flush=True)


if __name__ == "__main__":
    main()
