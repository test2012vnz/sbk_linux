"""RL07 / Chặng 4C: kiểm thử multi-process thật cho sbk-edge-ota-coordinator-lab.

Mỗi kịch bản khởi chạy tiến trình C++ thật (không mock), giao tiếp NDJSON qua stdin/stdout, đưa FD
socketpair(AF_UNIX, SOCK_SEQPACKET) thật qua pass_fds cho SeqpacketMaintenanceClient, và mô phỏng reboot bằng cách
tắt hẳn tiến trình cũ rồi khởi chạy tiến trình mới trên cùng thư mục đĩa. FileTrialBackend chỉ là mô hình file marker
của lab: kết quả ở đây KHÔNG chứng minh boot A/B thật (RAUC/bootloader).
"""
import json
import os
import queue
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest

BINARY = sys.argv.pop(1)

BOOT_ID = "a1b2c3d4e5f60718293a4b5c6d7e8f90"
SLOTS = "slot_a:slot_b:slot_a:1.0.0:1.0.0"
SHA = "a" * 64
READ_TIMEOUT = 15.0


def mono_ms():
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1_000_000


def boottime_ms():
    return time.clock_gettime_ns(time.CLOCK_BOOTTIME) // 1_000_000


class Peer(threading.Thread):
    """Runtime giả nói wire protocol seqpacket-lab-v1: trả lại đúng 5 trường kèm `state`."""

    def __init__(self, sock, script=(), default="held"):
        super().__init__(daemon=True)
        self.sock = sock
        self.sock.settimeout(0.05)
        self.script = list(script)
        self.default = default
        self.requests = []
        self._stop_event = threading.Event()
        self.start()

    def run(self):
        while not self._stop_event.is_set():
            try:
                data = self.sock.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                return
            if not data:
                return
            try:
                request = json.loads(data)
            except ValueError:
                return
            self.requests.append(request)
            request["state"] = self.script.pop(0) if self.script else self.default
            try:
                self.sock.send(json.dumps(request).encode())
            except OSError:
                return

    def close(self):
        self._stop_event.set()
        self.join(timeout=2)
        self.sock.close()


class Lab:
    """Một tiến trình sbk-edge-ota-coordinator-lab đang chạy."""

    def __init__(self, job_store, maintenance=None, trial=None, enroll=False, extra=()):
        args = [BINARY, "--job-store", job_store, "--slots", SLOTS]
        self.peer = None
        pass_fds = []
        child_end = None
        if maintenance is not None:
            parent_end, child_end = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            args += ["--maintenance-fd", str(child_end.fileno()), "--boot-id", BOOT_ID]
            pass_fds = [child_end.fileno()]
            self.peer = Peer(parent_end, **maintenance)
        if trial is not None:
            args += ["--trial-dirs", *trial]
            if enroll:
                args.append("--enroll")
        args += list(extra)
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     pass_fds=pass_fds, close_fds=True)
        if child_end is not None:
            child_end.close()
        self.lines = []
        self.stderr = []
        self._out = queue.Queue()
        self._threads = [threading.Thread(target=self._pump_stdout, daemon=True),
                         threading.Thread(target=self._pump_stderr, daemon=True)]
        for thread in self._threads:
            thread.start()

    def _pump_stdout(self):
        for raw in self.proc.stdout:
            self._out.put(raw.decode("utf-8", "replace").rstrip("\n"))
        self._out.put(None)

    def _pump_stderr(self):
        for raw in self.proc.stderr:
            self.stderr.append(raw.decode("utf-8", "replace"))

    def read(self):
        line = self._out.get(timeout=READ_TIMEOUT)
        if line is None:
            raise AssertionError("process closed stdout; stderr=%r" % self.stderr)
        self.lines.append(line)
        return json.loads(line)

    def ready(self):
        event = self.read()
        assert event["event"] == "ready", event
        return event

    def send_raw(self, data):
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def call(self, **request):
        self.send_raw((json.dumps(request) + "\n").encode())
        return self.read()

    def quit(self):
        reply = self.call(op="quit")
        assert reply == {"ok": True, "event": "bye"}, reply
        return self.finish()

    def kill(self):
        self.proc.kill()
        return self.finish()

    def finish(self, timeout=10):
        code = self.proc.wait(timeout=timeout)
        for thread in self._threads:
            thread.join(timeout=5)
        for pipe in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                pipe.close()
            except OSError:
                pass
        if self.peer is not None:
            self.peer.close()
        return code


class Ticker:
    def __init__(self):
        self.now = 1000

    def __call__(self):
        self.now += 10
        return self.now


def hex_of(byte, length):
    return ("%02x" % byte) * length


