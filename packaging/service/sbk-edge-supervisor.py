#!/usr/bin/env python3
"""Foreground lifecycle for the development QEMU gateway composition."""

from collections import deque
from contextlib import contextmanager
import ctypes
import fcntl
import ipaddress
import json
import os
from pathlib import Path
import selectors
import signal
import socket
import stat
import struct
import subprocess
import sys
import time
import uuid

HEALTH_CHECKS = {
    "manager": {"owner_available", "polling_available", "reset_idle"},
    "runtime": {"manager_connected", "config_current", "polling_running", "telemetry_fresh", "telemetry_good"},
    "connector": {"runtime_connected", "telemetry_fresh", "telemetry_good", "archive_ready", "time_ready"},
}

STARTUP_SCHEMAS = {"manager": "sbk.manager.run-config", "runtime": "sbk.runtime.run-config", "connector": "sbk.connector.run-config"}
STARTUP_EVENTS = {"manager": "listening", "runtime": "runtime_service_ready", "connector": "connector_ready"}
PROCESS_EVIDENCE_INTERVAL_SECONDS = 0.1
PROCESS_EVIDENCE_READ_SECONDS = 0.1


def startup_receipt(value, component):
    if component not in STARTUP_SCHEMAS or not isinstance(value, dict) or set(value) != {"schema_id", "schema_version", "sha256"}:
        return None
    version, digest = value["schema_version"], value["sha256"]
    if value["schema_id"] != STARTUP_SCHEMAS[component] or type(version) is not int or version not in ((1, 2) if component == "manager" else (1,)):
        return None
    if not isinstance(digest, str) or len(digest) != 64 or not any(c != "0" for c in digest) or any(c not in "0123456789abcdef" for c in digest):
        return None
    return dict(value)


class HealthProof:
    def __init__(self, policy):
        require(isinstance(policy, dict) and set(policy) == {"component", "timeout_ms"})
        require(policy["component"] in HEALTH_CHECKS and type(policy["timeout_ms"]) is int and 1000 <= policy["timeout_ms"] <= 30000)
        self.component, self.timeout_ms = policy["component"], policy["timeout_ms"]
        self.reset()

    def reset(self):
        self.sequence, self.sampled_ms = 0, None
        self.generation, self.checks, self.error = None, None, "no_report"
        self.scope = {}

    def accept(self, value, now):
        try:
            require(type(value.get("version")) is int and value["version"] == 1 and value.get("component") == self.component)
            require(type(value.get("sequence")) is int and self.sequence < value["sequence"] <= 18446744073709551615)
            sampled = value.get("sampled_ms")
            require(type(sampled) is int and 0 <= sampled <= 9223372036854775807 and -5 <= now * 1000 - sampled <= self.timeout_ms)
            require(self.sampled_ms is None or sampled >= self.sampled_ms)
            generation, checks = value.get("generation"), value.get("checks")
            require(isinstance(generation, str) and 0 < len(generation) <= 256 and generation.isascii()
                    and all(character.isalnum() or character in ":-_." for character in generation))
            require(isinstance(checks, dict) and HEALTH_CHECKS[self.component] <= checks.keys() and len(checks) <= 16)
            require(all(isinstance(key, str) and 0 < len(key) <= 32 and key.isascii() and
                        all(c.isalnum() or c == "_" for c in key) and type(flag) is bool for key, flag in checks.items()))
            scope = value.get("scope", {})
            require(isinstance(scope, dict) and set(scope) <= {"runtime_epoch", "config_epoch", "config_generation", "revision", "time_epoch", "time_generation",
                    "site_epoch", "site_generation", "site_revision", "hardware_sha256", "archive_schema", "archive_identity", "archive_address", "archive_profile",
                    "time_policy_store", "time_policy_epoch", "time_policy_generation", "time_policy_revision"})
            time_fields = {"time_policy_store", "time_policy_epoch", "time_policy_generation", "time_policy_revision"}
            if time_fields & scope.keys():
                require(self.component == "manager" and time_fields <= scope.keys() and "time_policy_applied" in checks)
            if checks.get("time_policy_applied") is True:
                require(self.component == "manager" and time_fields <= scope.keys())
            for key, item in scope.items():
                if key == "archive_profile":
                    require(item in ("evn.legacy-v1", "evn.2026-v1"))
                elif key in {"revision", "site_revision", "time_generation", "archive_schema", "archive_address", "time_policy_revision"}:
                    high = 65534 if key == "archive_address" else 1 if key == "archive_schema" else 18446744073709551615
                    require(type(item) is int and 0 < item <= high)
                else:
                    width = 64 if key == "hardware_sha256" else 32
                    require(isinstance(item, str) and len(item) == width and all(c in "0123456789abcdef" for c in item) and item != "0" * width)
            self.sequence, self.sampled_ms = value["sequence"], sampled
            self.generation, self.checks, self.error = generation, dict(checks), None
            self.scope = dict(scope)
            return True
        except (ValueError, TypeError):
            self.checks, self.error = None, "invalid_report"
            return False

    def snapshot(self, now, available):
        age = None if self.sampled_ms is None else max(0, int(now * 1000) - self.sampled_ms)
        reason = self.error
        if not available:
            reason = "service_unavailable"
        elif age is not None and age > self.timeout_ms:
            reason = "report_expired"
        state = "unavailable" if reason else "healthy" if all(self.checks.values()) else "degraded"
        return {"component": self.component, "state": state, "reason": reason,
                "sequence": self.sequence, "sampled_ms": self.sampled_ms, "age_ms": age, "generation": self.generation, "checks": self.checks, "scope": self.scope}


