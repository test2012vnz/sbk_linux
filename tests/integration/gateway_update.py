"""Black-box updater lab client shared by native and QEMU fixtures."""
import hashlib
import json
from gateway_ota_health import config_context_values
import os
from pathlib import Path
import select
import subprocess
import time
import uuid
from gateway_permissions import module


def verify_config_inventory(store, owner):
    """Independent raw-file fingerprint and all-generation format oracle."""
    store = Path(store)
    sha = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
    control = json.loads((store / "store.json").read_text())
    operations = json.loads((store / "operations.json").read_text())
    assert not list((store / "staging").iterdir())
    bindings = [{"binding_id": path.stem, "raw_sha256": sha(path)} for path in sorted((store / "bindings").iterdir())]
    generations = [{"generation_id": path.name, "manifest_sha256": sha(path / "manifest.json")} for path in sorted((store / "generations").iterdir())]
    reset = store / "reset-state.json"
    identity = {"version": 1, "store_id": control["store_id"], "config_epoch": control["config_epoch"],
        "selected_binding": owner["version"]["binding"], "store_sha256": sha(store / "store.json"),
        "operations_sha256": sha(store / "operations.json"), "reset_sha256": sha(reset) if reset.exists() else None,
        "bindings": bindings, "generations": generations}
    expected = hashlib.sha256((json.dumps(identity, sort_keys=True, indent=2) + "\n").encode()).hexdigest()
    observed = owner["inventory"]
    assert observed["sha256"] == expected and observed["binding_count"] == len(bindings) and observed["generation_count"] == len(generations)
    versions = {name: set() for name in ("sbk.config.binding", "sbk.config.generation", "sbk.config.operations", "sbk.config.reset", "sbk.config.reset-protocol", "sbk.config.store")}
    versions["sbk.config.store"].add(control["format_version"])
    versions["sbk.config.operations"].add(operations["format_version"])
    for path in (store / "bindings").iterdir():
        versions["sbk.config.binding"].add(json.loads(path.read_text())["format_version"])
    for path in (store / "generations").iterdir():
        manifest = json.loads((path / "manifest.json").read_text())
        versions["sbk.config.generation"].add(manifest["format_version"])
        for document in manifest["files"]:
            versions.setdefault(document["schema_id"], set()).add(int(document["schema_version"]))
    if reset.exists():
        versions["sbk.config.reset"].add(json.loads(reset.read_text())["format_version"])
    if "reset_protocol" in control:
        versions["sbk.config.reset-protocol"].add(control["reset_protocol"])
    expected_formats = [{"id": name, "present": bool(values), **({"minimum": min(values), "maximum": max(values)} if values else {})}
        for name, values in sorted(versions.items())]
    assert observed["formats"] == expected_formats, (store.name, observed["formats"], expected_formats)
    assert observed["began_ns"] <= owner["sampled_ns"] < observed["valid_until_ns"] <= observed["began_ns"] + 500_000_000


def service_context(services):
    m = services["manager"]["health"]["scope"]
    c = services["connector"]["health"]["scope"]
    digest = lambda values: hashlib.sha256(json.dumps(values, separators=(",", ":")).encode()).hexdigest()
    return {"hardware": m["hardware_sha256"],
            "config": digest(config_context_values(m)),
            "data": digest(["sbk.edge.ota-service-data.v1", c["archive_schema"], c["archive_identity"], c["archive_address"], c["archive_profile"]])}


