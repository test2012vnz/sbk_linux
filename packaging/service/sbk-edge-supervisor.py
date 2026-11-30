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


def write_marker(path, value):
    data = json.dumps(value, separators=(",", ":")).encode()
    require(len(data) <= 8192)
    temporary = path.with_name(path.name + ".new")
    try:
        descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
        with os.fdopen(descriptor, "wb") as stream:
            require(stat.S_ISREG(os.fstat(stream.fileno()).st_mode))
            stream.write(data)
            stream.flush()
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
        fields = Path(f"/proc/{pid}/stat").read_text().rpartition(")")[2].split()
        return None if fields[0] == "Z" else fields[19]
    except (FileNotFoundError, ProcessLookupError):
        return None


def child_setup(parent):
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
                          "requires": requires, "network": gate, "paused": False, "terminating": None}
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

    def persist_maintenance(candidate):
        write_marker(maintenance_file, candidate)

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
        temporary = status_file.with_name(status_file.name + ".new")
        descriptor = os.open(temporary, os.O_CREAT | os.O_TRUNC | os.O_WRONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
        with os.fdopen(descriptor, "w") as stream:
            json.dump({"schema_version": 1, "services": public, "maintenance": maintenance}, stream)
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
            child = subprocess.Popen(state["command"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     bufsize=0, preexec_fn=lambda: child_setup(parent), start_new_session=True)
        except OSError:
            state.update(last_exit=126, due=now + 5, ready=False)
            state["restarts"] += 1
            dirty = True
            emit({"event": "service_start_failed", "service": name})
            return
        state.update(child=child, pid=child.pid, ready=False, status={}, terminating=None)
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
                    state.update(child=None, pid=None, ready=False, due=now + (0.2 if child.returncode == 75 else min(5, 0.2 * 2 ** min(state["restarts"], 5))))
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
            if dirty:
                publish()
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
                    if kind == "stdout" and name == reset_owner and value.get("event") == "factory_reset" and maintenance and maintenance["phase"] == "quiesced" and value.get("token") == maintenance["token"] and value.get("outcome") in {"completed", "aborted"}:
                        candidate = dict(maintenance, phase=value["outcome"])
                        persist_maintenance(candidate)
                        maintenance = candidate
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
