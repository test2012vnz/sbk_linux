#!/usr/bin/env python3
"""Foreground lifecycle for SBK Edge Linux services."""

from collections import deque
from contextlib import ExitStack, contextmanager
import ctypes
import fcntl
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import resource
import select
import selectors
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time
import traceback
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
HORUS_SIGNED_MANAGER = Path("/usr/bin/sbk-edge-manager-config-lab")
HORUS_WAN_RUNTIME = Path("/usr/bin/sbk-edge-runtime-service")
HORUS_WAN_WEB = Path("/usr/bin/sbk-edge-horus-web")
HORUS_MANAGER_LOCK = Path("/run/horus/ota/manager-owner.lock")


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
                    "time_policy_store", "time_policy_epoch", "time_policy_generation", "time_policy_revision", "held_source_plan"})
            if "held_source_plan" in scope:
                require(self.component == "manager" and checks["owner_available"] is False)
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
                    width = 64 if key in ("hardware_sha256", "held_source_plan") else 32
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


NETWORK_CAPABILITIES = {"net_bind_service": 10, "net_admin": 12, "net_raw": 13}


def credentials(value, service, *, horus_web=False):
    require(isinstance(value, dict) and set(value) <= {"uid", "gid", "groups", "capabilities"})
    require(all(type(value.get(key)) is int and 0 < value[key] <= 2147483647 for key in ("uid", "gid")))
    groups = value.get("groups", [])
    require(isinstance(groups, list) and len(groups) <= 8 and all(type(group) is int and 0 < group <= 2147483647 for group in groups))
    require(len(set(groups)) == len(groups))
    caps = value.get("capabilities", [])
    require(isinstance(caps, list) and len(caps) <= len(NETWORK_CAPABILITIES) and
            all(isinstance(cap, str) and cap in NETWORK_CAPABILITIES for cap in caps))
    require(len(set(caps)) == len(caps) and (not caps or service == "net-agent" or
            (horus_web and service == "manager-web" and caps == ["net_bind_service"])))
    require(os.geteuid() == 0)
    return value