def admission(services, release, probation=5000):
    return {"format": "sbk.edge.file-backend-admission", "version": 1,
            "binding": {"job": uuid.uuid4().hex, "boot": Path("/proc/sys/kernel/random/boot_id").read_text().strip().replace("-", ""),
                        "release": release, **service_context(services), "attempt": 1, "slot": "lab.file.1"},
            "policy": {"probation_ms": probation, "deadline_ms": 180000, "max_age_ms": 2000, "max_gap_ms": 1500, "suspend_ms": 5, "require_time": True},
            "begin": {"monotonic_ms": time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000000,
                      "boottime_ms": time.clock_gettime_ns(time.CLOCK_BOOTTIME) // 1000000}, "fallback": None}


class UpdateClient:
    def __init__(self, binary, root, prepared=None, supervisor=None, catalog_settings=None, identity=None, installed_bootstrap=None):
        self.binary, self.root, self.supervisor = str(binary), Path(root), supervisor
        self.installed_bootstrap = installed_bootstrap
        self.root.mkdir(mode=0o700, exist_ok=True)
        self.dirs = [self.root / name for name in ("control", "journal", "backend")]
        for path in self.dirs:
            path.mkdir(mode=0o700, exist_ok=True)
        if prepared is not None:
            path = self.dirs[0] / "admission.json"
            assert not path.exists(), "never overwrite a pending admission"
            path.write_text(json.dumps(prepared)); path.chmod(0o600)
        self.catalog_config = None
        if catalog_settings is not None:
            self.catalog_config = self.dirs[0] / "catalog.json"
            if self.catalog_config.exists():
                assert json.loads(self.catalog_config.read_text()) == catalog_settings, "do not overwrite running catalog settings"
            else:
                self.catalog_config.write_text(json.dumps(catalog_settings)); self.catalog_config.chmod(0o600)
        self.identity = dict(identity) if identity is not None else {"uid": 21005, "gid": 21005, "groups": []}
        if os.geteuid() == 0:
            for path in [self.root, *self.dirs, self.dirs[0] / "admission.json"]:
                os.chown(path, self.identity["uid"], self.identity["gid"])
            if self.catalog_config:
                os.chown(self.catalog_config, self.identity["uid"], self.identity["gid"])
            if supervisor is None:
                supervisor = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"
            self.credentials = module(supervisor, "update_credentials")
        else:
            self.credentials = None
        self.child = None

    def start(self, enroll=False, fault=False):
        assert self.child is None or self.child.poll() is not None
        args = [self.binary, "--development-file-backend", *map(str, self.dirs)]
        if enroll:
            args.append("--enroll")
        if fault:
            args.append("--fault-after-effect")
        if self.catalog_config:
            args.extend(["--catalog-config", str(self.catalog_config)])
        if self.installed_bootstrap:
            args.extend(["--installed-bootstrap", str(self.installed_bootstrap)])
        self.child = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
            preexec_fn=(lambda: self.credentials.enter_credentials(self.identity)) if self.credentials else None)
        self.buffer, self.sent = bytearray(), 0
        ready = self.event(lambda item: item.get("event") == "update_ready")
        self.ready = ready
        self.ready_boot = ready["boot"]
        if self.credentials:
            status = Path(f"/proc/{self.child.pid}/status").read_text()
            uid = self.identity["uid"]
            assert f"Uid:\t{uid}\t{uid}\t{uid}\t{uid}" in status, status
            assert "CapEff:\t0000000000000000" in status and "NoNewPrivs:\t1" in status
            groups = next(line for line in status.splitlines() if line.startswith("Groups:")).split()[1:]
            assert sorted(map(int, groups)) == sorted(self.identity["groups"]), status
        return ready

    def event(self, predicate, timeout=4):
        deadline = time.monotonic() + timeout
        while True:
            while b"\n" in self.buffer:
                line, _, remaining = self.buffer.partition(b"\n"); self.buffer[:] = remaining
                value = json.loads(line)
                if predicate(value):
                    return value
            assert time.monotonic() < deadline, ("updater response timeout", self.child.poll())
            if select.select([self.child.stdout], [], [], 0.05)[0]:
                chunk = os.read(self.child.stdout.fileno(), 4096)
                if not chunk:
                    self.child.wait(timeout=2)
                    raise EOFError((self.child.returncode, self.child.stderr.read()))
                self.buffer.extend(chunk)
                assert len(self.buffer) <= 65536

    def send(self, value, event="update_status", timeout=4):
        line = json.dumps(value, separators=(",", ":")) if isinstance(value, dict) else value
        self.sent += 1
        try:
            self.child.stdin.write((line + "\n").encode()); self.child.stdin.flush()
        except BrokenPipeError:
            self.child.wait(timeout=2)
            raise EOFError((self.child.returncode, self.child.stderr.read())) from None
        return self.event(lambda item: item.get("event") == event and item.get("input_sequence") == self.sent, timeout=timeout)

    def stop(self):
        if self.child is None:
            return
        if self.child.poll() is None:
            try:
                self.child.stdin.write(b"quit\n"); self.child.stdin.flush(); self.child.wait(timeout=3)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                self.child.kill(); self.child.wait(timeout=3)
        for stream in (self.child.stdin, self.child.stdout, self.child.stderr):
            stream.close()

    def backend_record(self):
        return json.loads((self.dirs[2] / "backend.json").read_text())["payload"]

    def journal_record(self):
        return json.loads((self.dirs[1] / "trial-state.json").read_text())["payload"]


def exercise_update(gateway, info, binary, supervisor, reboot):
    from gateway_catalog import CatalogClient, persistent_owners, persistent_time_policy, verify_permissions, verify_time_policy
    root = info["root"] / "ota-confirmation"
    release = hashlib.sha256(Path(binary).read_bytes()).hexdigest()
    prepared = None if reboot else admission(gateway.snapshot(), release)
    require_time_policy = bool(info.get("time_policy_store"))
    catalog_settings = {"schema_version": 1, "hardware": str(info["catalog_hardware"]),
                        "endpoint": str(info["catalog_endpoint"]), "keys": str(info["catalog_keys"])} if require_time_policy and info.get("archive_catalog_service") else None
    startup_files = {}
    if catalog_settings:
        services = json.loads((info["root"] / "services.json").read_text())["services"]
        commands = {service["id"]: service["command"] for service in services}
        startup_files = {name: Path(commands[name][2 if name == "manager" else 1]) for name in ("manager", "runtime", "connector")}
        catalog_settings["schema_version"] = 3
        catalog_settings["startup"] = {"root": str(info["root"]),
            "files": {name: str(path.relative_to(info["root"])) for name, path in startup_files.items()}}
        catalog_settings["startup"]["supervisor"] = {"root": str(gateway.state.parent), "path": gateway.state.name}
    installed = None
    # Explicit native checkpoint opt-in; default/QEMU fixture never fabricates installed trust.
    if os.environ.get("SBK_EDGE_LAB_INSTALLED_TOOLS"):
        assert catalog_settings and not reboot and os.geteuid() == 0
        from gateway_installed import InstalledFixture
        installed = InstalledFixture(info, binary, commands, json.loads(os.environ["SBK_EDGE_LAB_INSTALLED_TOOLS"]))
        installed.publication = gateway.state
    client = UpdateClient(binary, root, prepared, supervisor, catalog_settings,
        info["catalog_credentials"] if catalog_settings else None, installed.bootstrap if installed else None)
    catalog = CatalogClient(binary, info["catalog_endpoint"], info["catalog_keys"], info["catalog_hardware"],
        info["catalog_credentials"], info["credential_module"], require_archive=info.get("archive_catalog_service", False), require_time_policy=require_time_policy,
        shared_client=client if catalog_settings else None)
    archive_observations = {}
    source_observations = {}
    startup_file_faults = {}
    def observe_sources(phase):
        if catalog_settings is None:
            return
        deadline = time.monotonic() + 3
        while True:
            snapshot = json.loads(gateway.state.read_text())
            client.send(snapshot)
            observed = client.send("storage-catalog", event="update_source_catalog")
            if observed["ready"]:
                break
            assert time.monotonic() < deadline, (phase, observed)
            gateway.drain(0.05)
        assert not observed["catalog_complete"] and not observed["install_authority"]
        assert observed["control_and_retained_inventory"] and not observed["persisted_startup_verified"]
        assert observed["startup_files_match_receipts"]
        assert observed["startup_receipt_producer_verified"]
        assert observed["supervisor_pid"] == gateway.child.pid
        process_facts = {item["component"]: item for item in observed["supervised_processes"]}
        assert set(process_facts) == {"manager", "runtime", "connector"}
        for component, process in process_facts.items():
            assert process["pid"] == snapshot["services"][component]["pid"]
            actual = info["credential_module"].executable_identity(os.stat(f"/proc/{process['pid']}/exe"))
            assert process["image"] == actual
            assert process["birth"] == info["credential_module"].process_identity(process["pid"])
            assert process["uid"] == info["service_identities"][component]["uid"]
        native = observed["linux_system"]
        assert native["boot"] == client.ready_boot and native["kernel_release"] == os.uname().release
        assert native["time_namespace_inode"] == os.stat("/proc/self/ns/time").st_ino
        assert native["mount_namespace_inode"] == os.stat("/proc/self/ns/mnt").st_ino
        with Path(binary).open('rb') as executable:
            elf = executable.read(20)
        assert native["elf_machine"] == int.from_bytes(elf[18:20], 'little')
        actual_memory = dict(line.split(':', 1) for line in Path('/proc/meminfo').read_text().splitlines())
        assert native["memtotal_kib"] == int(actual_memory['MemTotal'].split()[0])
        inventories = {entry["owner"]: entry for entry in observed["config_inventories"]}
        verify_config_inventory(info["paths"]["store"], inventories["primary"])
        verify_config_inventory(info["paths"]["polling-store"], inventories["polling"])
        verify_config_inventory(info["time_policy_store"], observed["time_inventory"])
        assert observed["boot"] == client.ready_boot and observed["supervisor"] == snapshot["supervisor_instance"]
        assert len(observed["owners"]) == 5 and len(observed["startup"]) == 5
        assert {entry["owner"] for entry in observed["owners"]} == {"manager.site", "manager.polling", "manager.time-policy", "connector.archive", "update.state"}
        state = next(entry for entry in observed["owners"] if entry["owner"] == "update.state")
        assert {entry["id"] for entry in state["formats"]} == {"sbk.edge.ota-trial", "sbk.edge.file-backend", "sbk.edge.file-backend-admission"}
        for field, path in [("journal_sha256", client.dirs[1] / "trial-state.json"), ("backend_sha256", client.dirs[2] / "backend.json"), ("admission_sha256", client.dirs[0] / "admission.json")]:
            assert observed[field] == hashlib.sha256(path.read_bytes()).hexdigest(), (phase, field)
        commands = {service["id"]: service["command"] for service in json.loads((info["root"] / "services.json").read_text())["services"]}
        for name in ("manager", "runtime", "connector"):
            path = Path(commands[name][2 if name == "manager" else 1]); raw = path.read_bytes()
            receipt = snapshot["services"][name]["startup"]
            assert receipt["sha256"] == hashlib.sha256(raw).hexdigest(), (phase, name)
            assert receipt["schema_version"] == json.loads(raw)["schema_version"]
            projected = next(entry for entry in observed["startup_sources"] if entry["component"] == name)
            assert projected["sha256"] == receipt["sha256"] and projected["pid"] == snapshot["services"][name]["pid"]
        assert observed["updater_config_sha256"] == hashlib.sha256(client.catalog_config.read_bytes()).hexdigest()
        assert observed["captured_ms"] < observed["valid_until_ms"] <= observed["captured_ms"] + 500
        source_observations[phase] = observed
        if phase == "enrolled":
            forged = json.loads(gateway.state.read_text()); forged["supervisor_instance"] = 'f' * 32
            client.send(forged)
            rejected = client.send("storage-catalog", event="update_source_catalog")
            assert not rejected["ready"] and rejected["error"] == 7, rejected
            startup_file_faults["forged_fifo_blocked"] = True
            import signal
            original_mode = gateway.state.stat().st_mode & 0o777
            gateway.child.send_signal(signal.SIGSTOP)
            try:
                deadline = time.monotonic() + 1
                while '\nState:\tT' not in Path(f'/proc/{gateway.child.pid}/status').read_text():
                    assert time.monotonic() < deadline; time.sleep(0.01)
                gateway.state.chmod(0o660)
                client.send(json.loads(gateway.state.read_text()))
                rejected = client.send("storage-catalog", event="update_source_catalog")
                assert not rejected["ready"] and rejected["error"] == 5, rejected
                startup_file_faults["writable_publication_blocked"] = True
                gateway.state.chmod(original_mode)
                time.sleep(0.6)
                stale = json.loads(gateway.state.read_text())
                # A fresh caller timestamp cannot renew a stopped producer.
                stale['sampled_ms'] = int(time.monotonic() * 1000)
                client.send(stale)
                rejected = client.send("storage-catalog", event="update_source_catalog")
                assert not rejected["ready"] and rejected["error"] == 5, rejected
                startup_file_faults["stale_publisher_blocked"] = True
            finally:
                gateway.state.chmod(original_mode)
                gateway.child.send_signal(signal.SIGCONT)
            deadline = time.monotonic() + 3
            while True:
                client.send(json.loads(gateway.state.read_text()))
                resumed = client.send("storage-catalog", event="update_source_catalog")
                if resumed["ready"]:
                    assert resumed['startup_receipt_producer_verified']; break
                assert time.monotonic() < deadline, resumed
                gateway.drain(0.05)
            startup_file_faults["publisher_resumed"] = True
            path = startup_files["manager"]; raw = path.read_bytes()
            try:
                path.write_bytes(raw + b'\n')
                client.send(json.loads(gateway.state.read_text()))
                rejected = client.send("storage-catalog", event="update_source_catalog")
                assert not rejected["ready"] and rejected["error"] == 5, rejected
                startup_file_faults["changed_file_blocked"] = True
            finally:
                path.write_bytes(raw)
            deadline = time.monotonic() + 3
            while True:
                client.send(json.loads(gateway.state.read_text()))
                recovered = client.send("storage-catalog", event="update_source_catalog")
                if recovered["ready"]:
                    assert recovered["startup_files_match_receipts"]
                    startup_file_faults["fresh_capture_after_restore"] = True
                    break
                assert time.monotonic() < deadline, recovered
                gateway.drain(0.05)
        return observed
    def observe_archive(phase):
        status = gateway.command("connector", '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
        value = {key: status[key] for key in ("records", "cursor", "last_sequence", "expired", "faults", "quota_observed")}
        archive_observations[phase] = value
        print("OTA_ARCHIVE_STATE " + json.dumps({"phase": phase, **value}), flush=True)
        return value
    try:
        ready = client.start(enroll=not reboot, fault=not reboot)
        catalog.start(); observed_catalog = catalog.healthy(gateway)
        if require_time_policy:
            verify_time_policy(gateway, info, observed_catalog)
        observe_archive("catalog_captured")
        if info.get("archive_catalog_service"):
            assert observed_catalog["archive"]["branch"] == json.loads((info["root"] / "archive-lineage-reference.json").read_text())["branch"]
        denied_catalog_operations = verify_permissions(info)
        reference = root / "expected.json"
        if not reboot:
            first = client.send(json.loads(gateway.state.read_text()))
            assert first["phase"] != 3 and client.backend_record()["phase"] == 1
            observe_sources("enrolled")
            if installed:
                installed.observe_busy(client)
            # Negative evidence from actual services during a live trial.
            import signal
            manager = gateway.snapshot()["manager"]["pid"]
            os.kill(manager, signal.SIGSTOP)
            try:
                gateway.wait(lambda s: s["manager"]["health"]["state"] == "unavailable" and not gateway.health()["trial_candidate"], timeout=9)
                stalled = client.send(json.loads(gateway.state.read_text()))
                assert stalled["phase"] != 3 and client.backend_record()["phase"] == 1
                if catalog_settings:
                    assert not client.send("storage-catalog", event="update_source_catalog")["ready"]
                assert not catalog.capture()["ready"], "stalled Manager renewed catalog progress"
            finally:
                os.kill(manager, signal.SIGCONT)
            gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=12)
            recovered_catalog = catalog.healthy(gateway)
            observe_archive("manager_resumed")
            assert persistent_owners(recovered_catalog) == persistent_owners(observed_catalog)
            assert all(a["producer"] == b["producer"] and b["sequence"] > a["sequence"] for a, b in zip(observed_catalog["owners"], recovered_catalog["owners"]))
            if require_time_policy:
                assert verify_time_policy(gateway, info, recovered_catalog) == persistent_time_policy(observed_catalog)
                assert recovered_catalog["time_policy"]["producer"] == observed_catalog["time_policy"]["producer"]
                assert recovered_catalog["time_policy"]["sequence"] > observed_catalog["time_policy"]["sequence"]
            if info.get("archive_catalog_service"):
                connector_pid = gateway.snapshot()["connector"]["pid"]
                os.kill(connector_pid, signal.SIGSTOP)
                try:
                    until = time.monotonic() + 0.65
                    while time.monotonic() < until: gateway.drain(0.05)
                    assert not catalog.capture()["ready"], "stalled Connector renewed archive validity"
                finally:
                    os.kill(connector_pid, signal.SIGCONT)
                try:
                    fresh = catalog.healthy(gateway)
                except AssertionError as failure:
                    # Capture the live failing state before the fixture tears
                    # processes/storage down. Keep original timeout and failure.
                    diagnostic = {"phase": "connector_catalog_recovery", "failure": failure.args,
                        "services": {name: {key: service.get(key) for key in ("pid", "ready", "paused", "health")}
                            for name, service in gateway.snapshot().items()}}
                    try:
                        diagnostic["archive"] = gateway.command("connector", '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
                    except (AssertionError, OSError, EOFError) as inspection_failure:
                        diagnostic["archive_inspection_error"] = type(inspection_failure).__name__
                    print("OTA_CATALOG_RECOVERY_FAILURE " + json.dumps(diagnostic), flush=True)
                    raise
                observe_archive("connector_resumed")
                assert fresh["archive"]["branch"] == observed_catalog["archive"]["branch"]
                assert fresh["archive"]["sequence"] > recovered_catalog["archive"]["sequence"]
            from gateway_time import mode
            mode(gateway, "invalid")
            gateway.wait(lambda s: s["connector"]["health"]["checks"].get("time_ready") is False, timeout=8)
            invalid = client.send(json.loads(gateway.state.read_text()))
            observe_archive("time_invalid")
            assert invalid["phase"] != 3 and client.backend_record()["phase"] == 1
            mode(gateway, "sync")
            try:
                gateway.wait(lambda _: gateway.health().get("trial_candidate"), timeout=12)
            except AssertionError:
                observe_archive("time_recovery_failed")
                raise
            observe_archive("time_recovered")
            started = time.monotonic()
            last = None
            while True:
                try:
                    last = client.send(json.loads(gateway.state.read_text()))
                except EOFError:
                    break
                assert time.monotonic() - started < 30, f"trial did not confirm after recovery: last={last}"
                gateway.drain(0.1)
            assert client.child.returncode == 86, client.child.returncode
            receipt = client.backend_record(); pending = client.journal_record()
            assert receipt["phase"] == 3 and pending["trial"]["phase"] == 2
            client.stop(); client.start()
            if catalog_settings:
                catalog.start(); catalog.healthy(gateway)
            recovered = client.send(json.loads(gateway.state.read_text()))
            assert (recovered["phase"], recovered["journal_phase"], recovered["confirm_calls"]) == (3, 3, 0), recovered
            assert client.backend_record() == receipt and recovered["operation"] == receipt["operation"]
            observe_sources("process_resumed")
            if installed:
                installed.observe_confirmed(client)
            expected = {"boot": ready["boot"], "operation": receipt["operation"], "backend_revision": receipt["revision"],
                "journal_revision": recovered["revision"], "release": release,
                "admission_sha256": hashlib.sha256((client.dirs[0] / "admission.json").read_bytes()).hexdigest(),
                "config_catalog": persistent_owners(observed_catalog),
                "catalog_producers": {item["owner"]: item["producer"] for item in observed_catalog["owners"]}}
            if info.get("archive_catalog_service"):
                expected["archive_catalog"] = {key: observed_catalog["archive"][key] for key in ("branch", "producer", "station_identity", "common_address", "data_schema")}
            if require_time_policy:
                expected["time_policy"] = persistent_time_policy(observed_catalog)
                expected["time_producer"] = observed_catalog["time_policy"]["producer"]
            reference.write_text(json.dumps(expected)); reference.chmod(0o600)
        else:
            expected = json.loads(reference.read_text())
            assert ready["boot"] != expected["boot"] and release == expected["release"]
            recovered = client.send(json.loads(gateway.state.read_text()))
            assert (recovered["phase"], recovered["journal_phase"], recovered["confirm_calls"]) == (3, 3, 0), recovered
            receipt = client.backend_record()
            observe_sources("guest_resumed")
            assert receipt["revision"] == expected["backend_revision"] and recovered["revision"] == expected["journal_revision"]
            assert recovered["operation"] == receipt["operation"] == expected["operation"]
            assert hashlib.sha256((client.dirs[0] / "admission.json").read_bytes()).hexdigest() == expected["admission_sha256"]
            assert persistent_owners(observed_catalog) == expected["config_catalog"], "config catalog changed across guest boot"
            assert all(item["producer"] != expected["catalog_producers"][item["owner"]] for item in observed_catalog["owners"])
            if require_time_policy:
                assert persistent_time_policy(observed_catalog) == expected["time_policy"], "time-policy catalog changed across guest boot"
                assert observed_catalog["time_policy"]["producer"] != expected["time_producer"]
            if info.get("archive_catalog_service"):
                for key in ("branch", "station_identity", "common_address", "data_schema"):
                    assert observed_catalog["archive"][key] == expected["archive_catalog"][key]
                assert observed_catalog["archive"]["producer"] != expected["archive_catalog"]["producer"]
        def kib(path, key):
            for line in Path(path).read_text().splitlines():
                if line.startswith(key + ":"):
                    return int(line.split()[1])
            raise AssertionError((path, key))
        available = kib("/proc/meminfo", "MemAvailable")
        assert available * 4 >= kib("/proc/meminfo", "MemTotal"), available
        return {"file_backend_model": True, "real_ab": False, "reboot": reboot, "current_boot": ready["boot"], "storage_sources": source_observations,
                "startup_file_faults": startup_file_faults,
                "installed_assessment": installed.report if installed else None,
                "trial_boot": expected["boot"], "operation": expected["operation"], "backend_revision": receipt["revision"],
                "journal_revision": recovered["revision"], "confirm_calls_on_resume": recovered["confirm_calls"],
                "manager_stall_and_invalid_time_blocked": not reboot, "lost_ack_exit": 86 if not reboot else None,
                "available_kib": available, "updater_pss_kib": kib(f"/proc/{client.child.pid}/smaps_rollup", "Pss"),
                "uid": 21005 if client.credentials else os.geteuid(),
                "updater_groups": client.identity["groups"] if client.credentials else os.getgroups(),
                "manager_catalog": {"config_owners_only": not info.get("archive_catalog_service", False) and not require_time_policy,
                    "requires_time_policy": require_time_policy, "shared_updater_client": catalog_settings is not None, "install_authority": False, "uid": info["catalog_credentials"]["uid"],
                    "denied_operations": denied_catalog_operations, "stall_blocked": not reboot, "reboot_pair_preserved": reboot,
                    "manager_instance": observed_catalog["manager_instance"], "host_boot": observed_catalog["host_boot"],
                    "owners": persistent_owners(observed_catalog), "archive": observed_catalog.get("archive"),
                    "time_policy": observed_catalog.get("time_policy"), "time_policy_verified": require_time_policy,
                    "archive_observations": archive_observations,
                    "archive_stall_blocked": bool(info.get("archive_catalog_service") and not reboot),
                    "pss_kib": kib(f"/proc/{catalog.child.pid}/smaps_rollup", "Pss")}}
    finally:
        catalog.stop()
        client.stop()
        if installed:
            installed.close()