# TrialHealthGate từ chối probation_ms < 250 (phiếu ghi ~150 ms nhưng đó là dưới ngưỡng tối thiểu của gate).
def write_admission(control_dir, probation_ms=250):
    mono, boot = mono_ms() - 50, boottime_ms() - 50
    document = {
        "format": "sbk.edge.file-backend-admission", "version": 1,
        "binding": {"job": hex_of(0x11, 16), "boot": hex_of(0x22, 16), "release": hex_of(0x33, 32),
                    "hardware": hex_of(0x44, 32), "config": hex_of(0x55, 32), "data": hex_of(0x66, 32),
                    "attempt": 1, "slot": "slot_b"},
        "policy": {"probation_ms": probation_ms, "deadline_ms": 120000, "max_age_ms": 2000, "max_gap_ms": 1500,
                   "suspend_ms": 5, "require_time": True},
        "begin": {"monotonic_ms": mono, "boottime_ms": boot},
        "fallback": {"hardware": hex_of(0x77, 32), "config": hex_of(0x88, 32), "data": hex_of(0x99, 32)},
    }
    fd = os.open(os.path.join(control_dir, "admission.json"), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "w") as handle:
        handle.write(json.dumps(document))


HEALTHY_GATE = {"data_writable": True, "hardware_resolved": True, "config_schema_valid": True, "services_ipc_ready": True,
                "runtime_heartbeat_ok": True, "required_bus_ok": True, "binding_matches_job": True,
                "stable_window_elapsed": True}


