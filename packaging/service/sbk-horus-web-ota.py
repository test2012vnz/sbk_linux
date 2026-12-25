#!/usr/bin/env python3
"""Horus compact OTA intake. Only Manager Web can connect to this socket."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import fcntl
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import socket
import stat
import struct
import subprocess
import time


STAGE = Path("/run/horus/ota/stage")
CONTROL = STAGE / "control"
REQUEST = CONTROL / "web-upload.json"
UPLOAD = CONTROL / "incoming.raucb"
PART = CONTROL / ".web-upload.part"
STATE = CONTROL / "web-state.json"
SOCKET = Path("/run/horus/web-ota/ingress.sock")
ROOT = "/usr/libexec/sbk-edge/sbk-edge-horus-root"
SUPERVISOR = ("/usr/bin/python3", "-I", "-B", "/usr/libexec/sbk-edge/sbk-edge-supervisor.py")
NORMAL_UNIT = "sbk-horus-ota-supervisor.service"
ROOT_UNIT = "sbk-horus-ota-root.service"
REGISTRY = Path("/data/horus-ota/manager/registry/registry.json")
WEB_UID = 1104
BUNDLE_LIMIT = 50 * 1024 * 1024
TRANSFER_SECONDS = 300
IDLE_SECONDS = 5
BLOCK = 128 * 1024
STATES = {"installed": 32, "confirmed": 33, "rolled_back": 34, "verifying": 40,
          "verified": 41, "installing": 42, "trial": 43, "verification_failed": 44,
          "install_failed": 45}
REPLACEABLE = {"verification_failed", "confirmed", "rolled_back"}


def sync_dir(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def save(path, value):
    temporary = path.with_name("." + path.name + ".next")
    temporary.unlink(missing_ok=True)
    with temporary.open("xb") as output:
        output.write(json.dumps(value, separators=(",", ":")).encode())
        output.flush()
        os.fsync(output.fileno())
    os.replace(temporary, path)
    sync_dir(path.parent)


def read(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK), "rb") as stream:
        info = os.fstat(stream.fileno())
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_nlink != 1 or
                stat.S_IMODE(info.st_mode) != 0o600 or info.st_size > 8192):
            raise ValueError("unprotected OTA state")
        return json.load(stream)


def command(*args, timeout=35, check=True, pass_fds=(), capture_errors=False):
    result = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE if capture_errors else None,
                            timeout=timeout, check=False, pass_fds=pass_fds,
                            env={"PATH": "/usr/bin:/usr/sbin", "LC_ALL": "C"})
    if result.stderr:
        os.write(2, result.stderr)
    if check and result.returncode:
        raise subprocess.CalledProcessError(result.returncode, args, result.stdout, result.stderr)
    return result.stdout


def systemctl(*args, timeout=20):
    return command("/usr/bin/systemctl", *args, timeout=timeout).decode().strip()


def root_status():
    return json.loads(command(ROOT, "status"))


def boot_id():
    return Path("/proc/sys/kernel/random/boot_id").read_text().strip()


def transition(job, state, **fields):
    value = dict(job, state=state, **fields)
    save(STATE, value)
    print(json.dumps({"event": "horus_web_ota", "job": value["job"], "state": state}), flush=True)
    return value


def load_state():
    try:
        return read(STATE)
    except FileNotFoundError:
        return None


@contextmanager
def candidate_lock():
    flags = os.O_CREAT | os.O_RDWR | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(STAGE / "candidate.ota-lock", flags, 0o600), "rb") as lock:
        info = os.fstat(lock.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_nlink != 1 or info.st_size or info.st_mode & 0o077:
            raise ValueError("unprotected staging lock")
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


def verify(job):
    with candidate_lock():
        if ("target" in job or "manifest" in job) and not can_retry_before_install(job):
            transition(job, "install_failed")
            return
        verify_candidate(job)


def verify_candidate(job):
    try:
        proof = json.loads(command(ROOT, "verify-web-candidate"))
        if proof["event"] != "horus_ota_web_verified" or proof["job"] != job["job"] or proof["target"] not in ("A", "B"):
            raise ValueError("unbound verification result")
        target = "slot-" + proof["target"].lower()
        if (("target" in job and job["target"] != target) or ("manifest" in job and job["manifest"] != proof["manifest"])):
            raise ValueError("verification changed the previous target")
        transition(job, "verified", target=target, manifest=proof["manifest"])
    except (OSError, ValueError, KeyError, subprocess.SubprocessError):
        # The Root removes a rejected signed-staging identity. Leave any
        # indeterminate rename alone for protected recovery.
        if not any((STAGE / "candidate" / name).exists() for name in ("ready", "incoming")):
            UPLOAD.unlink(missing_ok=True)
            REQUEST.unlink(missing_ok=True)
            sync_dir(CONTROL)
        transition(job, "verification_failed")


def await_health(job=None, supervisor=None):
    deadline = time.monotonic() + 45
    status = Path("/run/horus/ota/supervisor/status.json")
    while time.monotonic() < deadline:
        if supervisor is not None and supervisor.poll() is not None:
            raise ValueError("install Supervisor exited")
        try:
            response = json.loads(status.read_bytes())
            report, services = response["health"], response["services"]
            if not job and report["trial_candidate"] is True:
                return
            if (job and response["process_evidence"]["pid"] == supervisor.pid and
                    report["generation_consistent"] is True):
                plan = read(CONTROL / "install-plan.json")
                plan_bytes = json.dumps(plan, sort_keys=True, separators=(",", ":")).encode() + b"\n"
                manager = services["manager"]["health"]
                if (plan["job_id"] == job["job"] and manager["state"] == "degraded" and
                        manager["scope"]["held_source_plan"] == hashlib.sha256(plan_bytes).hexdigest() and
                        all(services[name]["health"]["state"] == "healthy" for name in ("runtime", "connector"))):
                    return
        except (OSError, ValueError, KeyError):
            pass
        time.sleep(0.5)
    raise TimeoutError("Horus health did not reach the required state")


def write_slot(channel, job, supervisor):
    for attempt in range(5):
        try:
            return command(*SUPERVISOR, "--horus-web-install-prepared", str(channel),
                           timeout=40, pass_fds=(channel,), capture_errors=True)
        except subprocess.CalledProcessError as error:
            journal = error.stderr or b""
            acknowledged = b'"event":"horus_runtime_maintenance"' in error.output
            if acknowledged and b'"reason":"install_reference_publication_incomplete"' in journal:
                return error.output
            before_effect = (b"horus staged install: Manager readiness" in journal or
                             b'"reason":"install_manager_catalog_expired_' in journal or
                             b'"reason":"install_manager_catalog_unavailable_' in journal or
                             b'"reason":"install_supervisor_evidence"' in journal or
                             (b'"reason":"install_manager_unprepared"' in journal and
                              b'"phase":"availability"' in journal))
            if acknowledged or not before_effect or attempt == 4:
                raise
            time.sleep(1)
            await_health(job, supervisor)


def stop_supervisor(supervisor):
    supervisor.terminate()
    try:
        supervisor.wait(timeout=15)
    except subprocess.TimeoutExpired:
        supervisor.kill()
        supervisor.wait()


def publish_written_slot(job):
    # Root already has an install receipt. A fresh install Supervisor
    # restores Runtime health for the existing Manager hold and prepare.
    supervisor = subprocess.Popen((*SUPERVISOR, "--horus-install-services",
        "/etc/sbk-edge/horus-ota/supervisor.json"), stdin=subprocess.DEVNULL)
    try:
        await_health(job, supervisor)
        for attempt in range(4):
            try:
                return command(ROOT, "publish-installed", capture_errors=True)
            except subprocess.CalledProcessError as error:
                proof = error.stderr or b""
                transient = (b'"phase":"availability"' in proof and
                             (b'"reason":"install_manager_unprepared"' in proof or
                              b'horus installed reference: publish_manager_scope' in proof))
                if not transient or attempt == 3:
                    raise
                time.sleep(1)
    finally:
        stop_supervisor(supervisor)


def install(job):
    changed = False
    try:
        selected = root_status()
        if selected["trial"] or selected["remaining_trials"] or selected["slot"] == job["target"]:
            raise ValueError("stale verified target")
        await_health()
        command(*SUPERVISOR, "--horus-web-job-inputs")
        plan = read(CONTROL / "install-plan.json")
        request = read(CONTROL / "install-request.json")
        if plan["job_id"] != job["job"] or plan["target_release_sha256"] != job["manifest"]:
            raise ValueError("unbound install plan")
        job = transition(job, "installing", source=selected["slot"], origin_boot=boot_id(),
                         source_generation=selected["stable_generation"], generation=request["generation"])
        command(ROOT, "stage-candidate")
        command(ROOT, "reserve-install")
        changed = True
        systemctl("stop", NORMAL_UNIT)
        # Stopping the service waits for its control group to exit. The new
        # Supervisor publishes the plan-bound source hold before Root writes.
        for attempt in range(3):
            try:
                command(*SUPERVISOR, "--horus-prepare-manager", timeout=60)
                break
            except subprocess.CalledProcessError:
                # An unfinished durable target needs recovery. Retry only
                # the same operation before Manager has published its row.
                registry = json.loads(REGISTRY.read_bytes())
                if attempt == 2 or any(row["plan"]["job_id"] == job["job"] for row in registry["jobs"]):
                    raise
                time.sleep(1)
        Path("/run/horus/ota/supervisor").mkdir(mode=0o750, exist_ok=True)
        root_end, runtime_end = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        with root_end, runtime_end:
            supervisor = subprocess.Popen((*SUPERVISOR, "--horus-web-install-services",
                "/etc/sbk-edge/horus-ota/supervisor.json", str(runtime_end.fileno())),
                stdin=subprocess.DEVNULL, pass_fds=(runtime_end.fileno(),))
            runtime_end.close()
            try:
                await_health(job, supervisor)
                installed = write_slot(root_end.fileno(), job, supervisor)
            finally:
                stop_supervisor(supervisor)
        results = [json.loads(line) for line in installed.splitlines() if line.startswith(b"{")]
        if not any(row.get("event") == "horus_runtime_maintenance" and row["state"] == "quiesced" for row in results):
            raise ValueError("Runtime quiesce receipt missing")
        if not any(row.get("event") == "horus_ota_installed" for row in results):
            publication = publish_written_slot(job)
            results.extend(json.loads(line) for line in publication.splitlines() if line.startswith(b"{"))
        if not any(row.get("event") == "horus_ota_installed" and row.get("job") == job["job"] and
                   row.get("slot") == job["target"] for row in results):
            raise ValueError("installed reference unbound")
        job = transition(job, "installed", runtime_quiesced=True)
        armed = json.loads(command(ROOT, "arm"))
        if armed["event"] != "horus_ota_arm" or armed["journal_error"] or armed["media_error"]:
            raise ValueError("trial arm refused")
        transition(job, "installed", armed=True)
        systemctl("--no-block", "reboot")
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(json.dumps({"event": "horus_web_install_error", "kind": type(error).__name__}), flush=True)
        current = load_state()
        if current and current.get("armed"):
            return  # Recovery must use Root's armed state.
        transition(job, "install_failed")
        if changed:
            systemctl("start", NORMAL_UNIT)


def observe(job):
    if not job.get("armed") or job["state"] not in ("installed", "trial"):
        return
    if boot_id() == job["origin_boot"]:
        if root_status()["remaining_trials"] == 2:
            systemctl("--no-block", "reboot")
        return
    # After committing the new stable slot, the current command line still
    # identifies a trial. Root's status deliberately rejects that stale pair.
    journal = command("/usr/bin/journalctl", "-b", "-u", ROOT_UNIT, "-o", "cat", "-n", "24", "--no-pager", timeout=5)
    phases = set()
    for line in journal.splitlines():
        if line.startswith(b'{"event":"horus_ota_after_boot"'):
            receipt = json.loads(line)
            if receipt["journal_error"] == receipt["media_error"] == 0:
                phases.add(receipt["phase"])
    if 3 in phases:
        systemctl("--no-block", "reboot")
        return
    selected = root_status()
    if selected["trial"] and selected["slot"] == job["target"]:
        if job["state"] != "trial":
            job = transition(job, "trial")
        return
    if selected["trial"] or selected["remaining_trials"]:
        return
    if selected["slot"] == job["target"] and selected["stable_generation"] == job["source_generation"] + 1:
        if 4 not in phases:
            return
        outcome = "confirmed"
    elif selected["slot"] == job["source"] and selected["stable_generation"] == job["source_generation"]:
        outcome = "rolled_back"
    else:
        return
    command(*SUPERVISOR, "--horus-release-inputs")
    systemctl("stop", NORMAL_UNIT)
    try:
        command(*SUPERVISOR, "--horus-release-source", timeout=60)
    finally:
        systemctl("start", NORMAL_UNIT)
    REQUEST.unlink(missing_ok=True)
    sync_dir(CONTROL)
    transition(job, outcome)


def receive(peer, stream, identity, duplicate):
    job, digest, count = identity
    deadline = time.monotonic() + TRANSFER_SECONDS
    output = None
    sha = hashlib.sha256()
    try:
        if not duplicate:
            output = PART.open("xb")
        size = 0
        while size < count:
            seconds = deadline - time.monotonic()
            if seconds <= 0:
                raise TimeoutError
            peer.settimeout(min(IDLE_SECONDS, seconds))
            block = stream.read1(min(BLOCK, count - size))
            if not block:
                return 12
            sha.update(block)
            if output is not None:
                output.write(block)
            size += len(block)
        if stream.read(1) != b"\1" or stream.read(1):
            return 12
        if not hmac.compare_digest(sha.hexdigest(), digest):
            return 9
        if duplicate:
            return 0
        output.flush()
        os.fsync(output.fileno())
        state = {"job": job, "sha256": digest, "bytes": count}
        save(REQUEST, f"installed-catalog {job} {digest} {count}")
        os.link(PART, UPLOAD, follow_symlinks=False)
        PART.unlink()
        sync_dir(CONTROL)
        transition(state, "verifying")
        return 0
    finally:
        if output is not None:
            output.close()
            PART.unlink(missing_ok=True)


def can_retry_before_install(job):
    # The first durable transition after plan creation adds effect lineage.
    # Accept the legacy preflight-failure shape, with a second check for an
    # interrupted plan publication and any evidence that staging is owned.
    if set(job) != {"job", "sha256", "bytes", "state", "target", "manifest"} or job["state"] not in ("install_failed", "verifying"):
        return False
    candidate = STAGE / "candidate"
    if any(os.path.lexists(path) for path in (UPLOAD, PART, STAGE / "candidate.ota-job", candidate / "incoming")):
        return False
    requested = f"installed-catalog {job['job']} {job['sha256']} {job['bytes']}"
    if read(REQUEST) != requested or read(candidate / "ready/identity.json") != {
        "format": "sbk.edge.staged-artifact.v1", "job": job["job"], "sha256": job["sha256"], "bytes": job["bytes"],
    }:
        return False
    for name, field in (("install-plan.json", "job_id"), ("install-request.json", "candidate")):
        path = CONTROL / name
        if not os.path.lexists(path):
            continue
        record = read(path)
        if not isinstance(record, dict) or not isinstance(record.get(field), str) or record[field] in (job["job"], requested):
            return False
    return True


def handle(peer):
    credentials = peer.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize("3i"))
    if struct.unpack("3i", credentials)[1] != WEB_UID:
        return
    peer.settimeout(IDLE_SECONDS)
    with peer.makefile("rb") as stream:
        line = stream.readline(111)
        request = re.fullmatch(rb"(status|install) ([0-9a-f]{32})\n", line)
        if request:
            mode, token = (word.decode() for word in request.groups())
            job = load_state()
            if not job or job["job"] != token:
                peer.sendall(b"\x07")
                return
            if mode == "install":
                if job["state"] == "verified":
                    job = transition(job, "installing")
                elif job["state"] == "install_failed":
                    with candidate_lock():
                        if not can_retry_before_install(job):
                            peer.sendall(b"\x03")
                            return
                        job = transition(job, "verifying")
                elif job["state"] in ("verifying", "verification_failed"):
                    peer.sendall(b"\x03")
                    return
            peer.sendall(bytes([STATES[job["state"]]]))
            return

        raw = re.fullmatch(rb"([0-9a-f]{32}) ([0-9a-f]{64}) ([1-9][0-9]{0,7})\n", line)
        if not raw:
            peer.sendall(b"\x01")
            return
        token, digest, size = (word.decode() for word in raw.groups())
        size = int(size)
        if not int(token, 16) or not int(digest, 16) or size > BUNDLE_LIMIT:
            peer.sendall(b"\x04")
            return
        with candidate_lock():
            job = load_state()
            duplicate = job and token == job["job"]
            if duplicate:
                if digest != job["sha256"] or size != job["bytes"]:
                    peer.sendall(b"\x03")
                    return
            elif ((job and job["state"] not in REPLACEABLE) or UPLOAD.exists() or REQUEST.exists() or
                    (STAGE / "candidate.ota-job").exists() or
                    any((STAGE / "candidate" / name).exists() for name in ("ready", "incoming"))):
                peer.sendall(b"\x03")
                return
            space = os.statvfs(CONTROL)
            if not duplicate and space.f_bavail * space.f_frsize < size + 4 * 1024 * 1024:
                peer.sendall(b"\x05")
                return
            peer.sendall(bytes([receive(peer, stream, (token, digest, size), duplicate)]))


def main():
    os.umask(0o077)
    info = CONTROL.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o077 or not os.path.ismount(STAGE):
        raise ValueError("unprotected staging mount")
    # Recover only this service's incomplete hard-link publication. Root
    # rejects the candidate until its sole protected name is durable.
    if PART.exists() and UPLOAD.exists() and PART.samefile(UPLOAD):
        PART.unlink()
        sync_dir(CONTROL)
    else:
        PART.unlink(missing_ok=True)
    initial = load_state()
    if REQUEST.exists() and UPLOAD.exists() and (not initial or initial["state"] in REPLACEABLE):
        kind, job, digest, size = read(REQUEST).split()
        if kind != "installed-catalog":
            raise ValueError("unknown candidate request")
        initial = transition({"job": job, "sha256": digest, "bytes": int(size)}, "verifying")
    elif REQUEST.exists() and not UPLOAD.exists() and (not initial or initial["state"] in REPLACEABLE) and not any(
            (STAGE / "candidate" / name).exists() for name in ("ready", "incoming")):
        REQUEST.unlink()
        sync_dir(CONTROL)
    if initial and initial["state"] in ("installing", "installed") and not initial.get("armed"):
        transition(initial, "install_failed")
    SOCKET.unlink(missing_ok=True)
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener, ThreadPoolExecutor(max_workers=1) as worker:
        listener.bind(str(SOCKET))
        os.chown(SOCKET, 0, WEB_UID)
        os.chmod(SOCKET, 0o660)
        listener.listen(2)
        listener.settimeout(1)
        task = None
        retry_after = 0
        while True:
            if task is not None and task.done():
                try:
                    task.result()
                except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
                    print(json.dumps({"event": "horus_web_ota_wait", "kind": type(error).__name__}), flush=True)
                task = None
                retry_after = time.monotonic() + 3
            state = load_state()
            if state and task is None and time.monotonic() >= retry_after:
                action = {"verifying": verify, "installing": install, "installed": observe, "trial": observe}.get(state["state"])
                if action is not None:
                    task = worker.submit(action, state)
            try:
                peer, _ = listener.accept()
            except TimeoutError:
                continue
            with peer:
                try:
                    handle(peer)
                except (OSError, ValueError, KeyError):
                    try:
                        peer.sendall(b"\x0c")
                    except OSError:
                        pass


if __name__ == "__main__":
    main()