class HealthWindow:
    def __init__(self, stable_ms):
        require(type(stable_ms) is int and 250 <= stable_ms <= 60000)
        self.stable_ms, self.since, self.key = stable_ms, None, None

    def evaluate(self, evidence, now, maintenance):
        complete = {value["health"]["component"] for value in evidence.values()} == set(HEALTH_CHECKS)
        scopes = {value["health"]["component"]: value["health"].get("scope", {}) for value in evidence.values()}
        manager, runtime, connector = (scopes.get(component, {}) for component in ("manager", "runtime", "connector"))
        coherent = complete and all(runtime.get(key) and runtime.get(key) == manager.get(key) for key in ("config_epoch", "config_generation", "revision"))
        coherent = coherent and bool(runtime.get("runtime_epoch")) and runtime.get("runtime_epoch") == connector.get("runtime_epoch") and runtime.get("revision") == connector.get("revision")
        if any("time_epoch" in scope or "time_generation" in scope for scope in scopes.values()):
            coherent = coherent and all(manager.get(key) and manager.get(key) == connector.get(key) for key in ("time_epoch", "time_generation"))
        healthy = coherent and not maintenance and all(value["health"]["state"] == "healthy" for value in evidence.values())
        key = tuple((name, value["pid"], value["health"]["generation"], tuple(sorted(value["health"].get("scope", {}).items()))) for name, value in sorted(evidence.items()))
        if not healthy:
            self.since, self.key = None, None
        elif self.since is None or key != self.key:
            self.since, self.key = now, key
        elapsed = 0 if self.since is None else max(0, int((now - self.since) * 1000))
        state = "maintenance" if maintenance else "unmonitored" if not complete else "healthy" if healthy else "degraded"
        return {"version": 1, "state": state, "trial_candidate": healthy and elapsed >= self.stable_ms,
                "observed_stable_ms": elapsed, "required_stable_ms": self.stable_ms, "generation_consistent": bool(coherent)}


def credentials(value, service):
    require(isinstance(value, dict) and set(value) <= {"uid", "gid", "groups", "capabilities"})
    require(all(type(value.get(key)) is int and 0 < value[key] <= 2147483647 for key in ("uid", "gid")))
    groups = value.get("groups", [])
    require(isinstance(groups, list) and len(groups) <= 8 and all(type(group) is int and 0 < group <= 2147483647 for group in groups))
    require(len(set(groups)) == len(groups))
    caps = value.get("capabilities", [])
    require(isinstance(caps, list) and len(caps) <= 3 and all(cap in {"net_admin", "net_raw", "net_bind_service"} for cap in caps))
    require(len(set(caps)) == len(caps) and (not caps or service == "net-agent"))
    require(os.geteuid() == 0)
    return value