class CoordinatorProcess(unittest.TestCase):
    def setUp(self):
        self.base = os.path.realpath(tempfile.mkdtemp(prefix="sbk-ota-coord-"))
        os.chmod(self.base, 0o700)
        self.addCleanup(shutil.rmtree, self.base, True)
        self.labs = []
        self.addCleanup(self._reap)
        self.tick = Ticker()

    def _reap(self):
        for lab in self.labs:
            if lab.proc.poll() is None:
                lab.proc.kill()
                lab.finish()

    def directory(self, name):
        path = os.path.join(self.base, name)
        os.mkdir(path, 0o700)
        os.chmod(path, 0o700)
        return path

    def trial_dirs(self):
        control, journal, backend = (self.directory(n) for n in ("control", "journal", "backend"))
        write_admission(control)
        return (control, journal, backend)

    def start(self, job_store, **kwargs):
        lab = Lab(job_store, **kwargs)
        self.labs.append(lab)
        return lab

    def drive_to_preflight(self, lab, job_id):
        reply = lab.call(op="submit_job", job_id=job_id, idempotency_key="key-" + job_id, release_id="rel-" + job_id,
                         target_version="1.1.0", artifact_sha256=SHA, artifact_bytes=1000, now_ms=self.tick())
        self.assertEqual(reply["status"], 201, reply)
        reply = lab.call(op="begin_download", job_id=job_id, now_ms=self.tick())
        self.assertEqual(reply["status"], 200, reply)
        reply = lab.call(op="complete_download_and_verify", job_id=job_id, verified_sha256=SHA, verified_bytes=1000,
                         signature_valid=True, now_ms=self.tick())
        self.assertEqual(reply["status"], 200, reply)
        reply = lab.call(op="record_preflight", job_id=job_id, board_compatible=True, storage_ok=True,
                         bootloader_ready=True, schema_compatible=True, credential_ok=True, version_allowed=True,
                         detail="ok", now_ms=self.tick())
        self.assertEqual(reply["stage"], "preflight_passed", reply)

    def trigger(self, lab, job_id):
        return lab.call(op="trigger_maintenance", job_id=job_id, deadline_ms=mono_ms() + 900, now_ms=mono_ms())

    def drive_to_boot_trial(self, lab, job_id):
        self.drive_to_preflight(lab, job_id)
        reply = self.trigger(lab, job_id)
        self.assertEqual(reply["status"], 200, reply)
        reply = lab.call(op="record_install_result", job_id=job_id, success=True, now_ms=self.tick())
        self.assertTrue(reply["accepted"], reply)
        self.assertEqual(reply["stage"], "pending_reboot", reply)
        reply = lab.call(op="enter_boot_trial", job_id=job_id, booted_slot=reply["job"]["target_slot"],
                         booted_version=reply["job"]["target_version"], now_ms=self.tick())
        self.assertTrue(reply["accepted"], reply)
        self.assertEqual(reply["stage"], "boot_trial", reply)
        return reply["slots"]

    def reconcile(self, lab, job_id, gate=None, proof=True):
        request = {"op": "reconcile_boot_trial", "job_id": job_id, "now_ms": self.tick(), "gate": gate or HEALTHY_GATE}
        if proof:
            request["proof"] = {}
        return lab.call(**request)

    # 1. Vòng đời trọn vẹn xuyên "reboot": hai tiến trình tuần tự trên cùng đĩa.
    def test_happy_path_across_reboot(self):
        store = self.directory("jobs")
        first = self.start(store, maintenance={"script": ["pending"]})
        ready = first.ready()
        self.assertTrue(ready["has_maintenance"])
        self.assertFalse(ready["has_confirmation"])
        self.assertEqual(ready["status"]["current_job"], None)
        self.drive_to_preflight(first, "job-happy")
        reply = self.trigger(first, "job-happy")
        self.assertEqual(reply["status"], 200, reply)
        self.assertTrue(reply["accepted"], reply)
        self.assertGreaterEqual(len(first.peer.requests), 2, "pending rồi mới held phải hỏi lại")
        self.assertTrue(all(r["op"] == "hold" and r["boot"] == BOOT_ID for r in first.peer.requests))
        reply = first.call(op="record_install_result", job_id="job-happy", success=True, now_ms=self.tick())
        self.assertEqual(reply["stage"], "pending_reboot", reply)
        self.assertEqual(first.quit(), 0)

        trial = self.trial_dirs()
        second = self.start(store, trial=trial, enroll=True)
        ready = second.ready()
        self.assertTrue(ready["has_confirmation"])
        self.assertFalse(ready["has_maintenance"])
        self.assertEqual(ready["status"]["current_job"]["stage"], "pending_reboot", "trạng thái phải giữ từ đĩa")
        status = second.call(op="status")
        self.assertEqual(status["status"]["current_job"]["job_id"], "job-happy")
        job = status["status"]["current_job"]
        reply = second.call(op="enter_boot_trial", job_id="job-happy", booted_slot=job["target_slot"],
                            booted_version=job["target_version"], now_ms=self.tick())
        self.assertEqual(reply["stage"], "boot_trial", reply)

        reply = self.reconcile(second, "job-happy")
        self.assertEqual(reply["status"], 200, reply)
        self.assertEqual(reply["coordinator_detail"], "waiting_health", reply)
        self.assertFalse(reply["backend_confirmed"])
        self.assertEqual(reply["stage"], "boot_trial")
        time.sleep(0.4)  # qua probation 250 ms
        for _ in range(6):
            reply = self.reconcile(second, "job-happy")
            if reply["backend_confirmed"]:
                break
            time.sleep(0.2)
        self.assertTrue(reply["backend_confirmed"], reply)
        self.assertEqual(reply["coordinator_detail"], "confirmed_with_receipt", reply)
        self.assertEqual(reply["stage"], "confirmed", reply)
        self.assertEqual(reply["confirmation_phase_name"], "confirmed", reply)
        reply = second.call(op="mark_reported", job_id="job-happy", now_ms=self.tick())
        self.assertEqual(reply["stage"], "reported", reply)
        reply = second.call(op="reset_to_idle")
        self.assertEqual(reply["status"], 200, reply)
        self.assertEqual(reply["slots"]["active_slot"], "slot_b", reply)
        self.assertEqual(reply["slots"]["last_good_slot"], "slot_b", reply)
        self.assertEqual(second.quit(), 0)

    # 2. B1: rollback_requested không ghi sớm; sau reboot sang slot A mới ghi rollback.
    def test_b1_rollback_not_recorded_early_and_completes_after_reboot(self):
        store = self.directory("jobs")
        trial = self.trial_dirs()
        first = self.start(store, maintenance={}, trial=trial, enroll=True)
        first.ready()
        slots_in_trial = self.drive_to_boot_trial(first, "job-b1")
        gate = dict(HEALTHY_GATE, health_deadline_exceeded=True)
        reply = self.reconcile(first, "job-b1", gate=gate)
        self.assertEqual(reply["confirmation_phase_name"], "rollback_requested", reply)
        self.assertEqual(reply["stage"], "boot_trial", reply)
        self.assertFalse(reply["backend_rolled_back"], reply)
        self.assertEqual(reply["slots"], slots_in_trial, "rollback_requested không được đổi slot của job")
        reply = first.call(op="complete_lab_rollback")
        self.assertTrue(reply["ok"], reply)
        self.assertNotEqual(first.kill(), 0, "kill giả lập mất điện/reboot")

        second = self.start(store, trial=trial)
        ready = second.ready()
        self.assertEqual(ready["status"]["current_job"]["stage"], "boot_trial")
        for _ in range(3):
            reply = self.reconcile(second, "job-b1", proof=False)
            if reply["stage"] == "rollback":
                break
        self.assertNotEqual(reply["reason"], "not_in_boot_trial", reply)
        self.assertEqual(reply["stage"], "rollback", reply)
        self.assertTrue(reply["backend_rolled_back"], reply)
        self.assertFalse(reply["backend_confirmed"], reply)
        self.assertEqual(reply["slots"]["last_good_slot"], "slot_a", reply)
        self.assertEqual(reply["slots"]["active_slot"], "slot_a", reply)
        self.assertEqual(second.quit(), 0)

    # 3. B2: binding lệch thì fail-closed, backend không bao giờ confirmed.
    def test_b2_binding_mismatch_fails_closed(self):
        store = self.directory("jobs")
        trial = self.trial_dirs()
        lab = self.start(store, maintenance={}, trial=trial, enroll=True)
        lab.ready()
        self.drive_to_boot_trial(lab, "job-b2")
        gate = dict(HEALTHY_GATE, binding_matches_job=False)
        for _ in range(2):
            reply = self.reconcile(lab, "job-b2", gate=gate)
            self.assertEqual(reply["status"], 409, reply)
            self.assertEqual(reply["reason"], "trial_binding_mismatch", reply)
            self.assertFalse(reply["backend_confirmed"], reply)
            self.assertEqual(reply["stage"], "boot_trial", reply)
        status = lab.call(op="status")
        self.assertNotEqual(status["confirmation_phase"], 3, "backend không được confirmed")
        self.assertEqual(lab.quit(), 0)
        # Sau restart vẫn chưa confirmed (marker trên đĩa chưa bị đổi).
        again = self.start(store, trial=trial)
        again.ready()
        status = again.call(op="status")
        self.assertNotEqual(status["confirmation_phase"], 3, status)
        self.assertEqual(status["status"]["current_job"]["stage"], "boot_trial")
        self.assertEqual(again.quit(), 0)

    # 4. Maintenance denied trên SOCK_SEQPACKET thật rồi cancel_job.
    def test_maintenance_denied_then_cancel(self):
        store = self.directory("jobs")
        lab = self.start(store, maintenance={"default": "denied"})
        lab.ready()
        self.drive_to_preflight(lab, "job-denied")
        reply = self.trigger(lab, "job-denied")
        self.assertEqual(reply["status"], 409, reply)
        self.assertEqual(reply["reason"], "maintenance_deferred", reply)
        self.assertEqual(reply["stage"], "deferred", reply)
        self.assertGreaterEqual(len(lab.peer.requests), 1)
        reply = lab.call(op="cancel_job", job_id="job-denied", now_ms=self.tick())
        self.assertEqual(reply["status"], 200, reply)
        self.assertEqual(reply["stage"], "cancelled", reply)
        self.assertEqual(lab.quit(), 0)

    # 5. Fail-closed: thiếu --maintenance-fd, state hỏng, dòng quá lớn, không rò đường dẫn.
    def test_fail_closed_paths_and_no_path_leak(self):
        store = self.directory("jobs")
        lab = self.start(store)
        ready = lab.ready()
        self.assertFalse(ready["has_maintenance"])
        self.drive_to_preflight(lab, "job-nomaint")
        reply = self.trigger(lab, "job-nomaint")
        self.assertEqual(reply["status"], 503, reply)
        self.assertEqual(reply["reason"], "maintenance_client_unavailable", reply)

        bad = {"ok": False, "status": 400, "error": "bad_request"}
        self.assertEqual(lab.call(op="no_such_op"), bad)
        self.assertEqual(lab.call(op="status", unexpected=1), bad)
        self.assertEqual(lab.call(op="begin_download", job_id="x"), bad)
        lab.send_raw(b"{not json\n")
        self.assertEqual(lab.read(), bad)
        lab.send_raw(b'{"op":"status","pad":"' + b"x" * 20000 + b'"}\n')
        self.assertEqual(lab.read(), bad)
        self.assertEqual(lab.call(op="status")["ok"], True, "vẫn sống sau dòng quá lớn")
        self.assertEqual(lab.quit(), 0)

        state_path = os.path.join(store, "ota_job_state.json")
        with open(state_path, "rb") as handle:
            original = handle.read()
        corrupt = original[:-5] + b"XXXXX" if len(original) > 10 else b"corrupt"
        self.assertNotEqual(corrupt, original)
        with open(state_path, "wb") as handle:
            handle.write(corrupt)
        broken = self.start(store)
        self.assertNotEqual(broken.finish(), 0)
        with open(state_path, "rb") as handle:
            self.assertEqual(handle.read(), corrupt, "file hỏng không được bị xóa hay ghi đè")
        self.assertNotIn(self.base, "".join(broken.stderr))
        self.assertEqual(broken.lines, [])

        for current in self.labs:
            for line in current.lines + current.stderr:
                for marker in (self.base, "/tmp", "/dev/shm"):
                    self.assertNotIn(marker, line)

    def test_missing_store_is_not_created(self):
        missing = os.path.join(self.base, "does-not-exist")
        lab = self.start(missing)
        self.assertNotEqual(lab.finish(), 0)
        self.assertFalse(os.path.exists(missing))


if __name__ == "__main__":
    unittest.main()