def enter_credentials(value, *, drop_bounding=False, umask=0o177):
    """Only in a single-threaded launcher child, before exec; errors abort exec."""
    library = ctypes.CDLL(None, use_errno=True)
    def prctl(option, argument):
        result = library.prctl(option, argument, 0, 0, 0)
        if result < 0:
            raise OSError(ctypes.get_errno(), "service privilege setup")
        return result
    capabilities = {NETWORK_CAPABILITIES[name] for name in value.get("capabilities", [])}
    mask = sum(1 << capability for capability in capabilities)
    if drop_bounding:
        last = int(Path("/proc/sys/kernel/cap_last_cap").read_text())
        require(0 <= last < 64)
        # PR_CAPBSET_READ. Abort exec if the parent cannot supply the configured set.
        require(all(capability <= last and prctl(23, capability) == 1 for capability in capabilities))
        for capability in range(last + 1):
            if capability not in capabilities:
                prctl(24, capability)  # PR_CAPBSET_DROP, before losing CAP_SETPCAP.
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
    for capability in capabilities:
        if library.prctl(47, 2, capability, 0, 0) != 0:  # PR_CAP_AMBIENT_RAISE
            raise OSError(ctypes.get_errno(), "service ambient capability")
    prctl(38, 1)  # PR_SET_NO_NEW_PRIVS
    os.umask(umask)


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
def deployment_owner(path, *, protected=False):
    descriptor = os.open(path, os.O_CREAT | os.O_RDWR | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
    try:
        entry = os.fstat(descriptor)
        require(stat.S_ISREG(entry.st_mode))
        if protected:
            require(entry.st_uid == 0 and entry.st_mode & 0o077 == 0 and entry.st_nlink == 1 and entry.st_size == 0)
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


def child_setup(parent, identity=None, *, drop_bounding=False, umask=0o177, config_bootstrap=False):
    if identity is not None:
        enter_credentials(identity, drop_bounding=drop_bounding, umask=umask)
    library = ctypes.CDLL(None, use_errno=True)
    if config_bootstrap:
        # Root needs filesystem read access and the one-way UID/GID drop.
        # The bounding set for exec excludes all network capabilities.
        keep = {1, 6, 7}  # DAC_OVERRIDE, SETGID, SETUID
        last = int(Path("/proc/sys/kernel/cap_last_cap").read_text())
        require(max(keep) <= last < 64)
        for capability in range(last + 1):
            if capability not in keep and library.prctl(24, capability, 0, 0, 0) != 0:
                os._exit(1)
        if library.prctl(47, 4, 0, 0, 0) != 0 or library.prctl(38, 1, 0, 0, 0) != 0:
            os._exit(1)
    if library.prctl(1, signal.SIGTERM, 0, 0, 0) != 0 or os.getppid() != parent:
        os._exit(1)


COW_PHASES = ("reserve", "hold", "prepare", "install", "activate")
CLONE_NEWNS = 0x00020000
MS_REC = 1 << 14
MS_PRIVATE = 1 << 18
COW_ROOT_MODE = {
    "reserve": ("--reserve-config-generation", "sbk.edge.rauc-config-reserve", "config_branch_reservations_ready"),
    "hold": ("--config-branch-write", "sbk.edge.rauc-config-branch-writer", "config_branch_writer_result"),
    "prepare": ("--config-branch-write", "sbk.edge.rauc-config-branch-writer", "config_branch_writer_result"),
    "install": ("--install-config-generation", "sbk.edge.rauc-config-install", "uboot_generation_installed"),
    "activate": ("--activate-config-generation", "sbk.edge.rauc-config-activation", "uboot_generation_activated"),
    "release": ("--config-branch-write", "sbk.edge.rauc-config-branch-writer", "config_branch_writer_result"),
    "release-fallback": ("--release-config-fallback", "sbk.edge.rauc-config-fallback-release", "config_branch_writer_result"),
}
COW_BROKER_READY = {
    "hold": "config_branch_writer_ready",
    "prepare": "config_branch_writer_ready",
    "activate": "config_branch_activation_ready",
    "release": "config_branch_writer_ready",
    "release-fallback": "config_branch_writer_ready",
}
COW_ENVIRONMENT = {"PATH": "/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL": "C"}
COW_ERRORS = (OSError, KeyError, TypeError, ValueError, subprocess.SubprocessError)
# Main's development CLI uses the ConfirmationPhase/Reason and TrialPhase wire
# values. Keep these meanings aligned with the C++ headers and golden fixture.
COW_MAIN_CONFIRMED_PHASE = 3
COW_MAIN_RECEIPT_VERIFIED = 12
COW_MAIN_RATE_LIMITED = 9
COW_MAIN_CONFIRMED_JOURNAL_PHASE = 3
COW_MAIN_MAX_CONFIRM_CALLS = 16
COW_MAIN_STATUS_FIELDS = {"event", "development_file_backend", "development_confirmation_channel", "install_authority",
                          "phase", "reason", "health", "stable_ms", "revision", "journal_phase", "operation",
                          "confirm_calls", "rollback_calls", "input_sequence", "owner_updater_pid"}
COW_MAIN_DIAGNOSTIC_LIMIT = 8


def report_cow_failure(error):
    # Exception messages can contain policy arguments. Report only static
    # supervisor locations so failures during cleanup are also diagnosable.
    frames = [{"function": frame.name, "line": frame.lineno}
              for frame in traceback.extract_tb(error.__traceback__)
              if frame.filename == __file__][-12:]
    print(json.dumps({"event": "config_cow_supervisor_failure", "error_type": type(error).__name__,
                      "frames": frames, "production_admission": False}), file=sys.stderr, flush=True)


def report_cow_confirmation_timing(value):
    """Bounded diagnostic only; never a terminal result or a grant."""
    try:
        require(set(value) == {"event", "version", "operation", "issued_ms", "deadline_ms", "entered_monotonic_ms",
                               "total_elapsed_us", "unwinding", "truncated", "stages", "native_authority"})
        require(value["event"] == "uboot_confirmation_timing" and type(value["version"]) is int and value["version"] == 1
                and valid_token(value["operation"]) and value["native_authority"] is False)
        for key in ("issued_ms", "deadline_ms", "entered_monotonic_ms", "total_elapsed_us"):
            require(type(value[key]) is int and 0 <= value[key] < 2**63)
        require(type(value["unwinding"]) is bool and type(value["truncated"]) is bool)
        stages = value["stages"]
        require(isinstance(stages, list) and 1 <= len(stages) <= 16)
        allowed = {"enter", "leave", "readers_ready", "health_ready", "plan_enter", "plan_durable", "intent_readers_ready", "receipt_readers_ready",
                   "intent_durable", "receipt_durable", "mark_enter", "grant_enter", "grant_readers_ready", "grant_health_ready",
                   "mark_return", "last_good", "await_storage_inspect"}
        previous = 0
        for row in stages:
            require(isinstance(row, dict) and set(row) == {"stage", "elapsed_us"} and row["stage"] in allowed
                    and type(row["elapsed_us"]) is int and previous <= row["elapsed_us"] <= value["total_elapsed_us"])
            previous = row["elapsed_us"]
        diagnostic = dict(value, event="config_cow_confirmation_timing", production_admission=False)
        print(json.dumps(diagnostic, separators=(",", ":")), flush=True)
        return True
    except (OSError, KeyError, TypeError, ValueError):
        return False


def cow_path(value):
    require(isinstance(value, str) and 1 <= len(value) <= 1024 and "\0" not in value)
    path = Path(value)
    require(path.is_absolute() and path != Path("/") and str(path) == value and ".." not in path.parts)
    return path


def protected_cow_file(value, *, executable=False):
    path = cow_path(value)
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC
    directory = os.open("/", flags | os.O_DIRECTORY)
    try:
        for part in path.parts[1:-1]:
            child = os.open(part, flags | os.O_DIRECTORY, dir_fd=directory)
            os.close(directory)
            directory = child
            entry = os.fstat(directory)
            require(entry.st_uid == 0 and entry.st_mode & 0o022 == 0)
        with os.fdopen(os.open(path.name, flags | os.O_NONBLOCK, dir_fd=directory), "rb") as file:
            entry = os.fstat(file.fileno())
            require(stat.S_ISREG(entry.st_mode) and entry.st_uid == 0 and entry.st_mode & 0o022 == 0 and entry.st_nlink == 1)
            if executable:
                require(entry.st_mode & 0o100 != 0)
                return path
            limit = 256 * 1024
            data = file.read(limit + 1)
            current = os.fstat(file.fileno())
            require(len(data) == entry.st_size <= limit and
                    (current.st_size, current.st_mtime_ns, current.st_ctime_ns) ==
                    (entry.st_size, entry.st_mtime_ns, entry.st_ctime_ns))
    finally:
        os.close(directory)
    return data


def cow_json(data):
    def unique(pairs):
        result = dict(pairs)
        require(len(result) == len(pairs))
        return result
    value = json.loads(data, object_pairs_hook=unique)
    require(isinstance(value, dict))
    return value


def production_metadata(value, uid, gid, mode, *, directory=False):
    path = cow_path(value)
    for parent in reversed(path.parents):
        metadata = parent.lstat()
        require(stat.S_ISDIR(metadata.st_mode) and metadata.st_uid in (0, uid) and not metadata.st_mode & 0o022)
    metadata = path.lstat()
    require((stat.S_ISDIR(metadata.st_mode) if directory else stat.S_ISREG(metadata.st_mode) and metadata.st_nlink == 1)
            and (metadata.st_uid, metadata.st_gid, stat.S_IMODE(metadata.st_mode)) == (uid, gid, mode))
    return path


WAN_BOOT_GUARD_TABLE = "sbk_wan_boot_guard"
WAN_BOOT_GUARD_OWNER = "sbk-net-agent-boot-closed-v1"


def production_guard_order(row):
    kind, fields = next(iter(row.items()))
    return {"table": 0, "chain": 1, "rule": 2}[kind], fields.get("chain", fields.get("name", ""))


def production_guard_namespace(spec):
    require(isinstance(spec, dict) and set(spec) == {"device", "inode"})
    for value in spec.values():
        require(type(value) is int and 0 < value < 2**64)
    running = os.stat("/proc/self/ns/net")
    initial = os.stat("/proc/1/ns/net")
    planned = (spec["device"], spec["inode"])
    require((running.st_dev, running.st_ino) == planned and (initial.st_dev, initial.st_ino) != planned)


def production_boot_guard_model(*, owned=False):
    table = WAN_BOOT_GUARD_TABLE
    hooks = {"input": "iifname", "forward": None, "output": "oifname"}
    priority = -350
    properties = {"family": "inet", "name": table}
    batch = []
    if owned:
        batch.append(f"delete table inet {table}")
        batch.append(f'create table inet {table} {{ comment "{WAN_BOOT_GUARD_OWNER}"; }}')
        properties["comment"] = WAN_BOOT_GUARD_OWNER
    else:
        batch.append(f"create table inet {table}")
    expected = [{"table": properties}]
    for name, field in hooks.items():
        batch.append(f"add chain inet {table} {name} {{ type filter hook {name} priority {priority}; policy drop; }}")
        expected.append({"chain": {"family": "inet", "table": table, "name": name, "type": "filter",
            "hook": name, "prio": priority, "policy": "drop"}})
        if field:
            batch.append(f'add rule inet {table} {name} {field} "lo" accept')
            expected.append({"rule": {"family": "inet", "table": table, "chain": name, "expr": [
                {"match": {"op": "==", "left": {"meta": {"key": field}}, "right": "lo"}}, {"accept": None}]}})
    return "\n".join(batch) + "\n", sorted(expected, key=production_guard_order)


def install_production_boot_guard(spec):
    # The same drop-only policy persists after either owner exits.
    production_guard_namespace(spec)
    nft = Path("/usr/sbin/nft")
    protected_cow_file(str(nft), executable=True)
    batch, boot = production_boot_guard_model()
    _, owned = production_boot_guard_model(owned=True)
    options = {"env": COW_ENVIRONMENT, "timeout": 3, "stderr": subprocess.DEVNULL}
    subprocess.run([nft, "-f", "-"], input=batch.encode(), stdout=subprocess.DEVNULL, **options)
    readback_limit = 8192

    def cap_readback():
        resource.setrlimit(resource.RLIMIT_FSIZE, (readback_limit + 1, readback_limit + 1))

    with tempfile.TemporaryFile() as readback:
        result = subprocess.run([nft, "-j", "-s", "-n", "list", "table", "inet", WAN_BOOT_GUARD_TABLE], stdout=readback,
                                preexec_fn=cap_readback, **options)
        readback.seek(0)
        data = readback.read(readback_limit + 1)
    require(result.returncode == 0 and len(data) <= readback_limit)
    entries = cow_json(data)["nftables"]
    require(isinstance(entries, list) and len(entries) == len(boot) + 1 and set(entries[0]) == {"metainfo"})
    cleaned = []
    for entry in entries[1:]:
        require(isinstance(entry, dict) and len(entry) == 1)
        member, fields = next(iter(entry.items()))
        require(isinstance(fields, dict))
        cleaned.append({member: {key: value for key, value in fields.items() if key != "handle"}})
    # nft may print all chains first or interleave each chain and its rules.
    # Stable ordering preserves rule order inside any one chain.
    require(sorted(cleaned, key=production_guard_order) in (boot, owned))
    production_guard_namespace(spec)


def production_backend_settings(raw, identity, bin_dir):
    require(isinstance(raw, dict))
    physical = "physical_roles" in raw
    fields = {"tag", "resolver_directory", "dhcp_client", "vici"}
    require(set(raw) == fields | ({"physical_roles"} if physical else {"upstream_pid", "upstream_index"}))
    require(valid_token(raw["tag"]) and set(identity["capabilities"]) == {"net_admin", "net_raw", "net_bind_service"})
    if physical:
        roles = raw["physical_roles"]
        require(isinstance(roles, dict) and set(roles) == {"wan", "lan"} and roles["wan"] != roles["lan"] and
                all(isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9_-]{0,63}", value) for value in roles.values()))
    else:
        for value in (raw["upstream_pid"], raw["upstream_index"]):
            require(type(value) is int and 1 < value <= 2147483647)
    production_metadata(raw["resolver_directory"], identity["uid"], identity["gid"], 0o700, directory=True)
    for binary in (raw["dhcp_client"], str(bin_dir.parent / "libexec/sbk-edge/dhcp-event")):
        program = protected_cow_file(binary, executable=True)
        require(program.lstat().st_mode & 0o6000 == 0)
    vici = raw["vici"]
    require(isinstance(vici, dict) and set(vici) == {"pid", "socket", "certificate", "authority", "credential_ref", "trust_ref", "interface_id"})
    require(type(vici["pid"]) is int and 1 < vici["pid"] <= 2147483647 and vici["pid"] != raw.get("upstream_pid") and
            type(vici["interface_id"]) is int and 0 < vici["interface_id"] < 2**32)
    for name in ("credential_ref", "trust_ref"):
        value = vici[name]
        require(isinstance(value, str) and 0 < len(value) <= 64 and all(char in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-" for char in value))
    for name in ("certificate", "authority"):
        production_metadata(vici[name], 0, 0, 0o644)
    require(cow_path(vici["certificate"]) != cow_path(vici["authority"]))
    endpoint = cow_path(vici["socket"])
    production_metadata(str(endpoint.parent), 0, identity["gid"], 0o750, directory=True)
    observed = endpoint.lstat()
    require(stat.S_ISSOCK(observed.st_mode) and observed.st_uid == 0 and observed.st_gid == identity["gid"] and
            stat.S_IMODE(observed.st_mode) == 0o660)


def production_backend_handoff(owners, spec, raw, bin_dir):
    def open_namespace(pid):
        descriptor = os.open(f"/proc/{pid}/ns/net", os.O_RDONLY | os.O_CLOEXEC)
        owners.callback(os.close, descriptor)
        stamp = os.fstat(descriptor)
        return descriptor, (stamp.st_dev, stamp.st_ino)

    init, init_ns = open_namespace(1)
    target = (spec["device"], spec["inode"])
    require(init_ns != target)
    upstream = None
    if "physical_roles" not in raw:
        upstream, upstream_ns = open_namespace(raw["upstream_pid"])
        require(len({init_ns, upstream_ns, target}) == 3)
    server = raw["vici"]["pid"]
    birth = process_identity(server)
    require(birth is not None)
    daemon = os.pidfd_open(server)
    owners.callback(os.close, daemon)
    _, daemon_ns = open_namespace(server)
    status = Path(f"/proc/{server}/status").read_text()
    uid = next((line.split()[1:3] for line in status.splitlines() if line.startswith("Uid:")), None)
    require(daemon_ns == target and process_identity(server) == birth and uid == ["0", "0"])
    backend = dict(raw, init_fd=init, init_device=init_ns[0], init_inode=init_ns[1], daemon_fd=daemon,
                   dhcp_hook=str(bin_dir.parent / "libexec/sbk-edge/dhcp-event"))
    if upstream is None:
        return backend, (init, daemon)
    return dict(backend, upstream_fd=upstream), (init, upstream, daemon)


def physical_ethernet_link(index, name, address):
    entry = Path("/sys/class/net") / name
    try:
        if (int((entry / "ifindex").read_text()) != index or int((entry / "iflink").read_text()) != index or
                (entry / "address").read_text().strip() != address or (entry / "master").exists() or
                (entry / "wireless").exists() or (entry / "phy80211").exists()):
            return None
        device = (entry / "device").resolve(strict=True)
        bus = (device / "subsystem").resolve(strict=True).name
        if (bus not in {"platform", "pci"} or not device.is_relative_to("/sys/devices") or
                device.is_relative_to("/sys/devices/virtual") or
                not re.fullmatch(r"[A-Za-z0-9:_.-]{1,128}", device.name) or
                (entry / "device").resolve(strict=True) != device or socket.if_nametoindex(name) != index):
            return None
    except (OSError, ValueError, RuntimeError):
        return None
    return {"ifindex": index, "name": name, "mac": address, "bus": bus, "device": device.name}


def physical_port_evidence(hardware):
    ports = hardware.get("ethernet_ports")
    require(isinstance(ports, list) and len(ports) == 2)
    visible = socket.if_nameindex()
    require(len(visible) <= 256)
    links = []
    for index, name in visible:
        if not re.fullmatch(r"[A-Za-z0-9_.-]{1,15}", name) or name in {".", ".."}:
            continue
        entry = Path("/sys/class/net") / name
        try:
            if int((entry / "ifindex").read_text()) == index and (entry / "type").read_text().strip() == "1":
                links.append((index, name, (entry / "address").read_text().strip()))
        except (OSError, ValueError):
            continue

    evidence = []
    for port in ports:
        require(isinstance(port, dict) and port.get("required") is True and
                isinstance(port.get("id"), str) and re.fullmatch(r"[a-z][a-z0-9_-]{0,63}", port["id"]) and
                isinstance(port.get("match"), dict) and len(port["match"]) == 1)
        kind, selector = next(iter(port["match"].items()))
        require(kind in {"name", "mac_address"} and isinstance(selector, str))
        selected = [link for link in links if (link[1] == selector if kind == "name" else link[2] == selector.lower())]
        if len(selected) != 1:
            raise ValueError("physical Ethernet selector missing or ambiguous")
        index, name, address = selected[0]
        if (not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", address) or address == "00:00:00:00:00:00" or
                int(address[:2], 16) & 1 or sum(link[2] == address for link in links) != 1):
            raise ValueError("physical Ethernet MAC missing or ambiguous")
        binding = physical_ethernet_link(index, name, address)
        if binding is None:
            raise ValueError("physical Ethernet device not verified")
        evidence.append(dict(binding, id=port["id"]))
    if (len({item["id"] for item in evidence}) != 2 or len({item["ifindex"] for item in evidence}) != 2 or
            len({(item["bus"], item["device"]) for item in evidence}) != 2):
        raise ValueError("physical Ethernet roles must use distinct ports")
    return evidence


@contextmanager
def production_guard_handoff(spec, hardware, backend=None, *, physical_probe=False, web_interface=None):
    startup = protected_cow_file(hardware).decode("utf-8")
    _, before = production_boot_guard_model()
    transaction, after = production_boot_guard_model(owned=True)
    document = {"namespace": spec, "before": before, "after": after, "takeover": transaction, "hardware": startup}
    if backend is not None:
        document["backend"] = backend
    roles = backend.get("physical_roles") if backend is not None else None
    require(not physical_probe or backend is None)
    if physical_probe or roles is not None:
        production_guard_namespace(spec)
        pins = physical_port_evidence(cow_json(startup))
        if roles is not None:
            interfaces = {port["id"]: port["name"] for port in pins}
            require(set(interfaces) == set(roles.values()) and interfaces[roles["lan"]] == web_interface)
        document["physical_ports"] = pins
        production_guard_namespace(spec)
    payload = json.dumps(document, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    require(len(payload) <= 288 * 1024)
    fd = os.memfd_create("sbk-wan-guard", os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING)
    try:
        require(os.write(fd, payload) == len(payload))
        fcntl.fcntl(fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW | fcntl.F_SEAL_SEAL)
        yield fd
    finally:
        os.close(fd)


def production_deployment(path, bin_dir, *, wan=False):
    require(os.geteuid() == 0)
    config = cow_json(protected_cow_file(path))
    fields = {"schema_version", "status_file", "services"}
    op03 = "op03" in config
    if op03:
        require(not wan and config["op03"] is True)
        fields.add("op03")
    horus_bundle = "horus_wan_bundle" in config
    if wan and "boot_network_guard" in config:
        fields.add("boot_network_guard")
        production_guard_namespace(config["boot_network_guard"])
        if "wan_backend" in config:
            fields.add("wan_backend")
        if "wan_physical_probe" in config:
            require(config["wan_physical_probe"] is True and "wan_backend" not in config)
            fields.add("wan_physical_probe")
        if horus_bundle and fields.intersection({"wan_backend", "wan_physical_probe"}):
            require(config["horus_wan_bundle"] is True and bin_dir == HORUS_WAN_RUNTIME.parent)
            fields.add("horus_wan_bundle")
    require(set(config) == fields and
            type(config["schema_version"]) is int and config["schema_version"] == (2 if wan else 1))
    services = config["services"]
    expected = {"runtime": ("sbk-edge-runtime-production", "--hardware-config", "--ipc-config"),
                "manager-web": ("sbk-edge-manager-web", "--config")}
    require(isinstance(services, list))
    mx05 = not wan and not op03 and any(isinstance(item, dict) and item.get("id") == "manager-config" for item in services)
    if op03:
        expected["manager-config"] = ("sbk-edge-manager-config", "--op03-config")
    if mx05:
        expected["manager-config"] = ("sbk-edge-manager-config", "--mx05-config")
    if wan:
        expected.update({"manager-config": ("sbk-edge-manager-config", "--config"),
                         "net-agent": ("sbk-edge-net-agent", "--config")})
    if horus_bundle:
        expected.update({"runtime": (HORUS_WAN_RUNTIME.name, "--horus-wan-ports"),
                         "manager-web": (HORUS_WAN_WEB.name, "--config"),
                         "manager-config": (HORUS_SIGNED_MANAGER.name, "--config")})
    require(len(services) == len(expected))
    by_name = {}
    paths = {}
    horus_wan = False
    for item in services:
        require(isinstance(item, dict) and set(item) == {"id", "command", "credentials"})
        name = item["id"]
        require(name in expected and name not in by_name)
        by_name[name] = credentials(item["credentials"], name, horus_web=horus_bundle)
        executable, *flags = expected[name]
        command = item["command"]
        if horus_bundle and name == "runtime":
            require(isinstance(command, list) and len(command) == 4 and command[1:2] == flags)
            arguments = command[2:]
        else:
            require(isinstance(command, list) and len(command) == 1 + 2 * len(flags) and command[1::2] == flags)
            arguments = command[2::2]
        program_path = cow_path(command[0])
        if wan and name == "manager-config" and program_path == HORUS_SIGNED_MANAGER:
            require(bin_dir == HORUS_SIGNED_MANAGER.parent and ("wan_backend" in config or "wan_physical_probe" in config))
            horus_wan = True
        else:
            require(program_path == bin_dir / executable)
        program = protected_cow_file(command[0], executable=True)
        if wan:
            require(program.lstat().st_mode & 0o6000 == 0)
        paths[name] = [str(cow_path(value)) for value in arguments]
    runtime, manager = by_name["runtime"], by_name["manager-web"]
    require(len({identity["uid"] for identity in by_name.values()}) == len(by_name) and
            len({identity["gid"] for identity in by_name.values()}) == len(by_name) and not runtime.get("groups"))
    manager_groups = [runtime["gid"]]
    if op03:
        owner = by_name["manager-config"]
        manager_groups.append(owner["gid"])
        require(not owner.get("groups"))
    if mx05:
        owner = by_name["manager-config"]
        manager_groups.append(owner["gid"])
        require(owner.get("groups") == [runtime["gid"]])
    if wan:
        owner, agent = by_name["manager-config"], by_name["net-agent"]
        manager_groups.append(owner["gid"])
        require(not owner.get("groups") and agent.get("groups") == [owner["gid"]] and
                "net_admin" in agent.get("capabilities", []))
        if "wan_physical_probe" in config:
            require(agent["capabilities"] == ["net_admin"])
    require(manager.get("groups") == manager_groups)
    if horus_bundle:
        require(horus_wan and manager.get("capabilities") == ["net_bind_service"])

    status = cow_path(config["status_file"])
    production_metadata(str(status.parent), 0, 0, 0o700, directory=True)
    status_files = [status, status.with_name(status.name + ".new"), status.with_name(status.name + ".lock")]
    require(cow_path(path) not in status_files)
    for file in status_files:
        if os.path.lexists(file):
            production_metadata(str(file), 0, 0, 0o600)

    hardware, ipc = paths["runtime"]
    if horus_bundle:
        protected_cow_file(hardware)
    else:
        production_metadata(hardware, runtime["uid"], runtime["gid"], 0o600)
    ipc = production_metadata(ipc, runtime["uid"], runtime["gid"], 0o600)
    web = production_metadata(paths["manager-web"][0], manager["uid"], manager["gid"], 0o600)
    production_metadata(str(web.parent / "work"), manager["uid"], manager["gid"], 0o700, directory=True)
    ipc_config = read_json_file(ipc, 16 * 1024)
    web_config = read_json_file(web, 16 * 1024)
    client = web_config["runtime"]
    source = "linux_observer" if horus_bundle else "production_runtime"
    require((ipc_config["schema_version"] == 1 or (mx05 and ipc_config["schema_version"] == 2)) and
            client["capabilities_source"] == ("production_uart" if ipc_config["schema_version"] == 2 else source) and
            ipc_config["endpoint_directory"] == client["endpoint_directory"] and
            ipc_config["resource_profile"] == client["resource_profile"] and
            ("mx05" in web_config) == mx05 and ("op03" in web_config) == op03 and "ota_upload" not in web_config)
    if horus_bundle:
        require(client["resource_profile"] == "low_memory_256_mib" and web_config["listen_port"] == 443 and
                "web_file" not in web_config and "lan" in web_config)
    production_metadata(ipc_config["endpoint_directory"], runtime["uid"], runtime["gid"], 0o750, directory=True)
    for identity, values in (
        (runtime, (ipc_config["secret_key_file"], ipc_config["manager_public_key_file"])),
        (manager, (client["secret_key_file"], client["public_key_file"], client["server_key_file"])),
    ):
        for value in values:
            key_file = production_metadata(value, identity["uid"], identity["gid"], 0o600)
            production_metadata(str(key_file.parent), identity["uid"], identity["gid"], 0o700, directory=True)
    web_files = ("tls_key_file", "auth_file", "tls_cert_file")
    if not horus_bundle:
        web_files += ("web_file",)
    for key in web_files:
        mode = 0o644 if key in ("tls_cert_file", "web_file") else 0o600
        production_metadata(web_config[key], manager["uid"], manager["gid"], mode)
    if mx05:
        production_mx05(paths["manager-config"][0], by_name, web_config, ipc_config)
    else:
        require("telemetry_public_key_file" not in ipc_config)
    if op03:
        production_op03(paths["manager-config"][0], by_name, web_config, ipc_config["endpoint_directory"])
    if wan:
        production_wan_ipc(paths, by_name, web_config, ipc_config["endpoint_directory"],
                           guard="boot_network_guard" in config, managed="wan_backend" in config,
                           horus=horus_wan, runtime_hardware=hardware if horus_bundle else None)
        if "wan_backend" in config:
            production_backend_settings(config["wan_backend"], by_name["net-agent"], bin_dir)
    return config


def production_op03(path, identities, web, runtime_endpoint):
    owner = identities["manager-config"]
    manager = identities["manager-web"]
    startup = production_metadata(path, 0, owner["gid"], 0o640)
    config = cow_json(protected_cow_file(str(startup)))
    require(set(config) == {"schema_version", "hardware_config", "store", "binding", "board_id", "socket", "web_uid"} and
            type(config["schema_version"]) is int and config["schema_version"] == 1 and
            type(config["web_uid"]) is int and config["web_uid"] == manager["uid"] and
            isinstance(config["board_id"], str) and re.fullmatch(r"[0-9a-f]{32}", config["board_id"]) is not None and
            config["board_id"] != "0" * 32 and isinstance(config["binding"], str) and
            re.fullmatch(r"[a-z0-9_-]{1,32}", config["binding"]) is not None)
    client = web["op03"]
    require(web["listen_port"] == 443 and "lan" in web and isinstance(client, dict) and
            set(client) == {"socket", "manager_uid"} and type(client["manager_uid"]) is int and
            client["manager_uid"] == owner["uid"])
    socket_path = cow_path(config["socket"])
    endpoint = production_metadata(str(socket_path.parent), owner["uid"], owner["gid"], 0o750, directory=True)
    store = production_metadata(config["store"], owner["uid"], owner["gid"], 0o700, directory=True)
    hardware = production_metadata(config["hardware_config"], 0, owner["gid"], 0o640)
    protected_cow_file(str(hardware))
    require(cow_path(client["socket"]) == socket_path and len(os.fsencode(socket_path)) < 108 and
            endpoint != cow_path(runtime_endpoint) and endpoint != store and
            store not in endpoint.parents and endpoint not in store.parents)
    lock = socket_path.with_name(socket_path.name + ".lock")
    if os.path.lexists(lock):
        production_metadata(str(lock), owner["uid"], owner["gid"], 0o600)
    if os.path.lexists(socket_path):
        metadata = socket_path.lstat()
        require(stat.S_ISSOCK(metadata.st_mode) and
                (metadata.st_uid, metadata.st_gid, stat.S_IMODE(metadata.st_mode)) == (owner["uid"], owner["gid"], 0o660))


def production_mx05(startup_path, identities, web, runtime_ipc):
    owner, manager, runtime = (identities[name] for name in ("manager-config", "manager-web", "runtime"))
    startup_path = production_metadata(startup_path, 0, owner["gid"], 0o640)
    startup = cow_json(protected_cow_file(str(startup_path)))
    require(set(startup) == {"schema_version", "mx05", "ipc"} and type(startup["schema_version"]) is int and
            startup["schema_version"] == 1)
    alarms, server = startup["mx05"], startup["ipc"]
    client_fields = {"endpoint_directory", "secret_key_file", "public_key_file", "server_key_file"}
    require(isinstance(alarms, dict) and set(alarms) == {"store", "web_actors", "telemetry"})
    require(isinstance(server, dict) and set(server) == {"endpoint_directory", "secret_key_file", "web_public_key_file"})
    telemetry, web_client, actors = alarms["telemetry"], web["mx05"], alarms["web_actors"]
    require(all(isinstance(client, dict) and set(client) == client_fields for client in (telemetry, web_client)))
    require(isinstance(actors, dict) and 1 <= len(actors) <= 16 and
            all(1 <= len(account) <= 64 and account.isascii() and
                all(character in "abcdefghijklmnopqrstuvwxyz0123456789_-" for character in account) and
                type(actor) is int and 0 < actor <= 0xffffffff for account, actor in actors.items()) and
            len(set(actors.values())) == len(actors))

    endpoint = production_metadata(server["endpoint_directory"], owner["uid"], owner["gid"], 0o750, directory=True)
    source = production_metadata(telemetry["endpoint_directory"], runtime["uid"], runtime["gid"], 0o750, directory=True)
    runtime_endpoint = cow_path(runtime_ipc["endpoint_directory"])
    native = "telemetry_public_key_file" in runtime_ipc
    require(cow_path(web_client["endpoint_directory"]) == endpoint and endpoint not in (source, runtime_endpoint) and
            (source == runtime_endpoint) == native and (native or "lan" not in web))

    def private_key(value, identity):
        key = production_metadata(value, identity["uid"], identity["gid"], 0o600)
        production_metadata(str(key.parent), identity["uid"], identity["gid"], 0o700, directory=True)
        return key

    keys = [private_key(server[field], owner) for field in ("secret_key_file", "web_public_key_file")]
    for client, identity in ((telemetry, owner), (web_client, manager)):
        keys.extend(private_key(client[field], identity) for field in client_fields - {"endpoint_directory"})
    if native:
        def public_key(path):
            with cow_path(path).open("rb") as stream:
                key = stream.read(41)
            require(len(key) == 40)
            return key

        key = private_key(runtime_ipc["telemetry_public_key_file"], runtime)
        require(runtime_ipc["resource_profile"] == "low_memory_256_mib" and
                type(runtime_ipc["polling_revision"]) is int and 0 < runtime_ipc["polling_revision"] <= 0xffffffffffffffff and
                key != cow_path(runtime_ipc["manager_public_key_file"]) and
                public_key(str(key)) == public_key(telemetry["public_key_file"]) and
                public_key(telemetry["server_key_file"]) == public_key(web["runtime"]["server_key_file"]))
        for field in ("polling_config_file", "polling_catalog_file"):
            config = production_metadata(runtime_ipc[field], 0, runtime["gid"], 0o640)
            protected_cow_file(str(config))
        keys.append(key)
    require(len(set(keys)) == len(keys))

    store = cow_path(alarms["store"])
    production_metadata(str(store.parent), owner["uid"], owner["gid"], 0o700, directory=True)
    require(store.parent not in {endpoint, source, *(key.parent for key in keys)})
    for path in (store, store.with_name(store.name + ".lock"), store.with_name(store.name + "-journal")):
        if os.path.lexists(path):
            production_metadata(str(path), owner["uid"], owner["gid"], 0o600)


def production_wan_ipc(paths, identities, web, runtime_endpoint, *, guard=False, managed=False, horus=False,
                       runtime_hardware=None):
    owner = identities["manager-config"]
    agent = identities["net-agent"]
    manager = identities["manager-web"]
    owner_config = production_metadata(str(paths["manager-config"][0]), 0, 0, 0o600)
    agent_config = production_metadata(str(paths["net-agent"][0]), 0, agent["gid"], 0o640)
    startup = cow_json(protected_cow_file(str(owner_config)))
    startup_fields = {"schema_version", "hardware_config", "store", "config_branches", "ipc"}
    if guard and "root_wan_archive" in startup:
        startup_fields.add("root_wan_archive")
        archive = startup["root_wan_archive"]
        require(isinstance(archive, dict) and set(archive) == {"partition", "mount", "uuid"})
        cow_path(archive["mount"])
        require(isinstance(archive["uuid"], str) and str(uuid.UUID(archive["uuid"])) == archive["uuid"])
    if "wan_journal_root" in startup:
        require(managed and "root_wan_archive" in startup_fields)
        startup_fields.add("wan_journal_root")
        production_metadata(startup["wan_journal_root"], 0, 0, 0o755, directory=True)
        lan = web["lan"]
        require(isinstance(lan, dict) and set(lan) == {"address", "interface"} and
                str(ipaddress.IPv4Address(lan["address"])) == lan["address"])
    if horus and "factory_wan_baseline_sha256" in startup:
        baseline = startup["factory_wan_baseline_sha256"]
        require("wan_journal_root" in startup_fields and isinstance(baseline, str) and
                len(baseline) == 64 and all(digit in "0123456789abcdef" for digit in baseline) and int(baseline, 16) != 0)
        startup_fields.add("factory_wan_baseline_sha256")
    require(set(startup) == startup_fields and
            type(startup["schema_version"]) is int and startup["schema_version"] == 1)
    branches = startup["config_branches"]
    require(isinstance(branches, dict) and all(type(branches.get(field)) is int and branches[field] == owner[field]
                                               for field in ("uid", "gid")))
    if horus:
        boot_policy = branches.get("boot_policy")
        require((not managed or "wan_journal_root" in startup) and isinstance(boot_policy, dict) and
                boot_policy.get("backend") == "horus-emmc-misc-v1")
    hardware = cow_path(startup["hardware_config"])
    if runtime_hardware is not None:
        require(hardware == Path(runtime_hardware))
    cow_path(startup["store"])
    owner_ipc = startup["ipc"]
    require(isinstance(owner_ipc, dict) and set(owner_ipc) == {"endpoint_directory", "secret_key_file", "peers"})
    endpoint = cow_path(owner_ipc["endpoint_directory"])
    require(endpoint != cow_path(runtime_endpoint))
    production_metadata(str(endpoint), owner["uid"], owner["gid"], 0o750, directory=True)
    peers = owner_ipc["peers"]
    agent_settings = cow_json(protected_cow_file(str(agent_config)))
    require(set(agent_settings) == {"ipc"})
    agent_ipc = agent_settings["ipc"]
    roles = {"network_read": (manager, web["network_read"]), "wan_write": (manager, web["wan_write"]),
             "network_owner": (agent, agent_ipc)}
    require(isinstance(peers, dict) and peers.keys() == roles.keys())

    def private_key(value, identity):
        file = production_metadata(value, identity["uid"], identity["gid"], 0o600)
        production_metadata(str(file.parent), identity["uid"], identity["gid"], 0o700, directory=True)
        return file

    key_paths = {private_key(owner_ipc["secret_key_file"], owner)}
    for role, (identity, client) in roles.items():
        require(isinstance(client, dict) and set(client) == {"endpoint_directory", "secret_key_file", "public_key_file", "server_key_file"})
        require(cow_path(client["endpoint_directory"]) == endpoint)
        peer = private_key(peers[role], owner)
        secret = private_key(client["secret_key_file"], identity)
        public = private_key(client["public_key_file"], identity)
        server = private_key(client["server_key_file"], identity)
        require(len({peer, secret, public, server}) == 4 and not key_paths.intersection({peer, secret, public, server}))
        key_paths.update((peer, secret, public, server))


def production_startup(name, value):
    event = value.get("event")
    if name == "manager-config" and event == "production_config_listening" and value.get("wan_write_ready") is False:
        return {"listening": True, "wan_write_ready": False}
    if name == "manager-config" and event == "production_wan_baseline_verified":
        address, revision = value.get("lan_address"), value.get("revision")
        if isinstance(address, str) and len(address) <= 15 and type(revision) is int and 0 < revision < 2**64:
            try:
                if str(ipaddress.IPv4Address(address)) == address:
                    return {"listening": True, "wan_write_ready": True, "lan_address": address, "revision": revision}
            except ipaddress.AddressValueError:
                pass
    if name == "net-agent" and event == "production_net_agent_backend":
        if value.get("guard_owned") is True and value.get("dataplane_ready") is False:
            return {"managed_backend": True, "guard_owned": True, "dataplane_ready": False}
    if name == "net-agent" and event == "production_net_agent_status" and value.get("dataplane_ready") is False:
        if type(value.get("config_owner_available")) is bool:
            status = {"config_owner_available": value["config_owner_available"], "dataplane_ready": False}
            if value.get("guard_owned") is True:
                sample = value.get("ipv4_readback")
                if not isinstance(sample, dict) or set(sample) != {"revision", "lan_verified", "static_wan_verified"}:
                    return None
                revision = sample["revision"]
                if (any(type(sample[field]) is not bool for field in ("lan_verified", "static_wan_verified")) or
                        (revision is not None and (not status["config_owner_available"] or type(revision) is not int or not 0 < revision < 2**64)) or
                        (revision is None and (sample["lan_verified"] or sample["static_wan_verified"]))):
                    return None
                status.update(guard_owned=True, ipv4_readback=sample)
            if "physical_ports_verified" in value:
                physical = value["physical_ports_verified"]
                if (not status.get("guard_owned") or type(physical) is not bool or
                        (not physical and status["ipv4_readback"]["revision"] is not None)):
                    return None
                status["physical_ports_verified"] = physical
            return status
    if name == "manager-web" and event == "starting":
        port = value.get("port")
        if type(port) is int and 0 < port <= 65535:
            return {"started": True, "port": port}
    if name == "runtime" and event == "production_bootstrap_ready" and value.get("bootstrap_ready") is True:
        epoch, generation = value.get("runtime_epoch"), value.get("generation")
        if (isinstance(epoch, str) and len(epoch) == 32 and all(digit in "0123456789abcdef" for digit in epoch) and
                type(generation) is int and 0 < generation < 2**64 and value.get("ready_for_control") is False):
            return {"runtime_epoch": epoch, "generation": generation}
    return None


def cow_policy(path, value):
    data = json.dumps(value, ensure_ascii=True, allow_nan=False).encode() + b"\n"
    require(len(data) <= 256 * 1024)
    descriptor = os.open(path, os.O_WRONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_CREAT | os.O_EXCL, 0o400)
    with os.fdopen(descriptor, "wb") as file:
        file.write(data)
    return hashlib.sha256(data).hexdigest()


def cow_updater_receipt(value):
    """The inherited Main stdout is forwarded by Root; ACK is not this receipt."""
    if value.get("phase") != COW_MAIN_CONFIRMED_PHASE:
        return None
    require(set(value) == COW_MAIN_STATUS_FIELDS and value["event"] == "update_status" and
            value["development_file_backend"] is False and value["development_confirmation_channel"] is True and
            value["install_authority"] is False and valid_token(value["operation"]))
    for key in ("phase", "reason", "health", "stable_ms", "revision", "journal_phase", "confirm_calls",
                "rollback_calls", "input_sequence", "owner_updater_pid"):
        require(type(value[key]) is int and 0 <= value[key] < 2**64)
    require(value["phase"] == COW_MAIN_CONFIRMED_PHASE and value["journal_phase"] == COW_MAIN_CONFIRMED_JOURNAL_PHASE and
            value["revision"] > 0 and value["owner_updater_pid"] > 0 and
            value["confirm_calls"] <= COW_MAIN_MAX_CONFIRM_CALLS and value["rollback_calls"] == 0)
    if value["reason"] == COW_MAIN_RATE_LIMITED:
        # resume() can commit confirmed, then observe() publishes the retained
        # phase with a poll-backoff reason. Wait for the next verified read;
        # this transition is neither a receipt nor a malformed terminal.
        return None
    require(value["reason"] == COW_MAIN_RECEIPT_VERIFIED)
    # Heartbeat/input sequence changes cannot grow the terminal map or change
    # the receipt identity. No fields from caller health are authority here.
    return {key: value[key] for key in ("operation", "owner_updater_pid", "revision", "confirm_calls",
                                       "journal_phase", "phase", "reason")}


class CowPhase:
    """One set of children. Drain a Root actor to exit even if supervision fails."""
    def __init__(self, stopped):
        self.stopped = stopped
        self.selector = selectors.DefaultSelector()
        self.children = []
        self.events = {}
        self.confirmation_diagnostics = set()
        self.main_diagnostics = {}
        self.invalid = False

    def trace_main(self, child, value):
        numeric = ("phase", "reason", "journal_phase", "revision", "confirm_calls", "rollback_calls", "owner_updater_pid")
        flags = ("development_file_backend", "development_confirmation_channel", "install_authority")
        projected = {key: value.get(key) if type(value.get(key)) is int and 0 <= value[key] < 2**64 else None for key in numeric}
        projected.update({key: value.get(key) if type(value.get(key)) is bool else None for key in flags})
        projected["fields_match"] = set(value) == COW_MAIN_STATUS_FIELDS
        count, previous = self.main_diagnostics.get(child, (0, None))
        if previous == projected or count == COW_MAIN_DIAGNOSTIC_LIMIT:
            return
        self.main_diagnostics[child] = count + 1, projected
        print(json.dumps(dict(projected, event="config_cow_main_status", root_pid=child.pid,
                              native_authority=False, production_admission=False), separators=(",", ":")), flush=True)

    def start(self, command, *events, stdin=subprocess.DEVNULL, descriptors=()):
        require(not self.stopped())
        child = subprocess.Popen(command, stdin=stdin, stdout=subprocess.PIPE, start_new_session=True,
                                 env=COW_ENVIRONMENT, pass_fds=descriptors)
        self.children.append(child)
        self.selector.register(child.stdout, selectors.EVENT_READ, (child, events, bytearray()))
        return child

    def drain(self):
        for key, _ in self.selector.select(0.05):
            child, accepted, buffer = key.data
            data = os.read(key.fd, 16384)
            if not data:
                self.invalid |= bool(buffer)
                self.selector.unregister(key.fileobj)
                continue
            buffer.extend(data)
            if len(buffer) > 64 * 1024:
                self.invalid = True
                buffer.clear()
            while b"\n" in buffer:
                line, _, remainder = buffer.partition(b"\n")
                buffer[:] = remainder
                try:
                    value = cow_json(line)
                except (ValueError, UnicodeError):
                    continue  # Diagnostic lines have no phase authority.
                event = value.get("event")
                if event == "uboot_confirmation_timing" and child not in self.confirmation_diagnostics:
                    if report_cow_confirmation_timing(value):
                        self.confirmation_diagnostics.add(child)
                if event == "lab_failure":
                    reason = value.get("reason", "actor_failure")
                    if not isinstance(reason, str) or not 1 <= len(reason) <= 128 or any(
                            character not in "abcdefghijklmnopqrstuvwxyz0123456789_" for character in reason):
                        reason = "actor_failure"
                    print(json.dumps({"event": "config_cow_actor_failure", "pid": child.pid,
                                      "reason": reason, "production_admission": False}), flush=True)
                if isinstance(event, str) and event in accepted:
                    identity = child, event
                    if event == "update_status":
                        self.trace_main(child, value)
                        try:
                            value = cow_updater_receipt(value)
                        except (KeyError, TypeError, ValueError):
                            self.invalid = True
                            continue
                        if value is None:
                            continue
                        if identity in self.events:
                            self.invalid |= self.events[identity] != value
                            continue
                    if identity in self.events:
                        self.invalid = True
                    self.events[identity] = value

    def wait(self, child, event, deadline, *, live=()):
        events = (event,) if isinstance(event, str) else event
        while True:
            require(not self.invalid and not self.stopped() and time.monotonic() < deadline and
                    all(peer.poll() is None for peer in live))
            seen = [self.events[child, name] for name in events if (child, name) in self.events]
            if seen:
                require(len(seen) == 1)
                return seen[0]
            require(child.poll() is None or child.stdout.fileno() in self.selector.get_map())
            self.drain()

    def terminal(self, root, events, deadline, manager=None, *, exits=(0,)):
        while root.poll() is None or root.stdout.fileno() in self.selector.get_map():
            require(not self.invalid and not self.stopped() and time.monotonic() < deadline and
                    (manager is None or manager.poll() is None))
            self.drain()
        require(not self.invalid and not self.stopped() and root.returncode in exits and
                (manager is None or manager.poll() is None))
        results = [self.events[root, event] for event in events if (root, event) in self.events]
        require(len(results) == 1)
        return results[0]

    def close(self, root, manager):
        try:
            if root is not None:
                while root.poll() is None:
                    self.drain()
            if manager is not None and manager.stdin is not None:
                try:
                    manager.stdin.close()
                except BrokenPipeError:
                    pass
            if manager is not None and manager.poll() is None:
                manager.terminate()
                try:
                    manager.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    manager.kill()
                    manager.wait(timeout=3)
        finally:
            self.selector.close()
            for child in self.children:
                child.stdout.close()


def cow_manager_settings(template, policy, phase, descriptor=None, root_pid=None, *, prepare_descriptor=None):
    scope = policy["scope"]
    peers = policy["manager"]
    principal = {"peer_key": peers.get("manager_peer_key", peers["public_key"])}
    if "preflight_ready" in peers:
        principal["preflight_ready"] = peers["preflight_ready"]
    if phase in ("hold", "prepare", "release", "release-fallback"):
        handoff = {"root_writer": dict(scope, **principal, descriptor=descriptor, root_pid=root_pid)}
        if prepare_descriptor is not None:
            require(phase == "prepare" and prepare_descriptor > 2 and prepare_descriptor != descriptor)
            handoff["root_writer"]["prepare_descriptor"] = prepare_descriptor
    else:
        principal.update(actor_id=scope["actor_id"], plan_path=scope["plan_path"],
                         prepared_peer_key=peers.get("manager_prepared_peer_key", peers["prepared_public_key"]))
        handoff = {"root_install": principal} if phase == "install" else {
            "root_activation": dict(principal, descriptor=descriptor, root_pid=root_pid)}
    return dict(template, **handoff)


def cow_root_policy(policy):
    if "manager" not in policy:
        return policy
    # Manager reads its own owner-only public-key copies after dropping UID.
    # Root actors retain their existing client-key policy and strict schema.
    manager = {key: value for key, value in policy["manager"].items()
               if key not in ("manager_peer_key", "manager_prepared_peer_key", "preflight_ready")}
    return dict(policy, manager=manager)


def run_cow_phase(phase, policy, template, executable, manager_binary, work, stopped, *, before_root=None,
                  b8_startup=None, root_mode=None):
    mode, _, result_event = COW_ROOT_MODE[phase]
    ready_event = COW_BROKER_READY.get(phase)
    actor = CowPhase(stopped)
    root = manager = None
    root_path, manager_path = work / (phase + "-root.json"), work / (phase + "-manager.json")
    root_command = [executable, root_mode or mode, root_path]
    manager_command = [manager_binary, "run-config-cow", manager_path]
    start_deadline = time.monotonic() + 30
    stage = "launch"
    try:
        if ready_event:
            with ExitStack() as descriptors:
                def channel():
                    pair = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
                    for endpoint in pair:
                        descriptors.enter_context(endpoint)
                        endpoint.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
                    return pair

                left, right = channel()
                manager_fd, root_fd = right.fileno(), left.fileno()
                require(min(manager_fd, root_fd) > 2)
                manager_fds, root_fds = (manager_fd,), (root_fd,)
                prepare_fd = None
                if b8_startup is not None:
                    require(phase == "prepare" and "abandonment_root" in policy["records"])
                    prepare_root, prepare_manager = channel()
                    prepare_fd = prepare_manager.fileno()
                    manager_fds += (prepare_fd,)
                    root_fds += (prepare_root.fileno(),)
                manager = actor.start([sys.executable, "-I", "-B", Path(__file__).absolute(),
                                       "--cow-exec-manager", manager_binary, manager_path],
                                      "listening", stdin=subprocess.PIPE, descriptors=manager_fds)
                right.close()
                identity = template["config_branches"]
                policy = dict(policy, broker={"descriptor": root_fd, "manager_pid": manager.pid,
                                              "uid": identity["uid"], "gid": identity["gid"]})
                if policy["manager"].get("preflight_ready") is True:
                    policy["broker"]["preflight_ready"] = True
                if prepare_fd is not None:
                    prepare_manager.close()
                    policy["broker"]["prepare_descriptor"] = prepare_root.fileno()
                    policy["prepare_manager_startup"] = str(cow_path(b8_startup))
                cow_policy(root_path, cow_root_policy(policy))
                root = actor.start(root_command, ready_event, result_event, descriptors=root_fds)
                left.close()
                if prepare_fd is not None:
                    prepare_root.close()
                stage = "root_readiness"
                ready = actor.wait(root, ready_event, start_deadline, live=(manager,))
                require(ready.get("production_admission") is False and root.poll() is None and not actor.invalid and not stopped())
                stage = "manager_policy"
                digest = cow_policy(manager_path, cow_manager_settings(template, policy, phase, manager_fd, root.pid,
                                                                      prepare_descriptor=prepare_fd))
                stage = "manager_unblock"
                manager.stdin.write(b"1")
                manager.stdin.flush()
        elif phase == "install":
            digest = cow_policy(manager_path, cow_manager_settings(template, policy, phase))
            manager = actor.start(manager_command, "listening", stdin=subprocess.PIPE)
        if manager is not None:
            stage = "manager_readiness"
            listening = actor.wait(manager, "listening", start_deadline)
            stage = "manager_receipt"
            proof = startup_receipt(listening.get("startup"), "manager")
            require(proof is not None and proof["sha256"] == digest and manager.poll() is None)
        if root is None:
            stage = "root_launch"
            cow_policy(root_path, cow_root_policy(policy))
            if before_root is not None:
                require(phase == "install")
                before_root()
            root = actor.start(root_command, result_event)
        stage = "root_terminal"
        return actor.terminal(root, (result_event,), time.monotonic() + 150, manager)
    except COW_ERRORS:
        failure = {"event": "config_cow_phase_failure", "phase": phase, "stage": stage,
                   "root_exit": root.poll() if root is not None else None,
                   "manager_exit": manager.poll() if manager is not None else None,
                   "production_admission": False}
        result = actor.events.get((root, result_event))
        if result is not None:
            failure["root_state"] = result.get("state")
            failure["registry_revision"] = result.get("registry_revision")
            for code in ("error", "broker_error"):
                if type(result.get(code)) is int:
                    failure[code] = result[code]
        print(json.dumps(failure), flush=True)
        raise
    finally:
        actor.close(root, manager)


def cow_deployment(path):
    config = cow_json(protected_cow_file(path))
    require(set(config) - {"runtime_maintenance"} == {"format", "version", "manager", "installer", "trial", "policies"} and
            config["format"] == "sbk.edge.cow-supervisor" and type(config["version"]) is int and config["version"] == 1)
    require("runtime_maintenance" not in config or config["runtime_maintenance"] is True)
    require(set(config["manager"]) == {"executable", "startup"} and set(config["policies"]) == set(COW_PHASES))
    return config


def cow_inputs(config):
    binary = protected_cow_file(config["manager"]["executable"], executable=True)
    template = cow_json(protected_cow_file(config["manager"]["startup"]))
    require(type(template.get("schema_version")) is int and template["schema_version"] in (1, 2) and
            not {"root_writer", "root_install", "root_activation"} & template.keys())
    identity = template["config_branches"]
    require(all(type(identity[key]) is int and 0 < identity[key] <= 2147483647 for key in ("uid", "gid")))
    policies = {}
    for phase in COW_PHASES:
        policy = cow_json(protected_cow_file(config["policies"][phase]))
        fields = {"format", "version", "installed_trust", "metadata", "records"}
        fields |= {"plan_path", "candidate"} if phase == "reserve" else {"scope", "manager"}
        if phase != "reserve":
            if phase != "activate":
                fields.add("candidate")
            elif "install_intent_path" in policy:
                fields.add("install_intent_path")
            manager_fields = {"directory", "secret_key", "public_key", "server_key"}
            if phase in ("install", "activate"):
                manager_fields |= {"prepared_secret_key", "prepared_public_key"}
            mirror_fields = {"manager_peer_key"}
            if phase in ("install", "activate"):
                mirror_fields.add("manager_prepared_peer_key")
            require(set(policy["manager"]) - {"preflight_ready"} in (manager_fields, manager_fields | mirror_fields))
            if "preflight_ready" in policy["manager"]:
                require(phase != "install" and policy["manager"]["preflight_ready"] is True)
            if mirror_fields <= policy["manager"].keys():
                for mirror, source in (("manager_peer_key", "public_key"),
                                       ("manager_prepared_peer_key", "prepared_public_key")):
                    if mirror in policy["manager"]:
                        require(cow_path(policy["manager"][mirror]) != cow_path(policy["manager"][source]))
            scope_fields = {"plan_path", "actor_id", "trace_id"}
            if phase in ("hold", "prepare"):
                scope_fields |= {"operation", "operation_id", "registry_id", "reset_epoch", "reset_generation",
                                 "active_branch_id", "active_version"}
            if phase == "hold":
                scope_fields.add("registry_revision")
            require(set(policy["scope"]) == scope_fields)
        require(policy["format"] == COW_ROOT_MODE[phase][1] and type(policy["version"]) is int and policy["version"] == 1 and
                set(policy) == fields and policy["installed_trust"] != identity["installed_trust"])
        policies[phase] = policy
    reserve = policies["reserve"]
    cow_abandonment_scope(identity, reserve["records"])
    for phase in COW_PHASES[1:]:
        policy = policies[phase]
        require(all(policy[key] == reserve[key] for key in ("metadata", "records")) and
                policy["scope"]["plan_path"] == reserve["plan_path"])
        if phase != "activate":
            require(policy["candidate"] == reserve["candidate"])
    hold, prepare = (policies[phase]["scope"] for phase in ("hold", "prepare"))
    require(hold["operation"] == "hold_source" and prepare["operation"] == "prepare" and
            all(prepare.get(key) == value for key, value in hold.items()
                if key not in {"operation", "registry_revision"}))
    require(type(hold["registry_revision"]) is int and 0 < hold["registry_revision"] < 2**64 - 1)
    for phase in ("prepare", "install", "activate"):
        scope = policies[phase]["scope"]
        require((scope["trace_id"], scope["actor_id"]) == (hold["trace_id"], hold["actor_id"]))
    return policies, template, binary, protected_cow_file(config["installer"], executable=True)


def run_cow_recovery(trial, reserve, work, job, stopped, generation=None):
    policy = {key: reserve[key] for key in ("plan_path", "metadata", "records", "installed_trust")}
    policy.update(format="sbk.edge.rauc-config-recovery", version=1)
    path = work / "recovery-root.json"
    cow_policy(path, policy)
    events = ("config_generation_recovery", "uboot_generation_boot")
    actor = CowPhase(stopped)
    root = None
    try:
        root = actor.start([trial, "--recover-config-generation", path], *events)
        result = actor.terminal(root, events, time.monotonic() + 45, exits=(0, 1))
        observed = result["generation"]
        require(type(observed) is int and 0 < observed <= 0xffffffff and
                (generation is None or generation == observed) and
                result.get("production_admission") is False and
                type(result["effect_dispatches"]) is int and result["effect_dispatches"] == 0)
        phase = result["phase"]
        if result["event"] == "config_generation_recovery":
            require(result["job"] == job and phase in
                    {"reserved", "disarmed", "disarm_unchanged", "installed", "install_unchanged", "install_partial"})
        else:
            require(phase in {"prepared", "not_activated", "activated", "trial", "fallback"})
        require(root.returncode == int(phase == "install_partial"))
        print(json.dumps({"event": "config_cow_recovery_observed", "job": job, "generation": observed,
                          "phase": phase, "root_result": result, "production_admission": False}), flush=True)
        return root.returncode
    finally:
        actor.close(root, None)


class StagedCowJob:
    """Root-owned admission and cancellation fence for one staged candidate."""
    states = {"admitted", "installing", "activating", "activated", "cancel_pending",
              "cancel_pending_install", "cancelled", "cancelled_after_install", "recovery_required", "deferred"}

    def __init__(self, reserve, plan, raw_plan):
        candidate = reserve["candidate"].split(" ")
        require(len(candidate) == 4 and candidate[0] == "installed-catalog")
        job, digest, length = candidate[1:]
        require(valid_token(job) and job == plan["job_id"] and len(digest) == 64 and
                all(c in "0123456789abcdef" for c in digest) and
                length.isascii() and length.isdecimal() and 1 <= len(length) <= 9 and
                0 < int(length) <= 512 * 1024 * 1024 and str(int(length)) == length)
        trust = cow_json(protected_cow_file(reserve["installed_trust"]))
        self.stage = cow_path(trust["candidate_stage"])
        require(self.stage.parent.resolve(strict=True) == self.stage.parent)
        for directory in self.stage.parents[:-1]:
            info = directory.stat()
            require(stat.S_ISDIR(info.st_mode) and info.st_uid == 0 and info.st_mode & 0o022 == 0)
        self.marker = self.stage.with_name(self.stage.name + ".ota-job")
        self.lock = self.stage.with_name(self.stage.name + ".ota-lock")
        self.identity = {"format": "sbk.edge.cow-staged-job.v1", "job": job, "bundle_sha256": digest,
                         "bundle_bytes": int(length), "plan_sha256": hashlib.sha256(raw_plan).hexdigest()}

    def state(self):
        try:
            value = cow_json(protected_cow_file(str(self.marker)))
        except FileNotFoundError:
            return None
        phase = value.pop("phase")
        require(value == self.identity and phase in self.states)
        return phase

    def write(self, phase):
        write_marker(self.marker, dict(self.identity, phase=phase))
        return phase

    def admit(self, transfer):
        if (phase := self.state()) is not None:
            return phase
        executable = protected_cow_file(transfer, executable=True)
        subprocess.run([executable, "--track", "require-ready", self.stage, self.identity["job"],
                        self.identity["bundle_sha256"], str(self.identity["bundle_bytes"])],
                       check=True, timeout=32, stdin=subprocess.DEVNULL, env=COW_ENVIRONMENT)
        with deployment_owner(self.lock, protected=True):
            if (phase := self.state()) is not None:
                return phase
            self.write("admitted")
        return None

    def begin(self, phase):
        with deployment_owner(self.lock, protected=True):
            state = self.state()
            if state == "cancel_pending":
                return self.write("cancelled")
            if state == "cancel_pending_install":
                require(phase == "activate")
                return self.write("cancelled_after_install")
            require(state == ("installing" if phase == "activate" else "admitted"))
            if phase in ("install", "activate"):
                self.write("installing" if phase == "install" else "activating")
        return None

    def cancel(self):
        with deployment_owner(self.lock, protected=True):
            phase = self.state()
            if phase is None:
                return self.write("cancelled")
            if phase == "admitted":
                return self.write("cancel_pending")
            if phase == "installing":
                return self.write("cancel_pending_install")
            return phase

    def settle(self, phase):
        with deployment_owner(self.lock, protected=True):
            require(self.state() in {"admitted", "installing", "activating", "cancel_pending", "cancel_pending_install"})
            return self.write(phase)

    def report(self, phase):
        print(json.dumps({"event": "config_cow_staged_job", "job": self.identity["job"], "phase": phase}), flush=True)


class RuntimeMaintenanceDeferred(ValueError):
    pass


class RuntimeInstallGate:
    """One original monotonic deadline, one inherited Root channel and one Runtime PID."""
    credentials = struct.Struct("3i")

    def __init__(self, descriptor, pid):
        require(descriptor >= 3 and pid > 1)
        self.endpoint = socket.socket(fileno=descriptor)
        self.pid = pid
        self.pidfd = None
        self.acquired = False
        try:
            require(self.endpoint.family == socket.AF_UNIX and self.endpoint.type == socket.SOCK_SEQPACKET)
            self.endpoint.getpeername()
            os.set_inheritable(self.endpoint.fileno(), False)
            self.endpoint.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
            self.pidfd = os.pidfd_open(pid)
        except (OSError, ValueError):
            self.close()
            raise

    def close(self):
        self.endpoint.close()
        if self.pidfd is not None:
            os.close(self.pidfd)
            self.pidfd = None

    def lost(self):
        probe = select.poll()
        probe.register(self.pidfd, select.POLLIN)
        probe.register(self.endpoint, select.POLLERR | select.POLLHUP | select.POLLRDHUP)
        return bool(probe.poll(0))

    def acquire(self, job, operation, stopped):
        require(valid_token(job) and valid_token(operation) and not self.acquired)
        boot = uuid.UUID(Path("/proc/sys/kernel/random/boot_id").read_text().strip()).hex
        deadline = time.monotonic_ns() // 1_000_000 + 1000
        request = {"op": "hold", "job": job, "operation": operation, "boot": boot, "deadline_ms": deadline}
        packet = json.dumps(request, separators=(",", ":")).encode()
        try:
            while not stopped() and not self.lost():
                remaining = deadline - time.monotonic_ns() // 1_000_000
                if remaining <= 0:
                    break
                self.endpoint.settimeout(remaining / 1000)
                require(self.endpoint.send(packet) == len(packet))
                raw, credentials, flags, _ = self.endpoint.recvmsg(512, socket.CMSG_SPACE(self.credentials.size))
                require(not (flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC)) and len(credentials) == 1 and raw)
                level, role, data = credentials[0]
                require(level == socket.SOL_SOCKET and role == socket.SCM_CREDENTIALS and
                        len(data) == self.credentials.size and self.credentials.unpack(data)[:2] == (self.pid, 0))
                answer = cow_json(raw)
                state = answer.pop("state")
                require(answer == request and state in {"pending", "held"})
                if state == "held":
                    require(time.monotonic_ns() // 1_000_000 < deadline and not stopped() and not self.lost())
                    self.acquired = True
                    print(json.dumps({"event": "config_cow_runtime_maintenance", "job": job, "state": "held"}), flush=True)
                    return
                time.sleep(0.01)
        except (OSError, ValueError, KeyError) as error:
            raise RuntimeMaintenanceDeferred("Runtime maintenance unavailable") from error
        raise RuntimeMaintenanceDeferred("Runtime maintenance expired or unavailable")


def run_cow_job(path, *, recovery_only=False, staged_transfer=None, cancel_staged=False, runtime_gate=None,
                cancel_prepared_lab=False):
    require(os.getuid() == os.geteuid() == os.getgid() == os.getegid() == 0)
    config = cow_deployment(path)
    trial = protected_cow_file(config["trial"], executable=True)
    if recovery_only:
        reserve = cow_json(protected_cow_file(config["policies"]["reserve"]))
        require(reserve.get("format") == COW_ROOT_MODE["reserve"][1] and
                type(reserve.get("version")) is int and reserve["version"] == 1)
    else:
        policies, template, binary, installer = cow_inputs(config)
        reserve = policies["reserve"]
    raw_plan = protected_cow_file(reserve["plan_path"])
    plan = cow_json(raw_plan)
    job = plan["job_id"]
    if not recovery_only:
        require(policies["hold"]["scope"]["operation_id"] == plan["operation_id"])
    staged = StagedCowJob(reserve, plan, raw_plan) if staged_transfer is not None or cancel_staged else None
    if cancel_prepared_lab:
        require(not recovery_only and not cancel_staged and staged_transfer is not None and runtime_gate is None and
                "abandonment_root" in reserve["records"] and not config.get("runtime_maintenance", False))
    if cancel_staged:
        staged.report(staged.cancel())
        return 0
    if not recovery_only and config.get("runtime_maintenance", False) != (runtime_gate is not None):
        print(json.dumps({"event": "config_cow_runtime_maintenance", "job": job, "state": "deferred"}), flush=True)
        return 75
    if staged is not None and (phase := staged.state()) is not None:
        staged.report(phase)
        return 0
    stopping = False
    admitted = False

    def stop(signum, frame):
        nonlocal stopping
        stopping = True

    def stopped():
        return stopping or (runtime_gate is not None and runtime_gate.acquired and runtime_gate.lost())

    handlers = {sig: signal.signal(sig, stop) for sig in (signal.SIGTERM, signal.SIGINT)}
    try:
        with deployment_owner(Path("/run/sbk-config-cow.lock"), protected=True), \
                tempfile.TemporaryDirectory(prefix="sbk-config-cow-", dir="/run") as directory:
            work = Path(directory)
            if recovery_only:
                return run_cow_recovery(trial, reserve, work, job, lambda: stopping)
            if staged is not None:
                if (phase := staged.admit(staged_transfer)) is not None:
                    staged.report(phase)
                    return 0
                admitted = True
            revision = policies["hold"]["scope"]["registry_revision"]
            plan_digest = hashlib.sha256(raw_plan).hexdigest()
            generation = None
            for phase in COW_PHASES:
                require(not stopped())
                if staged is not None and (cancelled := staged.begin(phase)) is not None:
                    staged.report(cancelled)
                    admitted = False
                    return 0
                print(json.dumps({"event": "config_cow_phase_started", "phase": phase, "job": job,
                                  "production_admission": False}), flush=True)
                policy = policies[phase]
                if phase == "reserve":
                    policy = dict(policy, manager_startup=config["manager"]["startup"])
                else:
                    policy["scope"]["registry_revision"] = revision
                executable = installer if phase in ("reserve", "install") else trial
                try:
                    if phase == "prepare" and "abandonment_root" in policy["records"]:
                        result = run_cow_phase(phase, policy, template, executable, binary, work, stopped,
                            b8_startup=config["manager"]["startup"])
                    elif phase == "install" and runtime_gate is not None:
                        result = run_cow_phase(phase, policy, template, executable, binary, work, stopped,
                            before_root=lambda: runtime_gate.acquire(job, plan["operation_id"], stopped))
                    else:
                        result = run_cow_phase(phase, policy, template, executable, binary, work, stopped)
                    require(result.get("production_admission") is False)
                    if phase in ("install", "activate"):
                        receipt = result["receipt"]
                        outcome = "installed" if phase == "install" else "activated"
                        require(type(receipt["generation"]) is int and receipt["generation"] == generation and
                                receipt["outcome"] == outcome and receipt["recovered"] is False)
                except RuntimeMaintenanceDeferred:
                    print(json.dumps({"event": "config_cow_runtime_maintenance", "job": job, "state": "deferred"}), flush=True)
                    if admitted:
                        staged.report(staged.settle("deferred"))
                        admitted = False
                    return 75
                except COW_ERRORS:
                    if phase in ("install", "activate") and not stopping:
                        try:
                            run_cow_recovery(trial, reserve, work, job, lambda: stopping, generation)
                        except COW_ERRORS:
                            print("COW recovery could not verify the native journal.", file=sys.stderr)
                    raise
                if phase == "reserve":
                    generation = result["generation"]
                    require(type(generation) is int and 1 <= generation <= 0xffffffff and
                            result["job"] == job and result["plan_sha256"] == plan_digest and
                            result["metadata_reservation_id"] == policy["metadata"]["reservation_id"] and
                            result["record_reservation_id"] == policy["records"]["reservation_id"] and
                            all(result[key] == policies["hold"]["scope"][key]
                                for key in ("registry_id", "reset_epoch", "reset_generation")))
                elif phase in ("hold", "prepare"):
                    observed = result["registry_revision"]
                    require(result["state"] == "observed" and type(observed) is int and revision < observed < 2**64)
                    revision = observed
                print(json.dumps({"event": "config_cow_phase_completed", "phase": phase, "job": job,
                                  "generation": generation, "registry_revision": revision,
                                  "root_result": result, "production_admission": False}), flush=True)
                if phase == "prepare" and cancel_prepared_lab:
                    require(not stopped() and staged.cancel() == "cancel_pending")
                    closed = staged.begin("install")
                    require(closed == "cancelled")
                    staged.report(closed)
                    admitted = False
                    return 0
            require(not stopped())
            if staged is not None:
                staged.report(staged.settle("activated"))
                admitted = False
            print(json.dumps({"event": "config_cow_awaiting_reboot", "job": job, "generation": generation,
                              "production_admission": False}), flush=True)
            return 0
    except COW_ERRORS:
        if admitted:
            staged.report(staged.settle("recovery_required"))
        raise
    finally:
        for sig, handler in handlers.items():
            signal.signal(sig, handler)


def cow_exec_manager(executable, policy):
    require(os.geteuid() == 0 and os.read(0, 1) == b"1")
    binary = protected_cow_file(executable, executable=True)
    protected_cow_file(policy)
    os.execve(binary, [binary, "run-config-cow", policy], COW_ENVIRONMENT)


def cow_service_manager(config):
    require(type(config.get("schema_version")) is int and config["schema_version"] == 1 and
            isinstance(config["services"], list))
    managers = [service for service in config["services"] if service["id"] == "manager"]
    require(len(managers) == 1 and set(config["process_evidence"]["services"]) == set(HEALTH_CHECKS) and
            set(HEALTH_CHECKS) <= {service["id"] for service in config["services"]})
    item = managers[0]
    command = item["command"]
    require(len(command) == 3 and command[1] == "run-config-cow")
    binary = protected_cow_file(command[0], executable=True)
    startup = cow_json(protected_cow_file(command[2]))
    require(type(startup.get("schema_version")) is int and startup["schema_version"] in (1, 2) and
            not {"root_writer", "root_install", "root_activation"} & startup.keys())
    identity = startup["config_branches"]
    declared = credentials(item["credentials"], "manager")
    require(declared["uid"] == identity["uid"] and declared["gid"] == identity["gid"] and
            not declared.get("groups") and not declared.get("capabilities"))
    return binary, startup


def cow_health_job(health):
    require(type(health["version"]) is int)
    if health["format"] == "sbk.edge.qemu.health-window-owner":
        fields = {"format", "version", "catalog", "identity", "plan_path", "metadata", "records",
                  "installed_trust", "health_window_root"}
        if "mount_namespace" in health:
            require(health["mount_namespace"] == "inherited-private-lab")
            fields.add("mount_namespace")
        require(health["version"] == 2 and set(health) == fields)
        require(cow_path(health["records"]["health_window_root"]) == cow_path(health["health_window_root"]))
        return health, True
    require(set(health) == {"format", "version", "catalog", "identity", "cow_job"} and
            health["format"] == "sbk.edge.qemu.health-owner" and health["version"] == 6)
    job = health["cow_job"]
    require(set(job) == {"plan_path", "metadata", "records"} and "health_window_root" not in job["records"])
    return job, False


def cow_abandonment_scope(manager, records):
    """Both signed owners must open the same provisioned Root B8 fence."""
    root_fence = records.get("abandonment_root")
    manager_fence = manager.get("abandonment_root")
    require(("abandonment_root" in records) == ("abandonment_root" in manager))
    if "abandonment_root" in records:
        require(type(root_fence) is str and type(manager_fence) is str and cow_path(root_fence) == cow_path(manager_fence))


def cow_postboot_inputs(path, fallback):
    config = cow_json(protected_cow_file(path))
    version = config["version"]
    require(type(version) is int and version in ((1, 2) if fallback else (1,)))
    release_phase = ("release-fallback" if version == 2 else None) if fallback else "release"
    fields = {"format", "version", "services", "health"}
    expected_format = "sbk.edge.cow-fallback" if fallback else "sbk.edge.cow-postboot"
    if release_phase:
        fields.update(("trial", "release"))
    require(set(config) == fields and config["format"] == expected_format)
    services = cow_path(config["services"])
    service_config = cow_json(protected_cow_file(str(services)))
    manager, startup = cow_service_manager(service_config)
    status = cow_path(service_config["status_file"])
    require(set(config["health"]) == {"executable", "policy"})
    health_binary = protected_cow_file(config["health"]["executable"], executable=True)
    health = cow_json(protected_cow_file(config["health"]["policy"]))
    job_input, rolling = cow_health_job(health)
    cow_abandonment_scope(startup["config_branches"], job_input["records"])
    catalog = health["catalog"]
    publisher = catalog["startup"]["supervisor"]
    leaf = Path(publisher["path"])
    require(catalog["schema_version"] == 3 and not leaf.is_absolute() and ".." not in leaf.parts and
            str(cow_path(publisher["root"]) / leaf) == str(status))
    plan = cow_json(protected_cow_file(job_input["plan_path"]))
    health_inputs = (services, status, health_binary, health, plan["job_id"])
    if release_phase is None:
        return health_inputs, None
    release = cow_json(protected_cow_file(config["release"]))
    require(set(release) == {"format", "version", "scope", "installed_trust", "candidate", "metadata", "records", "manager"} and
            release["format"] == COW_ROOT_MODE[release_phase][1] and type(release["version"]) is int and release["version"] == 1 and
            release["installed_trust"] != startup["config_branches"]["installed_trust"])
    require(not rolling or release["installed_trust"] == health["installed_trust"])
    scope = release["scope"]
    active_branch = plan["source" if fallback else "target"]["branch_id"]
    require(set(scope) == {"plan_path", "actor_id", "trace_id", "operation", "operation_id", "registry_id", "registry_revision",
                           "reset_epoch", "reset_generation", "active_branch_id", "active_version"} and
            scope["operation"] == "release_source" and scope["operation_id"] != plan["operation_id"] and
            scope["active_branch_id"] == active_branch and scope["plan_path"] == job_input["plan_path"] and
            type(scope["registry_revision"]) is int and 0 < scope["registry_revision"] < 2**64 and
            all(release[key] == job_input[key] for key in ("metadata", "records")))
    manager_fields = {"directory", "secret_key", "public_key", "server_key"}
    require(set(release["manager"]) - {"preflight_ready"} in (manager_fields, manager_fields | {"manager_peer_key"}))
    if "preflight_ready" in release["manager"]:
        require(release["manager"]["preflight_ready"] is True)
    trial = protected_cow_file(config["trial"], executable=True)
    return health_inputs, (release_phase, release, startup, trial, manager)


def fallback_source_ready(publication, plan_sha256):
    if plan_sha256 is None or publication["health"]["generation_consistent"] is not True:
        return False
    services = publication["services"]
    manager = services["manager"]["health"]
    checks = manager["checks"]
    return (manager["state"] == "degraded" and manager["scope"].get("held_source_plan") == plan_sha256 and
            checks["owner_available"] is False and checks["reset_idle"] is True and
            all(value is True for key, value in checks.items() if key != "owner_available") and
            all(services[name]["health"]["state"] == "healthy" for name in ("runtime", "connector")))


def wait_for_cow_services(actor, services, status, boot, deadline, fallback_plan=None):
    while not actor.stopped() and not actor.invalid and services.poll() is None and time.monotonic() < deadline:
        try:
            publication = cow_json(protected_cow_file(str(status)))
            proof = publication["process_evidence"]
            now = int(time.monotonic() * 1000)
            if proof["pid"] == services.pid and proof["boot"] == boot and type(proof["sampled_ms"]) is int and \
                    0 <= now - proof["sampled_ms"] < 500 and publication["maintenance"] is None and \
                    (publication["health"]["trial_candidate"] is True or fallback_source_ready(publication, fallback_plan)):
                return
        except (OSError, ValueError, KeyError, TypeError):
            pass
        actor.drain()
    require(False)


def confirm_cow_boot(services_path, status, health_binary, health_input, job, work, stopped, *, fallback,
                     inspect_confirmed=None):
    health_job, rolling = cow_health_job(health_input)
    if rolling and health_job.get("mount_namespace") == "inherited-private-lab":
        library = ctypes.CDLL(None, use_errno=True)
        library.unshare.argtypes = [ctypes.c_int]
        library.unshare.restype = ctypes.c_int
        if library.unshare(CLONE_NEWNS) != 0:
            raise OSError(ctypes.get_errno(), "COW health mount namespace")
        library.mount.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p,
                                  ctypes.c_ulong, ctypes.c_void_p]
        library.mount.restype = ctypes.c_int
        if library.mount(None, b"/", None, MS_REC | MS_PRIVATE, None) != 0:
            raise OSError(ctypes.get_errno(), "COW health mount propagation")
    actor = CowPhase(stopped)
    services = health = None
    terminal = ("uboot_scoped_confirmation", "uboot_health_resume", "uboot_health_no_effect_resume")
    boot = uuid.UUID(Path("/proc/sys/kernel/random/boot_id").read_text().strip()).hex
    fallback_plan = None
    if fallback and rolling:
        raw_plan = protected_cow_file(health_job["plan_path"])
        require(0 < len(raw_plan) <= 128 * 1024 and cow_json(raw_plan)["job_id"] == job)
        fallback_plan = hashlib.sha256(raw_plan).hexdigest()
    try:
        services = actor.start([sys.executable, "-I", "-B", Path(__file__).absolute(), "--cow-run-services", services_path],
                               stdin=subprocess.PIPE)
        wait_for_cow_services(actor, services, status, boot, time.monotonic() + 90, fallback_plan)
        policy = work / "health-root.json"
        cow_policy(policy, health_input)
        role = "fallback" if fallback else "target"
        mode = ("--serve-config-window-" if rolling else "--serve-config-") + role
        health = actor.start([health_binary, mode, policy],
                             "uboot_generation_health_source", *terminal, "update_status", stdin=subprocess.PIPE)
        deadline = time.monotonic() + 120
        source = actor.wait(health, "uboot_generation_health_source", deadline, live=(services,))
        binding = source["binding"]
        generation = binding["generation"]
        original, candidate = binding["source_slot"], binding["target_slot"]
        slot = original if fallback else candidate
        require(source.get("production_admission") is False and source["boot"] == boot and
                {original, candidate} == {"A", "B"} and source["slot"] == slot and binding["job"] == job and
                type(generation) is int and 0 < generation <= 0xffffffff)
        result = actor.wait(health, terminal, deadline, live=(services,))
        require(result["event"] != "uboot_health_no_effect_resume" and result.get("production_admission") is False and
                result["job"] == job and result["boot"] == boot and result["slot"] == slot and result["journal_version"] == 5 and
                valid_token(result["operation"]) and type(result["updater_pid"]) is int and result["updater_pid"] > 0)
        updater = actor.wait(health, "update_status", deadline, live=(services,))
        require(updater["operation"] == result["operation"] and updater["owner_updater_pid"] == result["updater_pid"])
        if health.poll() is None:
            try:
                health.stdin.write(b"quit\n")
                health.stdin.close()
            except BrokenPipeError:
                pass  # An already-exiting actor must still pass the exit check.
        require(actor.terminal(health, terminal, deadline, services) == result)
        confirmed = {"boot": boot, "generation": generation, "slot": slot, "operation": result["operation"],
                     "root_result": result, "updater_receipt": updater}
        if inspect_confirmed is not None:
            require(rolling and services.poll() is None and not stopped())
            inspect_deadline = min(deadline, time.monotonic() + 60)
            require(time.monotonic() < inspect_deadline)
            binding = dict(boot=boot, job=job, generation=generation, slot=slot, operation=result["operation"])
            inspection = inspect_confirmed(binding.copy(), inspect_deadline)
            require(services.poll() is None and not stopped() and time.monotonic() < inspect_deadline)
            require(isinstance(inspection, dict) and
                    set(inspection) == set(binding) | {"storage_revision", "health_revision"} and
                    all(type(inspection[key]) is type(value) and inspection[key] == value for key, value in binding.items()) and
                    all(type(inspection[key]) is int and inspection[key] > 0 for key in ("storage_revision", "health_revision")))
            confirmed['health_window'] = {key: inspection[key] for key in
                                          ('generation', 'boot', 'slot', 'storage_revision', 'health_revision')}
        services.terminate()
        shutdown = time.monotonic() + 20
        while services.poll() is None:
            require(time.monotonic() < shutdown)
            actor.drain()
        require(services.returncode == 0 and not stopped())
        return confirmed
    finally:
        if health is not None:
            try:
                health.stdin.close()
            except BrokenPipeError:
                pass
        actor.close(health, services)


def complete_cow_job(path, *, fallback=False):
    require(os.getuid() == os.geteuid() == os.getgid() == os.getegid() == 0)
    health_inputs, release_inputs = cow_postboot_inputs(path, fallback)
    job = health_inputs[-1]
    stopping = False

    def stop(signum, frame):
        nonlocal stopping
        stopping = True

    handlers = {sig: signal.signal(sig, stop) for sig in (signal.SIGTERM, signal.SIGINT)}
    try:
        with deployment_owner(Path("/run/sbk-config-cow.lock"), protected=True), \
                tempfile.TemporaryDirectory(prefix="sbk-config-cow-", dir="/run") as directory:
            work = Path(directory)
            confirmed = confirm_cow_boot(*health_inputs, work, lambda: stopping, fallback=fallback)
            require(not stopping)
            if release_inputs is None:
                event = dict(confirmed, event="config_cow_fallback_healthy", job=job, production_admission=False)
            else:
                phase, release, startup, trial, manager = release_inputs
                if fallback:
                    require(valid_token(confirmed["operation"]))
                    release = dict(release, confirmation={key: confirmed[key] for key in ("boot", "generation", "operation")})
                result = run_cow_phase(phase, release, startup, trial, manager, work, lambda: stopping)
                revision = result["registry_revision"]
                require(result.get("production_admission") is False and result["state"] == "observed" and
                        type(revision) is int and release["scope"]["registry_revision"] <= revision < 2**64 and not stopping)
                event_name = "config_cow_fallback_source_released" if fallback else "config_cow_source_released"
                event = dict(confirmed, event=event_name, job=job, registry_revision=revision,
                             production_admission=False)
            print(json.dumps(event), flush=True)
        return health_inputs[0]
    finally:
        for sig, handler in handlers.items():
            signal.signal(sig, handler)


def run(path, *, cow_services=False, stop_on_control_eof=False):
    config = cow_json(protected_cow_file(str(path))) if cow_services else read_json_file(path, 256 * 1024)
    if cow_services:
        cow_service_manager(config)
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
        run_owned(config, cow_services=cow_services, stop_on_control_eof=stop_on_control_eof)


def run_production(path, *, wan=False):
    bin_dir = Path(__file__).resolve().parents[2] / "bin"
    config = production_deployment(path, bin_dir, wan=wan)
    wan_lan = None
    wan_lan_interface = None
    if not wan and any(service["id"] == "manager-config" for service in config["services"]):
        web_service = next(service for service in config["services"] if service["id"] == "manager-web")
        web_service["requires"] = ["runtime", "manager-config"]
    if wan:
        for service in config["services"]:
            if service["id"] == "manager-web":
                service["requires"] = ["runtime", "manager-config", "net-agent"]
                if "wan_backend" in config:
                    web = read_json_file(service["command"][2], 16 * 1024)
                    wan_lan = web.get("lan", {}).get("address")
                    wan_lan_interface = web.get("lan", {}).get("interface")
    status = Path(config["status_file"])
    with ExitStack() as owners:
        owners.enter_context(deployment_owner(status.with_name(status.name + ".lock"), protected=True))
        handoff = None
        backend_fds = ()
        if wan and "boot_network_guard" in config:
            scope = config["boot_network_guard"]
            manager = next(service for service in config["services"] if service["id"] == "manager-config")
            if Path(manager["command"][0]) == HORUS_SIGNED_MANAGER:
                owners.enter_context(deployment_owner(HORUS_MANAGER_LOCK, protected=True))
            owners.enter_context(deployment_owner(Path(f'/run/sbk-wan-guard-{scope["device"]}-{scope["inode"]}.lock'), protected=True))
            startup = cow_json(protected_cow_file(manager["command"][2]))
            install_production_boot_guard(scope)
            backend = None
            if "wan_backend" in config:
                backend, backend_fds = production_backend_handoff(owners, scope, config["wan_backend"], bin_dir)
            handoff = owners.enter_context(production_guard_handoff(scope, startup["hardware_config"], backend,
                physical_probe=config.get("wan_physical_probe", False), web_interface=wan_lan_interface))
            print('{"event":"production_wan_boot_guard_verified"}', flush=True)
        run_owned(config, production_ports=True, production_wan=wan, wan_guard_fd=handoff, wan_backend_fds=backend_fds,
                  wan_lan=wan_lan)


def run_horus_bench(path, *, installing=False, web_runtime_fd=None):
    require(os.geteuid() == 0)
    config = cow_json(protected_cow_file(str(path)))
    _, startup = cow_service_manager(config)
    require(startup["config_branches"]["boot_policy"]["backend"] == "horus-emmc-misc-v1")
    status = Path("/run/horus/ota/supervisor/status.json")
    require(Path(config["status_file"]) == status and "maintenance_file" not in config)
    directory = status.parent.lstat()
    require(stat.S_ISDIR(directory.st_mode) and directory.st_uid == 0 and directory.st_mode & 0o022 == 0)
    with deployment_owner(HORUS_MANAGER_LOCK, protected=True):
        if not installing:
            run_owned(config, cow_services=True, read_control=False)
            return
        work = status.parent / "install-startup"
        work.mkdir(mode=0o700)
        try:
            inputs = status.parent.parent / "stage/control/manager-install.json"
            policy = cow_json(protected_cow_file(str(inputs)))
            require(policy["scope"]["plan_path"] == str(inputs.with_name("install-plan.json")))
            manager = next(service for service in config["services"] if service["id"] == "manager")
            runtime = next(service for service in config["services"] if service["id"] == "runtime")
            original = Path(manager["command"][2]).parent
            for component in ("runtime", "connector"):
                name = component + ".json"
                with (work / name).open("xb") as destination:
                    destination.write(protected_cow_file(str(original / name)))
            settings = work / "manager.json"
            cow_policy(settings, cow_manager_settings(startup, policy, "install"))
            manager["command"][2] = str(settings)
            if web_runtime_fd is not None:
                require(web_runtime_fd >= 3)
                runtime["command"].extend(("--horus-maintenance", str(web_runtime_fd)))
            run_owned(config, cow_services=True, read_control=False, web_runtime_fd=web_runtime_fd)
        finally:
            for name in ("manager.json", "runtime.json", "connector.json"):
                (work / name).unlink(missing_ok=True)
            work.rmdir()


def horus_staged_job(control):
    plan_path = str(control / "install-plan.json")
    raw_plan = protected_cow_file(plan_path)
    request = cow_json(protected_cow_file(str(control / "install-request.json")))
    require(request["format"] == "sbk.edge.horus.install-request.v1")
    return StagedCowJob({"candidate": request["candidate"],
                         "installed_trust": "/etc/sbk-edge/horus-ota/installed-trust.json"},
                        cow_json(raw_plan), raw_plan)


def horus_job_sources(*, web=False):
    config = Path("/etc/sbk-edge/horus-ota")
    root = protected_cow_file("/usr/libexec/sbk-edge/sbk-edge-horus-root", executable=True)
    attempts = 5 if web else 1
    for attempt in range(attempts):
        result = subprocess.run([root, "plan-source"], env=COW_ENVIRONMENT, stdin=subprocess.DEVNULL,
                                capture_output=True, timeout=35)
        if result.returncode == 0:
            break
        sys.stderr.buffer.write(result.stderr)
        sys.stderr.buffer.flush()
        if attempt + 1 == attempts or b'"reason":"plan_source_catalog"' not in result.stderr:
            result.check_returncode()
        time.sleep(0.6)
    source = cow_json(result.stdout)
    require(source["format"] == "sbk.edge.horus.plan-source.v1")
    registry_path = Path("/data/horus-ota/manager/registry/registry.json")
    production_metadata(str(registry_path), 1101, 1101, 0o600)
    registry = cow_json(registry_path.read_bytes())
    require(all(str(registry[key]) == str(source[key]) for key in ("registry_id", "reset_epoch", "reset_generation")))
    keys = cow_json(protected_cow_file(str(config / "manager-update.json")))
    scope = {key: source[key] for key in ("registry_id", "reset_epoch", "reset_generation")}
    scope.update(active_branch_id=source["branch_id"], active_version=dict(source["expected"], revision=int(source["expected"]["revision"])),
                 registry_revision=int(registry["revision"]))
    for name, principal in (("source", "source"), ("prepared", "prepared")):
        keys[name]["manager_peer_key"] = f"/data/horus-ota/credentials/manager/{principal}.public"
    return source, registry, keys, scope


def copy_horus_candidate(path, destination, limit=56 * 1024 * 1024, *, reuse=False):
    temporary = destination.with_name(".candidate-import")
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK
    with os.fdopen(os.open(path, flags), "rb") as source:
        info = os.fstat(source.fileno())
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and 0 < info.st_size <= limit)
        if reuse and (destination.exists() or destination.is_symlink()):
            # The previous transfer may have synced the file before publishing
            # its job inputs. Reuse only an exact, still protected transfer.
            with os.fdopen(os.open(destination, flags), "rb") as saved:
                stamp = os.fstat(saved.fileno())
                require(stat.S_ISREG(stamp.st_mode) and stamp.st_uid == 0 and stamp.st_nlink == 1 and
                        stat.S_IMODE(stamp.st_mode) == 0o600 and stamp.st_size == info.st_size)
                digest = hashlib.sha256()
                remaining = info.st_size
                while remaining:
                    block = source.read(min(128 * 1024, remaining))
                    require(block and saved.read(len(block)) == block)
                    remaining -= len(block)
                    digest.update(block)
                require(not source.read(1) and not saved.read(1) and
                        os.fstat(source.fileno()).st_ctime_ns == info.st_ctime_ns and
                        os.fstat(saved.fileno()).st_ctime_ns == stamp.st_ctime_ns)
                current = destination.lstat()
                require((current.st_dev, current.st_ino, current.st_ctime_ns) ==
                        (stamp.st_dev, stamp.st_ino, stamp.st_ctime_ns))
                sync_directory(destination.parent)
                return digest.hexdigest(), info.st_size
        temporary.unlink(missing_ok=True)
        digest, size = hashlib.sha256(), 0
        try:
            with temporary.open("xb") as output:
                os.fchmod(output.fileno(), 0o600)
                while block := source.read(128 * 1024):
                    size += len(block)
                    require(size <= info.st_size)
                    digest.update(block)
                    output.write(block)
                require(size == info.st_size and os.fstat(source.fileno()).st_ctime_ns == info.st_ctime_ns)
                output.flush()
                os.fsync(output.fileno())
            os.replace(temporary, destination)
            sync_directory(destination.parent)
        finally:
            temporary.unlink(missing_ok=True)
    return digest.hexdigest(), size


def make_horus_job_inputs(bundle=None, manifest=None, slot=None, *, web=False):
    require(os.geteuid() == 0)
    stage = Path("/run/horus/ota/stage")
    control = stage / "control"
    ok = (path := control.lstat()).st_uid == 0 and stat.S_ISDIR(path.st_mode) and path.st_mode & 0o077 == 0
    require(ok)
    with deployment_owner(stage / "candidate.ota-lock", protected=True):
        source, registry, keys, scope = horus_job_sources(web=web)
        scope["plan_path"] = str(control / "install-plan.json")
        maintenance = registry.get("maintenance")
        source_manager = dict(keys["source"], preflight_ready=True)
        if bundle is None and not web:
            job = horus_staged_job(control)
            require(job.state() == "installing")
            plan = cow_json(protected_cow_file(scope["plan_path"]))
            require(maintenance and maintenance["job_id"] == plan["job_id"] and
                    maintenance["operation_id"] == plan["operation_id"] and
                    source["branch_id"] in (plan["source"]["branch_id"], plan["target"]["branch_id"]))
            actor = maintenance["context"]["actor_id"]
            release = maintenance["release"]
            stable_id = uuid.UUID(hex=plan["operation_id"])
            scope.update(operation="release_source", actor_id=actor,
                         operation_id=release["operation_id"] if release else uuid.uuid5(stable_id, "source-release").hex,
                         trace_id=release["context"]["trace_id"] if release else uuid.uuid5(stable_id, "source-release-trace").hex)
            write_marker(control / "manager-release.json", {"scope": scope, "manager": source_manager})
            return

        web_id = None
        upload = control / "web-upload.json"
        if web:
            executable = protected_cow_file("/usr/libexec/sbk-edge/sbk-edge-horus-root", executable=True)
            proof = subprocess.run([executable, "verify-web-candidate"], env=COW_ENVIRONMENT,
                                   stdout=subprocess.PIPE, stdin=subprocess.DEVNULL, timeout=35, check=True)
            verified = cow_json(proof.stdout)
            identity = json.loads(protected_cow_file(str(upload)))
            require(isinstance(identity, str))
            kind, web_id, digest, size_text = identity.split()
            size = int(size_text)
            require(kind == "installed-catalog" and valid_token(web_id) and verified["job"] == web_id and
                    verified["event"] == "horus_ota_web_verified")
            manifest, slot = verified["manifest"], verified["target"]
        require(not (stage / "candidate.ota-job").exists() and
                (web or (not (stage / "candidate/ready").exists() and not upload.exists())) and
                (not maintenance or maintenance["release"]) and isinstance(manifest, str) and len(manifest) == 64 and
                all(char in "0123456789abcdef" for char in manifest) and manifest != "0" * 64 and
                slot in ("A", "B") and source["target_slot"] == "slot-" + slot.lower())
        version = source["expected"]
        new_id = lambda: uuid.uuid4().hex
        plan = {"format": "sbk.config.branch-plan", "format_version": 1, "job_id": web_id or new_id(), "operation_id": new_id(),
                "owner_id": "manager.config", "migration_id": "single-root-to-branches-v1",
                "source": {"branch_id": source["branch_id"], "expected": version, "inventory_sha256": source["inventory_sha256"],
                           "store_format": source["store_format"], "completed_reset": None},
                "target": {name: new_id() for name in ("branch_id", "store_id", "config_epoch")},
                "target_release_sha256": manifest, "bindings": [{"binding_id": version["binding_id"],
                    "source_generation_id": version["generation_id"], "source_revision": version["revision"],
                    "target_generation_id": new_id(), "hardware_sha256": source["hardware_sha256"],
                    "content_sha256": source["content_sha256"]}]}
        installed = cow_json(protected_cow_file("/etc/sbk-edge/horus-ota/installed-trust.json"))
        compact = installed.get("format_version") == 3
        if compact:
            require(installed.get("format") == "sbk.edge.installed-trust" and
                    installed.get("limits", {}).get("artifact_bytes") == str(50 * 1024 * 1024) and
                    not (stage / "candidate/incoming").exists())
        if not web:
            digest, size = copy_horus_candidate(cow_path(bundle), control / "incoming.raucb",
                                                 (50 if compact else 56) * 1024 * 1024, reuse=compact)
        scope.update(operation_id=plan["operation_id"], actor_id=new_id(), trace_id=new_id())
        records = {"abandonment_root": "/run/horus/ota/archive/abandonment"}
        write_marker(Path(scope["plan_path"]), plan)
        for name, action in (("hold", "hold_source"), ("prepare", "prepare")):
            write_marker(control / f"manager-{name}.json", {"scope": dict(scope, operation=action), "manager": source_manager, "records": records})
        install = {key: value for key, value in source_manager.items() if key != "preflight_ready"}
        install.update(prepared_public_key=keys["prepared"]["public_key"], manager_prepared_peer_key=keys["prepared"]["manager_peer_key"])
        write_marker(control / "manager-install.json", {"scope": scope, "manager": install})
        write_marker(control / "install-request.json", {"format": "sbk.edge.horus.install-request.v1",
            "candidate": f"installed-catalog {plan['job_id']} {digest} {size}", "metadata_id": new_id(), "record_id": new_id(),
            "installation_operation": new_id(), "generation": source["generation"]})
        print(json.dumps({"event": "horus_ota_job_inputs", "job": plan["job_id"], "target": slot}), flush=True)


def start_or_cancel_horus_install(cancel, web_runtime_fd=None):
    control = Path("/run/horus/ota/stage/control")
    job = horus_staged_job(control)
    if cancel:
        with deployment_owner(job.lock, protected=True):
            require(job.state() in ("admitted", "cancelled"))
            plan = cow_json(protected_cow_file(str(control / "install-plan.json")))
            request = cow_json(protected_cow_file(str(control / "install-request.json")))
            request["format"] = "sbk.edge.horus.b8-close.v1"
            write_marker(control / "b8-plan.json", plan)
            write_marker(control / "b8-request.json", request)
            job.write("cancelled")
        job.report("cancelled")
        return
    with deployment_owner(job.lock, protected=True):
        require(job.state() in ("admitted", "installing"))
        job.write("installing")
        executable = protected_cow_file("/usr/libexec/sbk-edge/sbk-edge-horus-root", executable=True)
        invocation = [executable, "install-prepared"]
        pass_fds = ()
        if web_runtime_fd is not None:
            require(web_runtime_fd >= 3)
            pass_fds = (web_runtime_fd,)
            invocation.append(str(web_runtime_fd))
        subprocess.run(invocation, check=True, env=COW_ENVIRONMENT,
                       stdin=subprocess.DEVNULL, timeout=35, pass_fds=pass_fds)


def prepare_horus_manager():
    require(os.geteuid() == 0)
    config = Path("/etc/sbk-edge/horus-ota")
    runtime = Path("/run/horus/ota")
    control = runtime / "stage/control"
    startup = config / "startup/manager.json"
    template = cow_json(protected_cow_file(str(startup)))
    require(template["config_branches"]["boot_policy"]["backend"] == "horus-emmc-misc-v1" and
            not {"root_writer", "root_install", "root_activation"} & template.keys())
    executable = protected_cow_file("/usr/libexec/sbk-edge/sbk-edge-horus-root", executable=True)
    manager = protected_cow_file("/usr/bin/sbk-edge-manager-config-lab", executable=True)
    hold = cow_json(protected_cow_file(str(control / "manager-hold.json")))
    prepare = cow_json(protected_cow_file(str(control / "manager-prepare.json")))
    require(hold["scope"]["operation"] == "hold_source" and prepare["scope"]["operation"] in ("prepare", "recover"))
    for policy in (hold, prepare):
        require(policy["scope"]["plan_path"] == str(control / "install-plan.json") and
                policy["manager"]["preflight_ready"] is True and
                policy["records"]["abandonment_root"] == str(runtime / "archive/abandonment"))
    fields = {"plan_path", "registry_id", "reset_epoch", "reset_generation", "actor_id", "trace_id",
              "active_branch_id", "active_version", "operation_id"}
    require(all(hold["scope"][field] == prepare["scope"][field] for field in fields))
    stopping = False

    def stop(*_):
        nonlocal stopping
        stopping = True

    hooks = (signal.SIGTERM, signal.SIGINT)
    handlers = {sig: signal.signal(sig, stop) for sig in hooks}
    try:
        job = horus_staged_job(control)
        with deployment_owner(runtime / "manager-owner.lock", protected=True), deployment_owner(
                job.lock, protected=True), tempfile.TemporaryDirectory(prefix="manager-prepare-", dir=runtime) as directory:
            require(job.state() in (None, "admitted"))
            work = Path(directory)
            first = run_cow_phase("hold", hold, template, executable, manager, work, lambda: stopping,
                                  root_mode="branch-writer")
            require(first["state"] == "observed" and first["registry_revision"] > 1)
            prepare["scope"]["registry_revision"] = first["registry_revision"]
            second = run_cow_phase("prepare", prepare, template, executable, manager, work, lambda: stopping,
                                   b8_startup=str(startup), root_mode="branch-writer")
            require(second["state"] == "observed")
            job.write("admitted")
            print(json.dumps({"event": "horus_ota_manager_prepared", "registry_revision": second["registry_revision"]}),
                  flush=True)
    finally:
        for sig, handler in handlers.items():
            signal.signal(sig, handler)


def release_horus_source():
    require(os.geteuid() == 0)
    runtime = Path("/run/horus/ota")
    control = runtime / "stage/control"
    startup = "/etc/sbk-edge/horus-ota/startup/manager.json"
    template = cow_json(protected_cow_file(startup))
    require(template["config_branches"]["boot_policy"]["backend"] == "horus-emmc-misc-v1" and
            not {"root_writer", "root_install", "root_activation"} & template.keys())
    root = protected_cow_file("/usr/libexec/sbk-edge/sbk-edge-horus-root", executable=True)
    manager = protected_cow_file("/usr/bin/sbk-edge-manager-config-lab", executable=True)
    policy = cow_json(protected_cow_file(str(control / "manager-release.json")))
    require(policy["scope"]["operation"] == "release_source" and policy["manager"]["preflight_ready"] is True and
            policy["scope"]["plan_path"] == str(control / "install-plan.json"))
    job = horus_staged_job(control)
    stopping = False

    def stop(*_):
        nonlocal stopping
        stopping = True

    hooks = (signal.SIGTERM, signal.SIGINT)
    handlers = {sig: signal.signal(sig, stop) for sig in hooks}
    try:
        with deployment_owner(runtime / "manager-owner.lock", protected=True), deployment_owner(job.lock, protected=True):
            require(job.state() == "installing")
            command = [root, "finish-released-stage"]
            result = subprocess.run(command, env=COW_ENVIRONMENT, stdin=subprocess.DEVNULL,
                                    capture_output=True, timeout=35, check=False)
            if result.returncode != 0:
                require(not stopping)
                with tempfile.TemporaryDirectory(prefix="manager-release-", dir=runtime) as directory:
                    released = run_cow_phase("release", policy, template, root, manager, Path(directory),
                                             lambda: stopping, root_mode="branch-writer")
                    require(released["state"] == "observed")
                subprocess.run(command, env=COW_ENVIRONMENT, stdin=subprocess.DEVNULL, timeout=35, check=True)
            require(job.state() == "installing")
            job.marker.unlink()
            sync_directory(job.marker.parent)
            job.report("source_released")
    finally:
        for sig, handler in handlers.items():
            signal.signal(sig, handler)


def run_owned(config, *, cow_services=False, stop_on_control_eof=False, production_ports=False, production_wan=False, read_control=True,
              web_runtime_fd=None, wan_guard_fd=None, wan_backend_fds=(), wan_lan=None):
    require(type(config["schema_version"]) is int and config["schema_version"] == (2 if production_wan else 1)
            and isinstance(config["services"], list) and 1 <= len(config["services"]) <= 8)
    status_file = Path(config["status_file"])
    require(status_file.is_absolute())
    services = {}
    for item in config["services"]:
        name, command = item["id"], item["command"]
        require(isinstance(name, str) and name not in services and 0 < len(name) <= 32 and all(c in "abcdefghijklmnopqrstuvwxyz0123456789-" for c in name))
        require(name != "net-agent" or "credentials" in item)
        require(isinstance(command, list) and 1 <= len(command) <= 32 and all(isinstance(value, str) and len(value) <= 512 and "\0" not in value for value in command))
        require(Path(command[0]).is_absolute())
        requires = item.get("requires", [])
        require(isinstance(requires, list) and len(requires) <= 7 and all(isinstance(value, str) for value in requires) and len(set(requires)) == len(requires))
        gate = item.get("network_ready")
        if gate is not None:
            require(isinstance(gate, dict) and set(gate) == {"interface", "address"})
            require(isinstance(gate["interface"], str) and 0 < len(gate["interface"]) <= 15 and gate["interface"].isascii() and "\0" not in gate["interface"])
            require(isinstance(gate["address"], str) and str(ipaddress.IPv4Address(gate["address"])) == gate["address"])
        horus_web = (production_ports and production_wan and config.get("horus_wan_bundle") is True and
                     Path(command[0]) == HORUS_WAN_WEB)
        services[name] = {"command": command, "child": None, "pid": None, "restarts": 0, "ready": False,
                          "last_exit": None, "status": {}, "attempts": deque(), "due": 0.0,
                          "requires": requires, "network": gate, "paused": False, "terminating": None,
                          "credentials": credentials(item["credentials"], name, horus_web=horus_web) if "credentials" in item else None,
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
    if not production_ports and read_control:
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

    def revoke_wan(state):
        descriptor = state.pop("wan_revocation", None)
        if descriptor is not None:
            os.close(descriptor)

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
        read_revoke = None
        try:
            pass_fds = (web_runtime_fd,) if name == "runtime" and web_runtime_fd is not None else ()
            environment = None
            if state["credentials"] is not None:
                environment = {"PATH": "/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL": "C"}
                if not production_ports:
                    for variable in ("LD_LIBRARY_PATH", "ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS"):
                        if variable in os.environ:
                            environment[variable] = os.environ[variable]
            bootstrap = cow_services and name == "manager"
            config_bootstrap = production_wan and name == "manager-config"
            command = state["command"]
            if name == "net-agent" and wan_guard_fd is not None:
                pass_fds += (wan_guard_fd, *wan_backend_fds)
                command = [*command, "--wan-guard-fd", str(wan_guard_fd)]
            if config_bootstrap and "boot_network_guard" in config:
                read_revoke, state["wan_revocation"] = os.pipe2(os.O_CLOEXEC | os.O_NONBLOCK)
                pass_fds += (read_revoke,)
                command = [*command, "--wan-revocation-fd", str(read_revoke)]
            identity = None if bootstrap or config_bootstrap else state["credentials"]
            drop_bounding = production_ports or name == "net-agent"
            cwd = None
            umask = 0o177
            if production_ports:
                cwd = "/"
                if name == "manager-web":
                    cwd = Path(state["command"][2]).parent / "work"
                    umask = 0o077  # Drogon creates and traverses private work directories.
            child = subprocess.Popen(command, stdin=subprocess.DEVNULL if production_ports else subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
                                     pass_fds=pass_fds,
                                     preexec_fn=lambda: child_setup(parent, identity, drop_bounding=drop_bounding,
                                                                    umask=umask, config_bootstrap=config_bootstrap),
                                     start_new_session=True, cwd=cwd,
                                     env=COW_ENVIRONMENT if bootstrap else environment)
        except (OSError, subprocess.SubprocessError):
            revoke_wan(state)
            state.update(last_exit=126, due=now + 5, ready=False, startup=None)
            state["restarts"] += 1
            dirty = True
            emit({"event": "service_start_failed", "service": name})
            return
        finally:
            if read_revoke is not None:
                os.close(read_revoke)
        state.update(child=child, pid=child.pid, ready=False, status={}, terminating=None, startup=None)
        if process_recorder is not None:
            process_recorder.cache.pop(name, None)
        if state["health"] is not None:
            state["health"].reset()
        if child.stdin is not None:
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
                dependencies = all(dependency_ready(peer) for peer in state["requires"])
                if child is not None and child.poll() is None and (paused or not gate or (production_wan and not dependencies)):
                    state["ready"] = False
                    if state["terminating"] is None:
                        revoke_wan(state)
                        child.terminate()
                        state["terminating"] = now
                        dirty = True
                    elif now - state["terminating"] >= 8:
                        child.kill()
                if child is not None and child.poll() is not None:
                    if name == "net-agent" and wan_backend_fds:
                        install_production_boot_guard(config["boot_network_guard"])
                        owner = services["manager-config"]
                        owner["ready"] = False
                        if owner["status"].get("wan_write_ready"):
                            owner["status"] = {"listening": True, "wan_write_ready": False}
                    revoke_wan(state)
                    state["last_exit"] = child.returncode
                    for stream in (child.stdout, child.stderr):
                        try:
                            selector.unregister(stream)
                        except KeyError:
                            pass
                        buffers.pop(stream.fileno(), None)
                        stream.close()
                    if child.stdin is not None:
                        child.stdin.close()
                    state.update(child=None, pid=None, ready=False, startup=None, due=now + (0.2 if child.returncode == 75 else min(5, 0.2 * 2 ** min(state["restarts"], 5))))
                    if production_ports:
                        state["status"] = {}
                    if process_recorder is not None:
                        process_recorder.cache.pop(name, None)
                    if state["terminating"] is None:
                        state["restarts"] += 1
                    state["terminating"] = None
                    dirty = True
                    emit({"event": "service_exited", "service": name, "code": child.returncode})
                if state["child"] is None and now >= state["due"] and not paused and adopted and gate and dependencies:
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
                    if kind == "control" and stop_on_control_eof:
                        stopping = True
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
                    if production_ports:
                        identity = production_startup(name, value) if kind == "stdout" else None
                        if (not production_wan and name == "manager-config" and kind == "stdout" and
                                state["command"][1] == "--mx05-config" and value == {"event": "production_mx05_listening"}):
                            state["status"] = {"mx05_ready": True}
                            state["ready"] = True
                            dirty = True
                        if (not production_wan and name == "manager-config" and kind == "stdout" and
                                state["command"][1] == "--op03-config" and value == {"event": "production_op03_listening"}):
                            state["status"] = {"op03_ready": True}
                            state["ready"] = True
                            dirty = True
                        if identity is not None:
                            state["status"] = identity
                            state["ready"] = name == "runtime" or (name == "manager-config" and wan_lan is not None and
                                identity.get("wan_write_ready") is True and identity.get("lan_address") == wan_lan)
                            dirty = True
                        if (name == "net-agent" and kind == "stdout" and wan_lan and wan_backend_fds and
                                state["status"].get("managed_backend") and
                                value.get("event") == "production_net_agent_backend_registered" and
                                value.get("dataplane_ready") is False):
                            # A new authenticated session needs a fresh ConfigOwner baseline.
                            state["ready"] = True
                            services["manager-config"]["ready"] = False
                            dirty = True
                        emit({"event": "service_output", "service": name, "data": value, "stream": kind})
                        continue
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
            revoke_wan(state)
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
        if wan_backend_fds:
            install_production_boot_guard(config["boot_network_guard"])
        if production_ports:
            for state in services.values():
                child = state["child"]
                state.update(pid=None, ready=False, status={}, last_exit=child.returncode if child else state["last_exit"])
            publish()


if __name__ == "__main__":
    mode = sys.argv[1] if len(sys.argv) > 1 else ""
    if mode in ("--run-production-ports", "--run-production-wan"):
        try:
            require(len(sys.argv) == 3)
            run_production(sys.argv[2], wan=mode == "--run-production-wan")
        except (OSError, ValueError, KeyError, TypeError, RuntimeError, subprocess.SubprocessError):
            print('{"event":"production_supervision_failed"}', file=sys.stderr)
            sys.exit(1)
    elif mode == "--validate-production-wan":
        try:
            require(len(sys.argv) == 3)
            production_deployment(sys.argv[2], Path(__file__).resolve().parents[2] / "bin", wan=True)
            print('{"event":"production_wan_preflight_passed"}')
        except (OSError, ValueError, KeyError, TypeError, RuntimeError):
            print('{"event":"production_wan_preflight_failed"}', file=sys.stderr)
            sys.exit(1)
    elif mode in ("--horus-ota-bench-services", "--horus-install-services", "--horus-web-install-services"):
        try:
            web = mode == "--horus-web-install-services"
            require(len(sys.argv) == (4 if web else 3))
            run_horus_bench(sys.argv[2], installing=mode != "--horus-ota-bench-services",
                            web_runtime_fd=int(sys.argv[3]) if web else None)
        except COW_ERRORS as error:
            report_cow_failure(error)
            sys.exit(1)
    elif mode in ("--horus-prepare-manager", "--horus-release-source"):
        try:
            require(len(sys.argv) == 2)
            (prepare_horus_manager if mode == "--horus-prepare-manager" else release_horus_source)()
        except COW_ERRORS as error:
            report_cow_failure(error)
            sys.exit(1)
    elif mode in ("--horus-job-inputs", "--horus-release-inputs"):
        try:
            require(len(sys.argv) == (5 if mode == "--horus-job-inputs" else 2))
            make_horus_job_inputs(*sys.argv[2:])
        except COW_ERRORS as error:
            report_cow_failure(error)
            sys.exit(1)
    elif mode == "--horus-web-job-inputs":
        try:
            require(len(sys.argv) == 2)
            make_horus_job_inputs(web=True)
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            print(f"Horus Web OTA job inputs failed: {error}", file=sys.stderr)
            sys.exit(1)
    elif mode in ("--horus-install-prepared", "--horus-cancel-prepared", "--horus-web-install-prepared"):
        try:
            web = mode == "--horus-web-install-prepared"
            require(len(sys.argv) == (3 if web else 2))
            start_or_cancel_horus_install(mode == "--horus-cancel-prepared", int(sys.argv[2]) if web else None)
        except COW_ERRORS as error:
            report_cow_failure(error)
            sys.exit(1)
    elif mode in ("--config-cow-job", "--recover-config-cow-job", "--config-cow-staged-job", "--cancel-config-cow-staged-job",
                  "--config-cow-maintained-job", "--config-cow-b8-cancel-prepared"):
        gate = None
        try:
            maintained = mode == "--config-cow-maintained-job"
            cancel_prepared = mode == "--config-cow-b8-cancel-prepared"
            staged = mode == "--config-cow-staged-job" or maintained or cancel_prepared
            require(len(sys.argv) == (6 if maintained else 4 if staged else 3))
            if maintained:
                gate = RuntimeInstallGate(int(sys.argv[4]), int(sys.argv[5]))
            sys.exit(run_cow_job(sys.argv[2], recovery_only=mode == "--recover-config-cow-job",
                                 staged_transfer=sys.argv[3] if staged else None,
                                 cancel_staged=mode == "--cancel-config-cow-staged-job", runtime_gate=gate,
                                 cancel_prepared_lab=cancel_prepared))
        except COW_ERRORS as error:
            report_cow_failure(error)
            print("COW supervisor stopped. Inspect the completed phases and native journal.", file=sys.stderr)
            sys.exit(1)
        finally:
            if gate is not None:
                gate.close()
    elif mode == "--cow-exec-manager":
        require(len(sys.argv) == 4)
        cow_exec_manager(*sys.argv[2:])
    elif mode in ("--complete-config-cow-job", "--confirm-config-cow-fallback", "--cow-run-services"):
        try:
            require(len(sys.argv) == 3)
            services = sys.argv[2]
            if mode != "--cow-run-services":
                services = complete_cow_job(services, fallback=mode == "--confirm-config-cow-fallback")
            run(services, cow_services=True, stop_on_control_eof=mode == "--cow-run-services")
        except COW_ERRORS as error:
            report_cow_failure(error)
            print("COW post-boot supervision stopped. Inspect the native health and registry records.", file=sys.stderr)
            sys.exit(1)
    else:
        run(sys.argv[1])