def enter_credentials(value):
    """Only in a single-threaded launcher child, before exec; errors abort exec."""
    library = ctypes.CDLL(None, use_errno=True)
    def prctl(option, argument):
        if library.prctl(option, argument, 0, 0, 0) != 0:
            raise OSError(ctypes.get_errno(), "service privilege setup")
    allowed = {"net_bind_service": 10, "net_admin": 12, "net_raw": 13}
    mask = sum(1 << allowed[name] for name in value.get("capabilities", []))
    if mask:
        prctl(8, 1)  # PR_SET_KEEPCAPS, clear again after capset.
    os.setgroups(value.get("groups", []))
    os.setresgid(value["gid"], value["gid"], value["gid"])
    os.setresuid(value["uid"], value["uid"], value["uid"])
    class Header(ctypes.Structure):
        _fields_ = [("version", ctypes.c_uint32), ("pid", ctypes.c_int)]
    class Data(ctypes.Structure):
        _fields_ = [("effective", ctypes.c_uint32), ("permitted", ctypes.c_uint32), ("inheritable", ctypes.c_uint32)]
    header = Header(0x20080522, 0)
    data = (Data * 2)(Data(mask, mask, mask), Data(0, 0, 0))
    if library.capset(ctypes.byref(header), ctypes.byref(data)) != 0:
        raise OSError(ctypes.get_errno(), "service capability setup")
    prctl(8, 0)
    for capability in value.get("capabilities", []):
        if library.prctl(47, 2, allowed[capability], 0, 0) != 0:  # PR_CAP_AMBIENT_RAISE
            raise OSError(ctypes.get_errno(), "service ambient capability")
    prctl(38, 1)  # PR_SET_NO_NEW_PRIVS
    os.umask(0o177)


def require(condition):
    if not condition:
        raise ValueError("invalid supervisor input")


def read_json_file(path, limit):
    descriptor = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NONBLOCK | os.O_NOFOLLOW)
    with os.fdopen(descriptor, "rb") as stream:
        require(stat.S_ISREG(os.fstat(stream.fileno()).st_mode))
        data = stream.read(limit + 1)
    require(len(data) <= limit)
    return json.loads(data)


@contextmanager
def deployment_owner(path):
    descriptor = os.open(path, os.O_CREAT | os.O_RDWR | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
    try:
        require(stat.S_ISREG(os.fstat(descriptor).st_mode))
        fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(descriptor)


class MarkerWriteError(RuntimeError):
    pass


def write_marker(path, value, reader_gid=None):
    data = json.dumps(value, separators=(",", ":")).encode()
    require(len(data) <= 8192)
    temporary = path.with_name(path.name + ".new")
    try:
        descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
        with os.fdopen(descriptor, "wb") as stream:
            require(stat.S_ISREG(os.fstat(stream.fileno()).st_mode))
            stream.write(data)
            stream.flush()
            if reader_gid is not None:
                os.fchown(stream.fileno(), 0, reader_gid)
                os.fchmod(stream.fileno(), 0o640)
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        sync_directory(path.parent)
    except OSError as error:
        raise MarkerWriteError("maintenance durability unavailable") from error


def sync_directory(path):
    descriptor = os.open(path, os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def valid_token(value):
    return isinstance(value, str) and len(value) == 32 and all(c in "0123456789abcdef" for c in value) and value != "0" * 32


def network_ready(gate):
    if not gate:
        return True
    try:
        request = struct.pack("256s", gate["interface"].encode("ascii"))
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            flags = struct.unpack_from("H", fcntl.ioctl(probe, 0x8913, request), 16)[0]
            address = socket.inet_ntoa(fcntl.ioctl(probe, 0x8915, request)[20:24])
        return bool(flags & 1) and address == gate["address"]
    except OSError:
        return False


def process_identity(pid):
    try:
        with Path(f"/proc/{pid}/stat").open('rb') as stream:
            raw = stream.read(4097)
        require(len(raw) <= 4096)
        fields = raw.rpartition(b")")[2].split()
        require(len(fields) >= 20 and fields[19].isdigit() and 0 < int(fields[19]) <= 18446744073709551615)
        return None if fields[0] in (b"Z", b"X", b"x") else fields[19].decode('ascii')
    except (FileNotFoundError, ProcessLookupError):
        return None


def executable_identity(stamp):
    return {"device": str(stamp.st_dev), "inode": str(stamp.st_ino), "bytes": str(stamp.st_size),
            "uid": stamp.st_uid, "gid": stamp.st_gid, "mode": stamp.st_mode, "links": stamp.st_nlink,
            "modified": [str(stamp.st_mtime_ns // 1000000000), stamp.st_mtime_ns % 1000000000],
            "changed": [str(stamp.st_ctime_ns // 1000000000), stamp.st_ctime_ns % 1000000000]}


def process_evidence(pid, command, identity):
    """Read actual kernel child identity. No executable hash or child claims."""
    try:
        deadline = time.monotonic() + PROCESS_EVIDENCE_READ_SECONDS
        birth = process_identity(pid)
        require(birth is not None)
        descriptor = os.open(f"/proc/{pid}/exe", os.O_RDONLY | os.O_CLOEXEC)
        try:
            before = os.fstat(descriptor)
            require(stat.S_ISREG(before.st_mode) and os.pread(descriptor, 4, 0) == b'\x7fELF')
            expected = os.stat(command[0], follow_symlinks=False)
            require(stat.S_ISREG(expected.st_mode) and (before.st_dev, before.st_ino) == (expected.st_dev, expected.st_ino))
            fd = os.open(f"/proc/{pid}/status", os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
            with os.fdopen(fd, 'rb') as stream:
                raw = stream.read(16385)
            require(len(raw) <= 16384)
            fields = dict(line.split(':', 1) for line in raw.decode('ascii').splitlines() if ':' in line)
            uids, gids = [int(value) for value in fields['Uid'].split()], [int(value) for value in fields['Gid'].split()]
            require(len(uids) == 4 and len(gids) == 4 and len(set(uids)) == 1 and len(set(gids)) == 1)
            cap, nnp = fields['CapEff'].strip(), fields['NoNewPrivs'].strip()
            require(len(cap) == 16 and all(c in '0123456789abcdef' for c in cap) and nnp in ('0', '1'))
            if identity is not None:
                require(uids[0] == identity['uid'] and gids[0] == identity['gid'] and cap == '0' * 16 and nnp == '1')
            after = os.fstat(descriptor)
            current = os.stat(f"/proc/{pid}/exe")
            require(executable_identity(before) == executable_identity(after) == executable_identity(current))
            require(process_identity(pid) == birth and time.monotonic() < deadline)
            return {"version": 1, "pid": pid, "birth": birth, "uid": uids[0], "gid": gids[0], "cap_eff": cap,
                    "no_new_privileges": nnp == '1', "image": executable_identity(after),
                    "sampled_ms": int(time.monotonic() * 1000), "sampled_boottime_ms": int(time.clock_gettime(time.CLOCK_BOOTTIME) * 1000)}
        finally:
            os.close(descriptor)
    except (OSError, ValueError, KeyError, UnicodeError):
        return None


class ProcessEvidence:
    def __init__(self, policy, services, boot):
        require(os.geteuid() == 0 and isinstance(policy, dict) and set(policy) == {'services', 'reader_gid'})
        names, gid = policy['services'], policy['reader_gid']
        require(isinstance(names, list) and 1 <= len(names) <= 8 and all(isinstance(name, str) for name in names)
                and len(set(names)) == len(names) and set(names) <= services.keys())
        require(type(gid) is int and 0 < gid <= 2147483647)
        self.names, self.reader_gid, self.boot = tuple(names), gid, uuid.UUID(boot).hex
        self.birth = process_identity(os.getpid()); require(self.birth is not None)
        self.sequence, self.cache = 0, {}

    def snapshot(self, services, public):
        for name in self.names:
            state = services[name]
            available = state['ready'] and state['child'] is not None and state['child'].poll() is None and not state['paused'] and state['terminating'] is None
            if not available:
                self.cache.pop(name, None)
                continue
            now = time.monotonic()
            cached = self.cache.get(name)
            if cached is None or cached[0] != state['pid'] or now - cached[1] >= PROCESS_EVIDENCE_INTERVAL_SECONDS:
                cached = (state['pid'], now, process_evidence(state['pid'], state['command'], state['credentials']))
                self.cache[name] = cached
            if cached[2] is not None:
                public[name]['process_evidence'] = cached[2]
        self.sequence += 1
        require(self.sequence <= 18446744073709551615)
        namespaces = {}
        for name in ('time', 'pid', 'mnt'):
            stamp = os.stat('/proc/self/ns/' + name)
            namespaces[name] = {'device': str(stamp.st_dev), 'inode': str(stamp.st_ino)}
        return {'version': 1, 'sequence': str(self.sequence), 'pid': os.getpid(), 'birth': self.birth, 'boot': self.boot,
                'namespaces': namespaces, 'sampled_ms': int(time.monotonic() * 1000),
                'sampled_boottime_ms': int(time.clock_gettime(time.CLOCK_BOOTTIME) * 1000)}


def child_setup(parent, identity=None):
    if identity is not None:
        enter_credentials(identity)
    library = ctypes.CDLL(None, use_errno=True)
    if library.prctl(1, signal.SIGTERM, 0, 0, 0) != 0 or os.getppid() != parent:
        os._exit(1)


def run(path):
    config = read_json_file(path, 256 * 1024)
    require(isinstance(config, dict))
    status = Path(config["status_file"])
    marker = Path(config["maintenance_file"]) if "maintenance_file" in config else None
    require(status.is_absolute() and (marker is None or marker.is_absolute()))
    paths = [os.path.abspath(path), os.path.abspath(status)]
    if marker is not None:
        paths.append(os.path.abspath(marker))
    require(len(set(paths)) == len(paths))
    owner = marker if marker is not None else status
    with deployment_owner(owner.with_name(owner.name + ".lock")):
        run_owned(config)


def run_owned(config):
    require(type(config["schema_version"]) is int and config["schema_version"] == 1 and isinstance(config["services"], list) and 1 <= len(config["services"]) <= 8)
    status_file = Path(config["status_file"])
    require(status_file.is_absolute())
    services = {}
    for item in config["services"]:
        name, command = item["id"], item["command"]
        require(isinstance(name, str) and name not in services and 0 < len(name) <= 32 and all(c in "abcdefghijklmnopqrstuvwxyz0123456789-" for c in name))
        require(isinstance(command, list) and 1 <= len(command) <= 32 and all(isinstance(value, str) and len(value) <= 512 and "\0" not in value for value in command))
        require(Path(command[0]).is_absolute())
        requires = item.get("requires", [])
        require(isinstance(requires, list) and len(requires) <= 7 and all(isinstance(value, str) for value in requires) and len(set(requires)) == len(requires))
        gate = item.get("network_ready")
        if gate is not None:
            require(isinstance(gate, dict) and set(gate) == {"interface", "address"})
            require(isinstance(gate["interface"], str) and 0 < len(gate["interface"]) <= 15 and gate["interface"].isascii() and "\0" not in gate["interface"])
            require(isinstance(gate["address"], str) and str(ipaddress.IPv4Address(gate["address"])) == gate["address"])
        services[name] = {"command": command, "child": None, "pid": None, "restarts": 0, "ready": False,
                          "last_exit": None, "status": {}, "attempts": deque(), "due": 0.0,
                          "requires": requires, "network": gate, "paused": False, "terminating": None,
                          "credentials": credentials(item["credentials"], name) if "credentials" in item else None,
                          "health": HealthProof(item["health"]) if "health" in item else None, "startup": None}
    monitored = [state["health"].component for state in services.values() if state["health"] is not None]
    require(len(set(monitored)) == len(monitored))
    health_policy = config.get("health", {"stable_ms": 5000})
    require(isinstance(health_policy, dict) and set(health_policy) == {"stable_ms"})
    health_window = HealthWindow(health_policy["stable_ms"])
    supervisor_instance = uuid.uuid4().hex
    health_signature = None
    def visit(name, path):
        require(name in services and name not in path)
        for dependency in services[name]["requires"]:
            visit(dependency, path | {name})
    for name in services:
        visit(name, set())
    maintenance_file = Path(config["maintenance_file"]) if "maintenance_file" in config else None
    require(maintenance_file is None or maintenance_file.is_absolute())
    reset_owner = config.get("reset_owner", "manager")
    require(maintenance_file is None or reset_owner in services)
    reader_gid = config.get("maintenance_reader_gid")
    if reader_gid is not None:
        require(os.geteuid() == 0 and maintenance_file is not None and services[reset_owner]["credentials"] is not None
                and type(reader_gid) is int and reader_gid == services[reset_owner]["credentials"]["gid"])
    maintenance = None
    if maintenance_file is not None and maintenance_file.exists():
        maintenance = read_json_file(maintenance_file, 8192)
        require(isinstance(maintenance, dict) and bool(maintenance))
        require(type(maintenance["schema_version"]) is int and maintenance["schema_version"] == 1 and valid_token(maintenance["token"]))
        names = maintenance["services"]
        require(isinstance(names, list) and 0 < len(names) <= 8 and all(isinstance(name, str) for name in names) and len(set(names)) == len(names) and set(names) <= services.keys() and reset_owner not in names)
        require(maintenance["phase"] in {"held", "quiesced", "completed", "aborted"})
        if maintenance["phase"] == "held":
            require(isinstance(maintenance.get("processes"), dict) and set(maintenance["processes"]) <= set(names))
            require(str(uuid.UUID(maintenance["origin_boot_id"])) == maintenance["origin_boot_id"])
            for member in maintenance["processes"].values():
                require(type(member["pid"]) is int and 0 < member["pid"] <= 2147483647)
                require(isinstance(member["birth"], str) and member["birth"].isdigit() and len(member["birth"]) <= 24)
    boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
    process_recorder = ProcessEvidence(config['process_evidence'], services, boot) if 'process_evidence' in config else None

    def persist_maintenance(candidate):
        write_marker(maintenance_file, candidate, reader_gid)

    def previous_members_gone():
        if not maintenance or maintenance.get("origin_boot_id") != boot:
            return True
        if maintenance["phase"] == "held" and "processes" not in maintenance:
            raise ValueError("maintenance intent has no process identities")
        for member in maintenance.get("processes", {}).values():
            if process_identity(member["pid"]) == member["birth"]:
                return False
        return True

    def adopt_maintenance():
        if not maintenance or not previous_members_gone() or any(services[name]["child"] is not None for name in maintenance["services"]):
            return False
        if maintenance.get("boot_id") == boot and maintenance.get("supervisor_pid") == os.getpid() and maintenance["phase"] != "held":
            return False
        candidate = dict(maintenance, boot_id=boot, supervisor_pid=os.getpid())
        if candidate["phase"] == "held":
            candidate["phase"] = "quiesced"
        persist_maintenance(candidate)
        maintenance.update(candidate)
        return True
    stopping = False

    def stop(signum, frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    selector = selectors.DefaultSelector()
    os.set_blocking(sys.stdin.fileno(), False)
    selector.register(sys.stdin, selectors.EVENT_READ, (None, "control"))
    buffers = {}
    dirty = True
    next_process_publication = 0.0
    os.set_blocking(sys.stdout.fileno(), False)

    def emit(value):
        nonlocal stopping
        data = (json.dumps(value, separators=(",", ":")) + "\n").encode()
        if len(data) > 4096:
            data = b'{"event":"output_truncated"}\n'
        try:
            os.write(sys.stdout.fileno(), data)
        except BlockingIOError:
            pass
        except BrokenPipeError:
            stopping = True

    def publish():
        public = {name: {key: state[key] for key in ("pid", "restarts", "ready", "last_exit", "status", "paused")}
                  for name, state in services.items()}
        now = time.monotonic()
        evidence = {}
        for name, state in services.items():
            if state["startup"] is not None and state["child"] is not None and state["child"].poll() is None:
                public[name]["startup"] = state["startup"]
            if state["health"] is not None:
                available = state["ready"] and state["child"] is not None and state["child"].poll() is None and not state["paused"] and state["terminating"] is None
                public[name]["health"] = state["health"].snapshot(now, available)
                evidence[name] = {"pid": state["pid"], "health": public[name]["health"]}
        health = health_window.evaluate(evidence, now, maintenance is not None)
        temporary = status_file.with_name(status_file.name + ".new")
        descriptor = os.open(temporary, os.O_CREAT | os.O_TRUNC | os.O_WRONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
        payload = {"schema_version": 1, "supervisor_instance": supervisor_instance, "sampled_ms": int(now * 1000),
                   "services": public, "maintenance": maintenance, "health": health}
        if process_recorder is not None:
            payload['process_evidence'] = process_recorder.snapshot(services, public)
            payload['sampled_ms'] = payload['process_evidence']['sampled_ms']
        with os.fdopen(descriptor, "w") as stream:
            if process_recorder is not None:
                os.fchown(stream.fileno(), 0, process_recorder.reader_gid)
                os.fchmod(stream.fileno(), 0o640)
            json.dump(payload, stream)
        os.replace(temporary, status_file)

    def launch(name, state):
        nonlocal dirty
        now = time.monotonic()
        while state["attempts"] and now - state["attempts"][0] > 60:
            state["attempts"].popleft()
        if len(state["attempts"]) >= 8:
            state["due"] = state["attempts"][0] + 60
            emit({"event": "restart_deferred", "service": name})
            return
        state["attempts"].append(now)
        parent = os.getpid()
        try:
            environment = None
            if state["credentials"] is not None:
                environment = {"PATH": "/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL": "C"}
                for variable in ("LD_LIBRARY_PATH", "ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS"):
                    if variable in os.environ:
                        environment[variable] = os.environ[variable]
            child = subprocess.Popen(state["command"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     bufsize=0, preexec_fn=lambda: child_setup(parent, state["credentials"]), start_new_session=True,
                                     env=environment)
        except (OSError, subprocess.SubprocessError):
            state.update(last_exit=126, due=now + 5, ready=False, startup=None)
            state["restarts"] += 1
            dirty = True
            emit({"event": "service_start_failed", "service": name})
            return
        state.update(child=child, pid=child.pid, ready=False, status={}, terminating=None, startup=None)
        if process_recorder is not None:
            process_recorder.cache.pop(name, None)
        if state["health"] is not None:
            state["health"].reset()
        os.set_blocking(child.stdin.fileno(), False)
        dirty = True
        for kind in ("stdout", "stderr"):
            stream = getattr(child, kind)
            os.set_blocking(stream.fileno(), False)
            selector.register(stream, selectors.EVENT_READ, (name, kind))
            buffers[stream.fileno()] = bytearray()
        emit({"event": "service_started", "service": name, "pid": child.pid, "restarts": state["restarts"]})

    try:
        while not stopping:
            now = time.monotonic()
            gates = {}

            def gate_ready(state):
                gate = state["network"]
                if gate is None:
                    return True
                key = (gate["interface"], gate["address"])
                if key not in gates:
                    gates[key] = network_ready(gate)
                return gates[key]

            def dependency_ready(peer):
                state = services[peer]
                return state["ready"] and not state["paused"] and state["terminating"] is None and state["child"] is not None and state["child"].poll() is None and gate_ready(state)
            if adopt_maintenance():
                dirty = True
                emit({"event": "maintenance_quiesced", "token": maintenance["token"]})
            evidence = {}
            for name, state in services.items():
                if state["health"] is not None:
                    available = state["ready"] and state["child"] is not None and state["child"].poll() is None and not state["paused"] and state["terminating"] is None and gate_ready(state)
                    evidence[name] = {"pid": state["pid"], "health": state["health"].snapshot(now, available)}
            overview = health_window.evaluate(evidence, now, maintenance is not None)
            signature = (overview["state"], overview["trial_candidate"], tuple((name, item["health"]["state"], item["health"]["reason"], item["health"]["generation"]) for name, item in evidence.items()))
            if signature != health_signature:
                health_signature, dirty = signature, True
            adopted = not maintenance or (maintenance.get("boot_id") == boot and maintenance.get("supervisor_pid") == os.getpid() and maintenance["phase"] != "held")
            for name, state in services.items():
                paused = bool(maintenance and name in maintenance["services"])
                if state["paused"] != paused:
                    state["paused"] = paused
                    dirty = True
                gate = gate_ready(state)
                child = state["child"]
                if child is not None and child.poll() is None and (paused or not gate):
                    state["ready"] = False
                    if state["terminating"] is None:
                        child.terminate()
                        state["terminating"] = now
                        dirty = True
                    elif now - state["terminating"] >= 8:
                        child.kill()
                if child is not None and child.poll() is not None:
                    state["last_exit"] = child.returncode
                    for stream in (child.stdout, child.stderr):
                        try:
                            selector.unregister(stream)
                        except KeyError:
                            pass
                        buffers.pop(stream.fileno(), None)
                        stream.close()
                    child.stdin.close()
                    state.update(child=None, pid=None, ready=False, startup=None, due=now + (0.2 if child.returncode == 75 else min(5, 0.2 * 2 ** min(state["restarts"], 5))))
                    if process_recorder is not None:
                        process_recorder.cache.pop(name, None)
                    if state["terminating"] is None:
                        state["restarts"] += 1
                    state["terminating"] = None
                    dirty = True
                    emit({"event": "service_exited", "service": name, "code": child.returncode})
                if state["child"] is None and now >= state["due"] and not paused and adopted and gate and all(dependency_ready(peer) for peer in state["requires"]):
                    launch(name, state)
            if adopt_maintenance():
                dirty = True
                emit({"event": "maintenance_quiesced", "token": maintenance["token"]})
            # Process evidence has its own freshness cadence. Quiet services or
            # slower health ticks must not leave a healthy publisher stale.
            # The recorder keeps measured process/health timestamps unchanged.
            if dirty or (process_recorder is not None and now >= next_process_publication):
                publish()
                next_process_publication = time.monotonic() + PROCESS_EVIDENCE_INTERVAL_SECONDS
                dirty = False
            for key, _ in selector.select(0.1):
                name, kind = key.data
                chunk = os.read(key.fileobj.fileno(), 4096)
                if not chunk:
                    selector.unregister(key.fileobj)
                    continue
                buffer = buffers.setdefault(key.fileobj.fileno(), bytearray())
                buffer.extend(chunk)
                if len(buffer) > 64 * 1024:
                    raise RuntimeError("service output exceeded limit")
                while b"\n" in buffer:
                    line, _, rest = buffer.partition(b"\n")
                    buffer[:] = rest
                    if kind == "control":
                        try:
                            request = json.loads(line)
                            require(isinstance(request, dict))
                            if request.get("action") == "maintenance":
                                require(maintenance_file is not None and type(request["enabled"]) is bool)
                                if request["enabled"]:
                                    require(maintenance is None)
                                    names = request["services"]
                                    require(isinstance(names, list) and 0 < len(names) <= 8 and all(isinstance(name, str) for name in names) and len(set(names)) == len(names) and set(names) <= services.keys() and reset_owner not in names)
                                    members = {}
                                    for member in names:
                                        pid = services[member]["pid"]
                                        birth = process_identity(pid) if pid is not None else None
                                        if birth is not None:
                                            members[member] = {"pid": pid, "birth": birth}
                                    candidate = {"schema_version": 1, "token": uuid.uuid4().hex, "services": sorted(names), "phase": "held",
                                                 "origin_boot_id": boot, "processes": members}
                                    persist_maintenance(candidate)
                                    maintenance = candidate
                                else:
                                    require(maintenance and maintenance["phase"] in {"completed", "aborted"})
                                    try:
                                        maintenance_file.unlink()
                                        sync_directory(maintenance_file.parent)
                                    except OSError as error:
                                        raise MarkerWriteError("maintenance release durability unavailable") from error
                                    maintenance = None
                                dirty = True
                                emit({"event": "maintenance_changed", "enabled": bool(maintenance)})
                                continue
                            target = services[request["service"]]["child"]
                            text = request["line"]
                            require(isinstance(text, str) and "\n" not in text)
                            data = text.encode() + b"\n"
                            require(len(data) <= 4096 and target is not None)
                            os.write(target.stdin.fileno(), data)
                        except (ValueError, KeyError, TypeError, AssertionError, OSError):
                            emit({"event": "control_rejected"})
                        continue
                    try:
                        value = json.loads(line)
                    except (ValueError, UnicodeDecodeError):
                        value = {"event": "text", "text": line.decode(errors="replace")}
                    if not isinstance(value, dict):
                        value = {"event": "text", "text": line.decode(errors="replace")}
                    state = services[name]
                    if kind == "stdout" and value.get("event") == "service_health" and state["health"] is not None:
                        state["health"].accept(value, time.monotonic())
                        dirty = True
                    if kind == "stdout" and name == reset_owner and value.get("event") == "factory_reset" and maintenance and maintenance["phase"] == "quiesced" and value.get("token") == maintenance["token"] and value.get("outcome") in {"completed", "aborted"}:
                        candidate = dict(maintenance, phase=value["outcome"])
                        persist_maintenance(candidate)
                        maintenance = candidate
                        dirty = True
                    component = state["health"].component if state["health"] is not None else name
                    if kind == "stdout" and value.get("event") == STARTUP_EVENTS.get(component):
                        state["startup"] = startup_receipt(value.get("startup"), component)
                        dirty = True
                    if kind == "stdout" and value.get("event") in {"listening", "connector_ready"}:
                        faults = value.get("archive_faults", 0)
                        state["ready"] = type(faults) is int and faults == 0
                        dirty = True
                    if kind == "stdout" and value.get("event") == "runtime_config_status":
                        fields = ("desired_revision", "active_revision", "applied", "failures", "recoveries")
                        valid = all(type(value.get(field)) is int and 0 <= value[field] <= 18446744073709551615 for field in fields)
                        state["status"] = {field: value[field] for field in fields} if valid else {}
                        state["ready"] = valid and value["active_revision"] > 0 and (value["applied"] > 0 or value["recoveries"] > 0)
                        dirty = True
                    if state["paused"] or state["terminating"] is not None:
                        state["ready"] = False
                    emit({"event": "service_output", "service": name, "data": value, "stream": kind})
    finally:
        for state in services.values():
            child = state["child"]
            if child is not None and child.poll() is None:
                child.terminate()
        for state in services.values():
            child = state["child"]
            if child is not None:
                try:
                    child.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)
        selector.close()


if __name__ == "__main__":
    run(sys.argv[1])
