"""Exercise the real supervisor with simulated LAB actors and kernel credential sockets."""
import contextlib
import io
import json
import os
from pathlib import Path
import re
import runpy
import select
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock


SUPERVISOR = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"
ACTOR = r'''#!/usr/bin/python3
import hashlib
import json
import os
from pathlib import Path
import signal
import socket
import select
import stat
import struct
import sys
import time

root = Path(sys.argv[0]).parent
mode, path = sys.argv[1:]
path = Path(path)
raw = path.read_bytes()
policy = json.loads(raw)
assert path.parent.parent == Path("/run") and stat.S_IMODE(path.parent.stat().st_mode) == 0o700
if mode != "fixture-services":
    assert stat.S_IMODE(path.stat().st_mode) == 0o400
behavior = (root / "behavior").read_text()
with (root / "launched").open("a") as log:
    log.write(f"{path.stem} {os.getpid()}\n")

def event(name, **fields):
    print(json.dumps(dict(event=name, **fields)), flush=True)

def exchange(fd, peer, outgoing, incoming, initiate, preflight=False):
    with socket.socket(fileno=fd) as sock:
        sock.settimeout(3)
        assert sock.type == socket.SOCK_SEQPACKET
        assert sock.getsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED) == 1
        def receive(expected):
            data, ancillary, flags, _ = sock.recvmsg(32, socket.CMSG_SPACE(12))
            assert not flags and data == expected
            [(level, kind, credentials)] = ancillary
            assert (level, kind) == (socket.SOL_SOCKET, socket.SCM_CREDENTIALS)
            assert struct.unpack("3i", credentials) == (peer, os.getuid(), os.getgid())
        if preflight:
            if initiate:
                sock.sendall(b"SBKPRE1?")
                receive(b"SBKPRE1!")
            else:
                receive(b"SBKPRE1?")
                sock.sendall(b"SBKPRE1!")
        if initiate:
            sock.sendall(outgoing)
        receive(incoming)
        if not initiate:
            sock.sendall(outgoing)

def stopped(role):
    return all(not Path("/proc", line.split()[1]).exists() for line in (root / "launched").read_text().splitlines()
               if line.split()[0] == role)

def host_boot():
    return Path("/proc/sys/kernel/random/boot_id").read_text().strip().replace("-", "")

if mode == "fixture-services":
    status = Path(policy["status_file"])
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    while True:
        pid = os.getpid()
        data = {"process_evidence": {"pid": pid, "boot": host_boot(), "sampled_ms": int(time.monotonic() * 1000)},
                "maintenance": None, "health": {"trial_candidate": True}}
        staged = status.with_suffix(".next")
        staged.write_text(json.dumps(data))
        staged.chmod(0o600)
        staged.replace(status)
        time.sleep(0.025)
elif mode in ("--serve-config-target", "--serve-config-fallback", "--serve-config-window-target", "--serve-config-window-fallback"):
    assert not stopped("services")
    rolling = mode.startswith("--serve-config-window-")
    assert policy["version"] == (2 if rolling else 6)
    boot = host_boot()
    fallback = mode.endswith("-fallback")
    slot = "A" if (fallback and behavior != "wrong-slot") or behavior == "fallback" else "B"
    job = "b" * 32 if behavior == "wrong-job" else "a" * 32
    evidence = dict(job=job, boot=boot, slot=slot, production_admission=False)
    event("uboot_generation_health_source", **evidence,
          binding={"generation": 12, "job": job, "source_slot": "A", "target_slot": "B"})
    confirmed = {"resume": "uboot_health_resume", "no-effect": "uboot_health_no_effect_resume"}.get(
        behavior, "uboot_scoped_confirmation")
    main = dict(development_file_backend=False, development_confirmation_channel=True, install_authority=False,
                phase=3, reason=12, health=0, stable_ms=0, revision=3, journal_phase=3, operation="8" * 32,
                confirm_calls=0 if behavior == "resume" else 1, rollback_calls=0, input_sequence=1,
                owner_updater_pid=os.getpid())
    if behavior == "main-before-root": event("update_status", **main)
    event(confirmed, **evidence, journal_version=5, updater_pid=os.getpid(),
          operation="bad" if behavior == "invalid-operation" else "8" * 32)
    if behavior == "main-missing": sys.exit(0)
    if behavior == "slow-main":
        assert not select.select([sys.stdin], [], [], 0.075)[0], "quit before Main receipt"
    if behavior == "main-wrong-operation": main["operation"] = "9" * 32
    if behavior == "main-wrong-pid": main["owner_updater_pid"] += 1
    if behavior == "main-wrong-journal": main["journal_phase"] = 2
    if behavior == "main-file-backend": main["development_file_backend"] = True
    if behavior == "main-install-authority": main["install_authority"] = True
    if behavior == "main-bool-phase": main["phase"] = True
    if behavior == "main-ack-only": main.update(phase=2, journal_phase=2, reason=5)
    if behavior == "main-rate-limited":
        event("update_status", **dict(main, reason=9))
        assert not select.select([sys.stdin], [], [], 0.075)[0], "quit before verified Main re-observation"
    event("update_status", **main)
    if behavior in ("main-ack-only", "main-bool-phase"): sys.exit(0)
    if behavior == "main-duplicate":
        main["input_sequence"] += 1
        event("update_status", **main)
    if behavior == "main-conflicting":
        main["operation"] = "9" * 32
        event("update_status", **main)
    request = sys.stdin.readline()
    if request == "quit\n":
        (root / "health-drained").touch()
    if behavior == "health-exit-failed":
        sys.exit(3)
elif mode == "run-config-cow":
    if behavior == "stdin-lifetime":
        assert not select.select([sys.stdin], [], [], 0.02)[0], "Manager stdin closed before readiness"
    digest = hashlib.sha256(raw).hexdigest()
    if behavior == "wrong-manager" and path.stem == "hold-manager":
        digest = "1" * 64
    event("listening", startup={"schema_id": "sbk.manager.run-config", "schema_version": policy["schema_version"], "sha256": digest})
    if path.stem == "install-manager":
        assert set(policy["root_install"]) == {"peer_key", "prepared_peer_key", "plan_path", "actor_id"}
        if behavior == "distinct-keys":
            assert policy["root_install"]["peer_key"] == "/manager-keys/source"
            assert policy["root_install"]["prepared_peer_key"] == "/manager-keys/prepared"
    else:
        scope = policy["root_activation" if path.stem == "activate-manager" else "root_writer"]
        assert scope["peer_key"] == ("/manager-keys/source" if behavior == "distinct-keys" else "/keys/source")
        assert scope.get("preflight_ready", False) == (behavior == "preflight")
        exchange(scope["descriptor"], scope["root_pid"], b"challenge", b"reply", True, scope.get("preflight_ready", False))
        pin = path.stem == "prepare-manager" and "abandonment_root" in policy["config_branches"]
        assert ("prepare_descriptor" in scope) == pin
        if pin:
            assert scope["prepare_descriptor"] != scope["descriptor"]
            exchange(scope["prepare_descriptor"], scope["root_pid"], b"inode", b"durable", True)
    while True:
        time.sleep(1)
elif mode == "--reserve-config-generation":
    event("config_branch_reservations_ready", production_admission=False, job="a" * 32, generation=12,
          plan_sha256=hashlib.sha256(Path(policy["plan_path"]).read_bytes()).hexdigest(),
          metadata_reservation_id=policy["metadata"]["reservation_id"],
          record_reservation_id=policy["records"]["reservation_id"],
          registry_id="c" * 32, reset_epoch="d" * 32, reset_generation=2)
elif mode in ("--config-branch-write", "--activate-config-generation", "--release-config-fallback"):
    assert not {"manager_peer_key", "manager_prepared_peer_key", "preflight_ready"} & policy["manager"].keys()
    activate = mode == "--activate-config-generation"
    event("config_branch_activation_ready" if activate else "config_branch_writer_ready", production_admission=False)
    peer = policy["broker"]
    assert (peer["uid"], peer["gid"]) == (20001, 20002)
    assert peer.get("preflight_ready", False) == (behavior == "preflight")
    exchange(peer["descriptor"], peer["manager_pid"], b"reply", b"challenge", False, peer.get("preflight_ready", False))
    pin = path.stem == "prepare-root" and "abandonment_root" in policy["records"]
    assert ("prepare_manager_startup" in policy) == ("prepare_descriptor" in peer) == pin
    if pin:
        assert peer["prepare_descriptor"] != peer["descriptor"]
        assert Path(policy["prepare_manager_startup"]) == root / "startup"
        exchange(peer["prepare_descriptor"], peer["manager_pid"], b"durable", b"inode", False)
        (root / "b8-pin-channel").touch()
    if activate:
        assert policy["scope"]["registry_revision"] == 14
        if behavior == "lost-activation-result":
            sys.exit(2)
        event("uboot_generation_activated", production_admission=False,
              receipt={"generation": 12, "outcome": "activated", "recovered": False})
    else:
        if policy["scope"]["operation"] == "release_source":
            assert stopped("health-root") and stopped("services")
            assert policy["scope"]["operation_id"] == "9" * 32
            if mode == "--release-config-fallback":
                assert policy["scope"]["active_branch_id"] == "f" * 32
                assert policy["confirmation"] == {"boot": host_boot(), "generation": 12, "operation": "8" * 32}
                if behavior == "release-rejected":
                    event("config_branch_writer_result", production_admission=False, state="rejected", registry_revision=0)
                    sys.exit(1)
            revision = 14 if behavior == "release-resumed" else 15
            event("config_branch_writer_result", production_admission=False, state="observed", registry_revision=revision)
            sys.exit(0)
        prepare = policy["scope"]["operation"] == "prepare"
        assert policy["scope"]["operation_id"] == json.loads(Path(policy["scope"]["plan_path"]).read_bytes())["operation_id"]
        assert policy["scope"]["registry_revision"] == (11 if prepare else 10)
        result = dict(production_admission=False, state="observed", registry_revision=14 if prepare else 11)
        event("config_branch_writer_result", **result)
        if behavior == "duplicate-hold":
            event("config_branch_writer_result", **result)
        if behavior == "hold-failed":
            sys.exit(2)
elif mode == "--install-config-generation":
    assert policy["scope"]["registry_revision"] == 14
    manager_pid = next(line.split()[1] for line in (root / "launched").read_text().splitlines() if line.startswith("install-manager "))
    os.kill(int(manager_pid), 0)
    if behavior == "stop-with-install":
        (root / "install-active").touch()
        while not (root / "allow-exit").exists():
            time.sleep(0.01)
        (root / "install-drained").touch()
    if behavior == "partial-install":
        sys.exit(2)
    event("uboot_generation_installed", production_admission=False,
          receipt={"generation": 12, "outcome": "installed", "recovered": False})
elif mode == "--recover-config-generation":
    assert set(policy) == {"format", "version", "plan_path", "metadata", "records", "installed_trust"}
    assert policy["format"] == "sbk.edge.rauc-config-recovery"
    assert policy["installed_trust"] == "/trust/root"
    assert policy["metadata"]["reservation_id"] == "1" * 32 and policy["records"]["reservation_id"] == "2" * 32
    for line in (root / "launched").read_text().splitlines():
        role, pid = line.split()
        if role != "recovery-root":
            assert not Path("/proc", pid).exists(), line
    if behavior == "lost-activation-result":
        event("uboot_generation_boot", production_admission=False, generation=12, phase="activated", effect_dispatches=0)
    else:
        phase = "install_partial" if behavior == "partial-install" else "reserved"
        event("config_generation_recovery", production_admission=False, job="a" * 32, generation=12,
              phase=phase, effect_dispatches=0)
        sys.exit(int(phase == "install_partial"))
else:
    raise ValueError(mode)
'''


class ConfirmationTimingTest(unittest.TestCase):
    def setUp(self):
        self.module = runpy.run_path(str(SUPERVISOR))
        self.timing = {"event": "uboot_confirmation_timing", "version": 1, "operation": "a" * 32,
                       "issued_ms": 100, "deadline_ms": 1100, "entered_monotonic_ms": 101,
                       "total_elapsed_us": 2000, "unwinding": True, "truncated": False,
                       "stages": [{"stage": "enter", "elapsed_us": 0}, {"stage": "plan_durable", "elapsed_us": 2000}],
                       "native_authority": False}

    def test_valid_timing_is_bounded_diagnostic_with_no_authority(self):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertTrue(self.module["report_cow_confirmation_timing"](self.timing))
        result = json.loads(output.getvalue())
        self.assertEqual(result["event"], "config_cow_confirmation_timing")
        self.assertEqual(result["stages"], self.timing["stages"])
        self.assertIs(result["native_authority"], False)
        self.assertIs(result["production_admission"], False)

    def test_actual_root_stage_vocabulary_is_accepted(self):
        source = (SUPERVISOR.parents[2] / "tests/lab/rauc_health_owner_lab.cpp").read_text()
        calls = re.findall(r'trace\.mark\([^;\n]*\)', source)
        stages = {label for call in calls for label in re.findall(r'"([a-z_]+)"', call)} | {"enter", "leave"}
        self.assertIn("readers_ready", stages)
        for stage in stages:
            output = io.StringIO()
            with self.subTest(stage=stage), contextlib.redirect_stdout(output):
                self.assertTrue(self.module["report_cow_confirmation_timing"](
                    dict(self.timing, stages=[{"stage": stage, "elapsed_us": 0}])))

    def test_unknown_fields_labels_or_unbounded_counters_are_not_exported(self):
        bad = [dict(self.timing, credential="fixture-private-data"), dict(self.timing, operation="fixture-private-data"),
               dict(self.timing, native_authority=True), dict(self.timing, issued_ms=True),
               dict(self.timing, total_elapsed_us=2**63), dict(self.timing, stages=self.timing["stages"] * 9),
               dict(self.timing, stages=[{"stage": "fixture-private-data", "elapsed_us": 0}]),
               dict(self.timing, stages=[{"stage": "enter", "elapsed_us": 2}, {"stage": "leave", "elapsed_us": 1}])]
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            for value in bad:
                self.assertFalse(self.module["report_cow_confirmation_timing"](value))
        self.assertEqual(output.getvalue(), "")

    def test_real_child_diagnostic_is_once_and_never_substitutes_for_terminal(self):
        for terminal in (False, True):
            with self.subTest(terminal=terminal):
                actor = self.module["CowPhase"](lambda: False)
                lines = [json.dumps(self.timing)] * 2
                if terminal:
                    lines.append(json.dumps({"event": "fixture_terminal"}))
                child = actor.start([sys.executable, "-c", "import sys;sys.stdout.write(sys.argv[1]);sys.stdout.flush()",
                                     "\n".join(lines) + "\n"], "fixture_terminal")
                output = io.StringIO()
                try:
                    with contextlib.redirect_stdout(output):
                        if terminal:
                            result = actor.wait(child, "fixture_terminal", time.monotonic() + 3)
                            self.assertEqual(result, {"event": "fixture_terminal"})
                        else:
                            with self.assertRaises(ValueError):
                                actor.wait(child, "fixture_terminal", time.monotonic() + 3)
                    self.assertFalse(actor.invalid)
                    self.assertEqual(len(actor.events), int(terminal))
                    self.assertEqual(len(output.getvalue().splitlines()), 1)
                finally:
                    actor.close(child, None)

    def test_main_diagnostic_has_a_per_child_cap_and_never_exports_unknown_values(self):
        class Child:
            pid = 7
        child = Child()
        actor = self.module["CowPhase"](lambda: False)
        output = io.StringIO()
        try:
            with contextlib.redirect_stdout(output):
                for phase in range(32):
                    actor.trace_main(child, {"event": "update_status", "phase": phase, "reason": 5,
                        "credential": "fixture-private-data", "operation": "fixture-private-data",
                        "owner_updater_pid": "fixture-private-data"})
            values = [json.loads(line) for line in output.getvalue().splitlines()]
            self.assertEqual(len(values), 8)
            self.assertNotIn("fixture-private-data", output.getvalue())
            self.assertNotIn("operation", values[0])
            self.assertIsNone(values[0]["owner_updater_pid"])
            self.assertTrue(all(value["native_authority"] is False for value in values))
            self.assertEqual(actor.events, {})
        finally:
            actor.close(None, None)

    def test_main_heartbeat_sequence_does_not_create_more_diagnostics_or_authority(self):
        class Child:
            pid = 7
        child = Child()
        actor = self.module["CowPhase"](lambda: False)
        output = io.StringIO()
        try:
            with contextlib.redirect_stdout(output):
                for sequence in range(32):
                    actor.trace_main(child, {"event": "update_status", "phase": 2, "reason": 5,
                                           "journal_phase": 2, "input_sequence": sequence})
            self.assertEqual(len(output.getvalue().splitlines()), 1)
            self.assertEqual(actor.events, {})
        finally:
            actor.close(None, None)


@unittest.skipUnless(os.geteuid() == 0, "Horus imports are owned by Root")
class HorusCompactImportTest(unittest.TestCase):
    def test_reuses_exact_orphan_and_rejects_different_input(self):
        copy = runpy.run_path(str(SUPERVISOR))["copy_horus_candidate"]
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "source"
            incoming = Path(directory) / "incoming.raucb"
            source.write_bytes(b"bundle" * (128 * 1024))
            expected = copy(source, incoming, reuse=True)
            inode = incoming.stat().st_ino
            os.utime(incoming, (0, incoming.stat().st_mtime))
            self.assertEqual(copy(source, incoming, reuse=True), expected)
            self.assertEqual(incoming.stat().st_ino, inode)
            source.write_bytes(b"Bundle" * (128 * 1024))
            with self.assertRaises(ValueError):
                copy(source, incoming, reuse=True)
            self.assertEqual(incoming.stat().st_ino, inode)


class HorusPrepareTest(unittest.TestCase):
    def setUp(self):
        self.prepare = runpy.run_path(str(SUPERVISOR))["prepare_horus_manager"]
        plan = "/run/horus/ota/stage/control/install-plan.json"
        scope = {"plan_path": plan, "registry_id": "c" * 32, "reset_epoch": "d" * 32, "reset_generation": 1,
                 "actor_id": "b" * 32, "trace_id": "e" * 32, "active_branch_id": "f" * 32,
                 "active_version": {"revision": 1}, "operation_id": "7" * 32}
        writer = {"manager": {"preflight_ready": True},
                  "records": {"abandonment_root": "/run/horus/ota/archive/abandonment"}}
        self.startup = "/etc/sbk-edge/horus-ota/startup/manager.json"
        files = {self.startup: {"config_branches": {"boot_policy": {"backend": "horus-emmc-misc-v1"}}},
                 "/run/horus/ota/stage/control/manager-hold.json": dict(writer, scope=dict(scope, operation="hold_source")),
                 "/run/horus/ota/stage/control/manager-prepare.json": dict(writer, scope=dict(scope, operation="prepare"))}
        self.job = mock.Mock(lock=Path("/run/horus/ota/stage/candidate.ota-lock"))
        self.run_phase = mock.Mock(side_effect=[{"state": "observed", "registry_revision": 2},
                                                {"state": "observed", "registry_revision": 3}])

        def protected(path, *, executable=False):
            return Path(path) if executable else json.dumps(files[path]).encode()

        self.owner = mock.Mock(side_effect=lambda *args, **kwargs: contextlib.nullcontext())
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        patch = mock.patch.dict(self.prepare.__globals__, protected_cow_file=protected, run_cow_phase=self.run_phase,
                                horus_staged_job=lambda _: self.job, deployment_owner=self.owner,
                                tempfile=mock.Mock(TemporaryDirectory=lambda **_: contextlib.nullcontext(self.directory.name)))
        patch.start()
        self.addCleanup(patch.stop)

    def test_handoff_uses_the_hold_revision_and_protected_startup_path(self):
        self.job.state.return_value = None
        with contextlib.redirect_stdout(io.StringIO()):
            self.prepare()
        hold, prepare = self.run_phase.call_args_list
        self.assertEqual(hold.args[0], "hold")
        self.assertEqual(prepare.args[0], "prepare")
        self.assertEqual(prepare.args[1]["scope"]["registry_revision"], 2)
        self.assertEqual(prepare.kwargs["b8_startup"], self.startup)
        self.assertEqual(prepare.kwargs["root_mode"], "branch-writer")
        self.owner.assert_any_call(self.job.lock, protected=True)
        self.job.write.assert_called_once_with("admitted")

    def test_cancelled_job_does_not_launch_manager_writers(self):
        self.job.state.return_value = "cancelled"
        with self.assertRaises(ValueError):
            self.prepare()
        self.run_phase.assert_not_called()
        self.job.write.assert_not_called()


class HorusReleaseTest(unittest.TestCase):
    def exercise(self, exits, release_observed=True):
        action = runpy.run_path(str(SUPERVISOR))["release_horus_source"]
        job = mock.Mock(state=mock.Mock(return_value="installing"), marker=mock.Mock())
        job.marker.parent = Path("/run/horus/ota/stage")
        run = mock.Mock(side_effect=[subprocess.CompletedProcess([], code) if code == 0 or index == 0 else
                                    subprocess.CalledProcessError(code, []) for index, code in enumerate(exits)])
        release = mock.Mock(return_value={"state": "observed" if release_observed else "not_sent"})
        template = {"config_branches": {"boot_policy": {"backend": "horus-emmc-misc-v1"}}}
        policy = {"scope": {"operation": "release_source", "plan_path": "/run/horus/ota/stage/control/install-plan.json"},
                  "manager": {"preflight_ready": True}}
        pinned = mock.Mock(side_effect=[json.dumps(template).encode(), Path("/root"), Path("/manager"), json.dumps(policy).encode()])
        with tempfile.TemporaryDirectory() as directory, mock.patch.dict(action.__globals__, protected_cow_file=pinned,
                horus_staged_job=lambda _: job, run_cow_phase=release,
                deployment_owner=lambda *args, **kwargs: contextlib.nullcontext(), sync_directory=mock.Mock(),
                subprocess=mock.Mock(run=run), tempfile=mock.Mock(TemporaryDirectory=lambda **_: contextlib.nullcontext(directory))):
            if not release_observed:
                with self.assertRaises(ValueError):
                    action()
            elif exits[-1] != 0:
                with self.assertRaises(subprocess.CalledProcessError):
                    action()
            else:
                action()
        return job, release, run

    def test_resume_turnover_from_durable_release_skips_manager_writer(self):
        job, release, run = self.exercise([0])
        release.assert_not_called()
        self.assertEqual(run.call_args.args[0][-1], "finish-released-stage")
        job.marker.unlink.assert_called_once_with()

    def test_failed_release_or_discard_keeps_the_job_marker(self):
        job, release, run = self.exercise([1], release_observed=False)
        release.assert_called_once()
        run.assert_called_once()
        job.marker.unlink.assert_not_called()
        job, release, run = self.exercise([1, 1])
        self.assertEqual(run.call_count, 2)
        job.marker.unlink.assert_not_called()


class CowSupervisorTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="sbk-cow-supervisor-test-", dir="/run")
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.actor = self.root / "actor"
        self.actor.write_text(ACTOR)
        self.actor.chmod(0o700)
        self.write("plan", {"job_id": "a" * 32, "operation_id": "7" * 32,
                            "source": {"branch_id": "f" * 32}, "target": {"branch_id": "3" * 32}})
        self.write("startup", {"schema_version": 1, "config_branches": {
            "uid": 20001, "gid": 20002, "installed_trust": "/trust/manager"}})
        scope = {"plan_path": str(self.root / "plan"), "actor_id": "b" * 32, "trace_id": "e" * 32}
        writer = dict(scope, registry_id="c" * 32, reset_epoch="d" * 32, reset_generation=2,
                      active_branch_id="f" * 32, active_version={"revision": 1})
        common = {"metadata": {"reservation_id": "1" * 32}, "records": {"reservation_id": "2" * 32},
                  "installed_trust": "/trust/root", "candidate": "fixture", "version": 1}
        manager = {"directory": "/ipc", "secret_key": "/keys/source-private", "public_key": "/keys/source",
                   "server_key": "/keys/server"}
        self.write("reserve", dict(common, format="sbk.edge.rauc-config-reserve", plan_path=scope["plan_path"]))
        for phase, operation in (("hold", "hold_source"), ("prepare", "prepare")):
            branch = dict(writer, operation=operation, operation_id="7" * 32)
            if phase == "hold":
                branch["registry_revision"] = 10
            self.write(phase, dict(common, format="sbk.edge.rauc-config-branch-writer", scope=branch, manager=manager))
        for phase in ("install", "activate"):
            suffix = "activation" if phase == "activate" else phase
            policy = dict(common, format="sbk.edge.rauc-config-" + suffix, scope=scope,
                          manager=dict(manager, prepared_public_key="/keys/prepared",
                                       prepared_secret_key="/keys/prepared-private"))
            if phase == "activate":
                del policy["candidate"]
            self.write(phase, policy)
        self.deployment = self.write("job", {
            "format": "sbk.edge.cow-supervisor", "version": 1,
            "manager": {"executable": str(self.actor), "startup": str(self.root / "startup")},
            "trial": str(self.actor), "installer": str(self.actor),
            "policies": {phase: str(self.root / phase) for phase in ("reserve", "hold", "prepare", "install", "activate")},
        })
        self.command = [sys.executable, "-B", SUPERVISOR, "--config-cow-job", self.deployment]

    def postboot(self, *, fallback=False, release_fallback=False, rolling=False):
        services = self.write("services", {
            "schema_version": 1,
            "status_file": str(self.root / "status.json"),
            "process_evidence": {"services": ["manager", "runtime", "connector"], "reader_gid": 20002},
            "services": [{"id": "manager", "command": [str(self.actor), "run-config-cow", str(self.root / "startup")],
                          "credentials": {"uid": 20001, "gid": 20002, "groups": []}},
                         {"id": "runtime", "command": ["/unused/runtime"]},
                         {"id": "connector", "command": ["/unused/connector"]}],
        })
        reserve = json.loads((self.root / "reserve").read_bytes())
        policy = json.loads((self.root / "hold").read_bytes())
        health_policy = {
            "format": "sbk.edge.qemu.health-owner", "version": 6, "identity": {"uid": 20005, "gid": 20005},
            "catalog": {"schema_version": 3, "startup": {"supervisor": {"root": str(self.root), "path": "status.json"}}},
            "cow_job": {key: reserve[key] for key in ("plan_path", "metadata", "records")},
        }
        if rolling:
            job = health_policy.pop("cow_job")
            window_root = str(self.root / "rolling-health")
            job["records"]["health_window_root"] = window_root
            policy["records"]["health_window_root"] = window_root
            health_policy.update(job, format="sbk.edge.qemu.health-window-owner", version=2,
                                 health_window_root=window_root, installed_trust=policy["installed_trust"])
        health = self.write("health", health_policy)
        health_config = {"executable": str(self.actor), "policy": str(health)}
        if fallback and not release_fallback:
            return self.write("postboot", {"format": "sbk.edge.cow-fallback", "version": 1, "services": str(services),
                                          "health": health_config})
        policy["scope"].update(operation="release_source", operation_id="9" * 32,
                               registry_revision=14, active_branch_id=("f" if fallback else "3") * 32)
        if release_fallback:
            policy["format"] = "sbk.edge.rauc-config-fallback-release"
        release = self.write("release", policy)
        return self.write("postboot", {"format": "sbk.edge.cow-fallback" if fallback else "sbk.edge.cow-postboot",
                                      "version": 2 if release_fallback else 1, "services": str(services),
                                      "health": health_config,
                                      "trial": str(self.actor), "release": str(release)})

    def complete_postboot(self, path, *, fallback=False, inspect_confirmed=None, stopped=lambda: False):
        module = runpy.run_path(str(SUPERVISOR))
        phase = module["CowPhase"]
        start = phase.start

        def start_with_fixture_services(instance, argv, *events, **kwargs):
            if "--cow-run-services" in argv:
                argv = [self.actor, "fixture-services", argv[-1]]
            return start(instance, argv, *events, **kwargs)

        phase.start = start_with_fixture_services
        if inspect_confirmed is not None:
            confirm = module["confirm_cow_boot"]

            def confirm_with_inspection(services, status, binary, policy, job, work, cancelled, *, fallback):
                return confirm(services, status, binary, policy, job, work, lambda: cancelled() or stopped(),
                               fallback=fallback, inspect_confirmed=inspect_confirmed)

            confirm.__globals__["confirm_cow_boot"] = confirm_with_inspection
        value = io.StringIO()
        with contextlib.redirect_stdout(value):
            services = module["complete_cow_job"](str(path), fallback=fallback)
        self.assertEqual(services, self.root / "services")
        if fallback and json.loads(path.read_bytes())["version"] == 2:
            event = "config_cow_fallback_source_released"
        else:
            event = "config_cow_fallback_healthy" if fallback else "config_cow_source_released"
        return self.events(value.getvalue(), event)

    def write(self, name, value):
        path = self.root / name
        path.write_text(json.dumps(value))
        path.chmod(0o600)
        return path

    def behavior(self, value):
        (self.root / "behavior").write_text(value)

    def events(self, stdout, kind):
        return [json.loads(line) for line in stdout.splitlines() if json.loads(line)["event"] == kind]

    def assert_clean(self):
        if (self.root / "launched").exists():
            for line in (self.root / "launched").read_text().splitlines():
                self.assertFalse(Path("/proc", line.split()[1]).exists(), line)
        self.assertFalse(list(Path("/run").glob("sbk-config-cow-*")))

    def test_forward_sequence_passes_actual_pid_descriptors_and_observed_revisions(self):
        self.behavior("success")
        result = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        phases = self.events(result.stdout, "config_cow_phase_completed")
        self.assertEqual([(item["phase"], item["registry_revision"]) for item in phases],
                         [("reserve", 10), ("hold", 11), ("prepare", 14), ("install", 14), ("activate", 14)])
        self.assertEqual(len(self.events(result.stdout, "config_cow_awaiting_reboot")), 1)
        self.assert_clean()

    def test_distinct_manager_public_key_copies_keep_root_actor_schema(self):
        self.behavior("distinct-keys")
        for phase in ("hold", "prepare", "install", "activate"):
            policy = json.loads((self.root / phase).read_bytes())
            policy["manager"]["manager_peer_key"] = "/manager-keys/source"
            if phase in ("install", "activate"):
                policy["manager"]["manager_prepared_peer_key"] = "/manager-keys/prepared"
            self.write(phase, policy)
        result = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(self.events(result.stdout, "config_cow_phase_completed")), 5)
        self.assert_clean()

    def test_manager_stdin_stays_open_for_each_root_phase(self):
        self.behavior("stdin-lifetime")
        result = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(self.events(result.stdout, "config_cow_phase_completed")), 5)
        self.assert_clean()

    def test_preflight_opt_in_reaches_both_broker_peers_only(self):
        self.behavior("preflight")
        for phase in ("hold", "prepare", "activate"):
            policy = json.loads((self.root / phase).read_bytes())
            policy["manager"]["preflight_ready"] = True
            self.write(phase, policy)
        result = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(self.events(result.stdout, "config_cow_phase_completed")), 5)
        self.assert_clean()

    def test_invalid_preflight_opt_in_fails_before_launch(self):
        self.behavior("success")
        for phase, value in (("hold", False), ("hold", 1), ("install", True)):
            with self.subTest(phase=phase, value=value):
                path = self.root / phase
                original = path.read_bytes()
                policy = json.loads(original)
                policy["manager"]["preflight_ready"] = value
                self.write(phase, policy)
                result = subprocess.run(self.command, capture_output=True, timeout=8)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((self.root / "launched").exists())
                path.write_bytes(original)

    def test_manager_schema_two_is_preserved_across_all_root_phases(self):
        self.behavior("success")
        startup = json.loads((self.root / "startup").read_bytes())
        startup["schema_version"] = 2
        startup["time_store"] = {"schema_version": 1, "root": "/manager/time"}
        self.write("startup", startup)
        result = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(self.events(result.stdout, "config_cow_phase_completed")), 5)
        self.assert_clean()

    def test_b8_fence_must_match_in_manager_and_all_root_phases(self):
        self.behavior("success")
        fence = str(self.root / "abandonment")
        startup = json.loads((self.root / "startup").read_bytes())
        startup["config_branches"]["abandonment_root"] = fence
        self.write("startup", startup)
        blocked = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertNotEqual(blocked.returncode, 0)
        self.assertFalse((self.root / "launched").exists())

        for phase in ("reserve", "hold", "prepare", "install", "activate"):
            policy = json.loads((self.root / phase).read_bytes())
            policy["records"]["abandonment_root"] = fence if phase != "activate" else fence + "-other"
            self.write(phase, policy)
        blocked = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertNotEqual(blocked.returncode, 0)
        self.assertFalse((self.root / "launched").exists())

        policy["records"]["abandonment_root"] = fence
        self.write("activate", policy)
        allowed = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertEqual(allowed.returncode, 0, allowed.stderr)
        self.assertEqual(len(self.events(allowed.stdout, "config_cow_phase_completed")), 5)
        self.assertTrue((self.root / "b8-pin-channel").is_file())
        self.assert_clean()

    def test_ambiguous_failure_never_starts_successor(self):
        for behavior in ("wrong-manager", "duplicate-hold", "hold-failed"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                result = subprocess.run(self.command, capture_output=True, timeout=8)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual([item["phase"] for item in self.events(result.stdout, "config_cow_phase_started")],
                                 ["reserve", "hold"])
                self.assert_clean()

    def test_untrusted_policy_and_conflicting_reservations_fail_before_any_child(self):
        self.behavior("success")
        activation = self.root / "activate"
        raw = activation.read_bytes()
        conflicting = json.loads(raw)
        conflicting["records"]["reservation_id"] = "9" * 32
        self.write("activate", conflicting)
        for kind in ("reservation-conflict", "symlink"):
            with self.subTest(kind=kind):
                if kind == "symlink":
                    activation.unlink()
                    real = self.root / "actual-activate"
                    real.write_bytes(raw)
                    activation.symlink_to(real)
                result = subprocess.run(self.command, capture_output=True, timeout=8)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((self.root / "launched").exists())
                self.assert_clean()

    def test_hold_and_prepare_share_the_operation_from_the_plan(self):
        self.behavior("success")
        policies = [self.root / phase for phase in ("hold", "prepare")]
        for path in policies:
            value = json.loads(path.read_bytes())
            value["scope"]["operation_id"] = "8" * 32
            self.write(path.name, value)
        result = subprocess.run(self.command, capture_output=True, timeout=8)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, b"")
        self.assertFalse((self.root / "launched").exists())

    def test_postboot_handoff_releases_only_after_health_and_services_exit(self):
        path = self.postboot()
        for behavior in ("success", "resume", "release-resumed"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                (self.root / "health-drained").unlink(missing_ok=True)
                value, = self.complete_postboot(path)
                self.assertEqual(value["slot"], "B")
                self.assertEqual(value["generation"], 12)
                self.assertEqual(value["registry_revision"], 14 if behavior == "release-resumed" else 15)
                self.assertTrue((self.root / "health-drained").exists())
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root", "release-root", "release-manager"])
                self.assert_clean()

    def test_rolling_health_uses_the_selected_target_and_fallback_actor(self):
        for fallback in (False, True):
            with self.subTest(fallback=fallback):
                path = self.postboot(fallback=fallback, release_fallback=fallback, rolling=True)
                self.behavior("success")
                (self.root / "launched").unlink(missing_ok=True)
                value, = self.complete_postboot(path, fallback=fallback)
                self.assertEqual(value["slot"], "A" if fallback else "B")
                self.assertEqual(value["generation"], 12)
                self.assertEqual(value["registry_revision"], 15)
                self.assert_clean()

    def test_rolling_inspection_reaps_health_then_checks_live_services_before_release(self):
        path = self.postboot(rolling=True)
        self.behavior("success")

        def inspect(binding, deadline):
            entries = dict(line.split() for line in (self.root / "launched").read_text().splitlines())
            self.assertEqual(set(entries), {"health-root", "services"})
            self.assertFalse(Path("/proc", entries["health-root"]).exists())
            self.assertTrue(Path("/proc", entries["services"]).exists())
            self.assertTrue(0 < deadline - time.monotonic() <= 60)
            self.assertEqual(binding["job"], "a" * 32)
            self.assertEqual(binding["operation"], "8" * 32)
            return dict(binding, storage_revision=6, health_revision=1)

        event, = self.complete_postboot(path, inspect_confirmed=inspect)
        self.assertEqual(event["health_window"], dict(generation=12, slot="B", boot=event["boot"],
                                                    storage_revision=6, health_revision=1))
        self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                         ["services", "health-root", "release-root", "release-manager"])
        self.assert_clean()

    def test_rolling_inspection_failure_or_lost_source_never_starts_release(self):
        path = self.postboot(rolling=True)
        self.behavior("success")
        for failure in ("binding", "inspection", "timeout", "stopped", "service_exit"):
            with self.subTest(failure=failure):
                (self.root / "launched").unlink(missing_ok=True)
                cancelled = False

                def inspect(binding, deadline):
                    nonlocal cancelled
                    if failure == "binding":
                        binding["operation"] = "9" * 32
                    if failure == "inspection":
                        raise RuntimeError("fixture inspection failed")
                    if failure == "timeout":
                        raise subprocess.TimeoutExpired("fixture inspect", deadline - time.monotonic())
                    if failure == "stopped":
                        cancelled = True
                    if failure == "service_exit":
                        entries = dict(line.split() for line in (self.root / "launched").read_text().splitlines())
                        pid = int(entries["services"])
                        os.kill(pid, signal.SIGTERM)
                        os.waitpid(pid, 0)
                    return dict(binding, storage_revision=6, health_revision=1)

                with self.assertRaises((ValueError, RuntimeError, subprocess.TimeoutExpired)):
                    self.complete_postboot(path, inspect_confirmed=inspect, stopped=lambda: cancelled)
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root"])
                self.assert_clean()

    def test_rolling_health_rejects_a_different_reserved_window_before_services(self):
        path = self.postboot(rolling=True)
        health = json.loads((self.root / "health").read_bytes())
        health["health_window_root"] = str(self.root / "other-window")
        self.write("health", health)
        command = [*self.command[:3], "--complete-config-cow-job", path]
        result = subprocess.run(command, capture_output=True, timeout=8)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "launched").exists())

    def test_postboot_waits_for_main_receipt_in_either_order_and_allows_identical_heartbeat(self):
        path = self.postboot()
        for behavior in ("slow-main", "main-before-root", "main-duplicate", "main-rate-limited"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                value, = self.complete_postboot(path)
                self.assertEqual(value["updater_receipt"]["operation"], "8" * 32)
                self.assertEqual(value["updater_receipt"]["journal_phase"], 3)
                self.assert_clean()

    def test_postboot_rejects_missing_mismatched_or_unverified_main_before_release(self):
        path = self.postboot()
        for behavior in ("main-missing", "main-wrong-operation", "main-wrong-pid", "main-wrong-journal",
                         "main-file-backend", "main-install-authority", "main-bool-phase", "main-ack-only", "main-conflicting"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                with self.assertRaises((ValueError, KeyError)):
                    self.complete_postboot(path)
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root"])
                self.assert_clean()

    def test_postboot_denies_wrong_slot_no_effect_or_failed_health_cleanup(self):
        path = self.postboot()
        for behavior in ("fallback", "no-effect", "health-exit-failed"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                with self.assertRaises(ValueError):
                    self.complete_postboot(path)
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root"])
                self.assert_clean()

    def test_postboot_cli_rejects_release_for_a_different_reservation_before_services(self):
        path = self.postboot()
        release = json.loads((self.root / "release").read_bytes())
        release["records"]["reservation_id"] = "b" * 32
        self.write("release", release)
        command = [*self.command[:3], "--complete-config-cow-job", path]
        result = subprocess.run(command, capture_output=True, timeout=8)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"COW post-boot supervision stopped", result.stderr)
        self.assertFalse((self.root / "launched").exists())

    def test_fallback_confirms_source_and_resume_without_starting_release(self):
        path = self.postboot(fallback=True)
        for behavior in ("success", "resume"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                event, = self.complete_postboot(path, fallback=True)
                self.assertEqual((event["slot"], event["job"], event["generation"]), ("A", "a" * 32, 12))
                self.assertNotIn("registry_revision", event)
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root"])
                self.assert_clean()

    def test_fallback_rejects_wrong_slot_job_no_effect_and_unclean_exit(self):
        path = self.postboot(fallback=True)
        for behavior in ("wrong-slot", "wrong-job", "no-effect", "health-exit-failed"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                with self.assertRaises(ValueError):
                    self.complete_postboot(path, fallback=True)
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root"])
                self.assert_clean()

    def test_fallback_cli_rejects_a_release_policy_before_services(self):
        path = self.postboot(fallback=True)
        config = json.loads(path.read_bytes())
        config["release"] = "/unused/release"
        self.write(path.name, config)
        command = [*self.command[:3], "--confirm-config-cow-fallback", path]
        result = subprocess.run(command, capture_output=True, timeout=8)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"COW post-boot supervision stopped", result.stderr)
        self.assertFalse((self.root / "launched").exists())

    def test_fallback_releases_only_the_source_after_verified_health_and_is_repeatable(self):
        path = self.postboot(fallback=True, release_fallback=True)
        for behavior in ("success", "release-resumed"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                event, = self.complete_postboot(path, fallback=True)
                self.assertEqual((event["slot"], event["job"], event["generation"]), ("A", "a" * 32, 12))
                self.assertEqual(event["registry_revision"], 14 if behavior == "release-resumed" else 15)
                self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()],
                                 ["services", "health-root", "release-fallback-root", "release-fallback-manager"])
                self.assert_clean()

    def test_fallback_release_rejects_bad_health_or_failed_root_before_serving(self):
        path = self.postboot(fallback=True, release_fallback=True)
        for behavior in ("no-effect", "invalid-operation", "release-rejected"):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                with self.assertRaises(ValueError):
                    self.complete_postboot(path, fallback=True)
                phases = [line.split()[0] for line in (self.root / "launched").read_text().splitlines()]
                self.assertEqual("release-fallback-root" in phases, behavior == "release-rejected")
                self.assert_clean()

    def test_fallback_release_rejects_target_policy_and_changed_reservations(self):
        path = self.postboot(fallback=True, release_fallback=True)
        original = (self.root / "release").read_bytes()
        command = [*self.command[:3], "--confirm-config-cow-fallback", path]
        for changed in ("target-format", "target-branch", "wrong-records"):
            with self.subTest(changed=changed):
                policy = json.loads(original)
                if changed == "target-format":
                    policy["format"] = "sbk.edge.rauc-config-branch-writer"
                elif changed == "target-branch":
                    policy["scope"]["active_branch_id"] = "3" * 32
                else:
                    policy["records"]["reservation_id"] = "b" * 32
                self.write("release", policy)
                result = subprocess.run(command, capture_output=True, timeout=8)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((self.root / "launched").exists())

    def test_temporary_service_foreground_stops_children_on_control_eof(self):
        deployment = self.write("temporary-services", {
            "schema_version": 1, "status_file": str(self.root / "status.json"),
            "services": [{"id": "manager", "command": ["/usr/bin/sleep", "60"]}],
        })
        code = "import runpy,sys; runpy.run_path(sys.argv[1])['run'](sys.argv[2],stop_on_control_eof=True)"
        with subprocess.Popen([sys.executable, "-B", "-c", code, SUPERVISOR, deployment],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as supervisor:
            try:
                self.assertTrue(select.select([supervisor.stdout], [], [], 3)[0])
                row = json.loads(supervisor.stdout.readline())
                self.assertEqual(row["event"], "service_started")
                self.assertTrue(Path("/proc", str(row["pid"])).exists())
                supervisor.stdin.close()
                self.assertEqual(supervisor.wait(timeout=5), 0)
                self.assertFalse(Path("/proc", str(row["pid"])).exists())
            finally:
                if supervisor.poll() is None:
                    supervisor.terminate()

    def test_systemd_foreground_runs_with_null_stdin(self):
        status = self.root / "systemd-status.json"
        deployment = self.write("systemd-services", {
            "schema_version": 1, "status_file": str(status),
            "services": [{"id": "manager", "command": ["/usr/bin/sleep", "60"]}],
        })
        code = ("import json,runpy,sys; "
                "runpy.run_path(sys.argv[1])['run_owned'](json.load(open(sys.argv[2])),read_control=False)")
        with subprocess.Popen([sys.executable, "-B", "-c", code, SUPERVISOR, deployment],
                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as supervisor:
            try:
                self.assertTrue(select.select([supervisor.stdout], [], [], 3)[0])
                event = json.loads(supervisor.stdout.readline())
                self.assertEqual(event["event"], "service_started")
                pid = event["pid"]
                self.assertTrue(Path("/proc", str(pid)).exists())
            finally:
                if supervisor.poll() is None:
                    supervisor.terminate()
            self.assertEqual(supervisor.wait(timeout=5), 0)
            self.assertFalse(Path("/proc", str(pid)).exists())

    def test_returns_observation_after_ambiguous_effect_without_resuming_the_forward_job(self):
        for behavior, final_started, observed_phase in (
            ("partial-install", "install", "install_partial"),
            ("lost-activation-result", "activate", "activated"),
        ):
            with self.subTest(behavior=behavior):
                self.behavior(behavior)
                (self.root / "launched").unlink(missing_ok=True)
                result = subprocess.run(self.command, capture_output=True, timeout=8)
                self.assertNotEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.events(result.stdout, "config_cow_phase_started")[-1]["phase"], final_started)
                observations = self.events(result.stdout, "config_cow_recovery_observed")
                self.assertEqual([entry["phase"] for entry in observations], [observed_phase], result.stderr)
                self.assertEqual(observations[0]["root_result"]["effect_dispatches"], 0)
                self.assertFalse(self.events(result.stdout, "config_cow_awaiting_reboot"))
                self.assert_clean()

    def test_recovery_only_uses_reservation_inputs_and_starts_only_the_root_actor(self):
        self.behavior("explicit-recovery")
        for name in ("startup", "hold", "prepare", "install", "activate"):
            (self.root / name).unlink()
        command = [*self.command[:3], "--recover-config-cow-job", self.deployment]
        result = subprocess.run(command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(self.events(result.stdout, "config_cow_phase_started"))
        self.assertEqual([entry["phase"] for entry in self.events(result.stdout, "config_cow_recovery_observed")], ["reserved"])
        self.assertEqual([line.split()[0] for line in (self.root / "launched").read_text().splitlines()], ["recovery-root"])
        self.assert_clean()

    def test_signal_waits_for_running_installer_and_prevents_activation(self):
        self.behavior("stop-with-install")
        with subprocess.Popen(self.command, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
            try:
                until = time.monotonic() + 5
                marker = self.root / "install-active"
                while not marker.exists() and process.poll() is None and time.monotonic() < until:
                    time.sleep(0.01)
                self.assertTrue(marker.exists())
                competing = subprocess.run(self.command, capture_output=True, timeout=3)
                self.assertNotEqual(competing.returncode, 0)
                self.assertEqual(competing.stdout, b"")
                process.send_signal(signal.SIGTERM)
                with self.assertRaises(subprocess.TimeoutExpired):
                    process.wait(timeout=0.15)
            finally:
                (self.root / "allow-exit").touch()
                stdout, stderr = process.communicate(timeout=5)
        self.assertNotEqual(process.returncode, 0, stderr)
        self.assertTrue((self.root / "install-drained").exists())
        self.assertNotIn("activate", [item["phase"] for item in self.events(stdout, "config_cow_phase_started")])
        self.assertFalse(self.events(stdout, "config_cow_recovery_observed"))
        self.assert_clean()

    def staged_commands(self):
        trust = self.write("root-trust", {"candidate_stage": str(self.root / "stage")})
        for phase in ("reserve", "hold", "prepare", "install", "activate"):
            spec = json.loads((self.root / phase).read_bytes())
            spec["installed_trust"] = str(trust)
            if phase != "activate":
                spec["candidate"] = f"installed-catalog {'a' * 32} {'1' * 64} 24"
            self.write(phase, spec)
        transfer = self.root / "transfer"
        transfer.write_text("#!/usr/bin/python3\nfrom pathlib import Path\nimport sys\n"
                            "root = Path(__file__).parent\n"
                            "assert sys.argv[1:] == ['--track', 'require-ready', str(root/'stage'), 'a'*32, '1'*64, '24']\n"
                            "(root/'transfer-called').touch()\n"
                            "sys.exit(int(not (root/'ready').exists()))\n")
        transfer.chmod(0o700)
        return ([*self.command[:3], "--config-cow-staged-job", self.deployment, transfer],
                [*self.command[:3], "--cancel-config-cow-staged-job", self.deployment])

    def staged_state(self, command, expected):
        result = subprocess.run(command, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        report, = self.events(result.stdout, "config_cow_staged_job")
        self.assertEqual((report["job"], report["phase"]), ("a" * 32, expected))
        return result.stdout

    def test_staged_job_checks_input_and_does_not_repeat_after_activation(self):
        submit, cancel = self.staged_commands()
        self.behavior("success")
        denied = subprocess.run(submit, capture_output=True, timeout=8)
        self.assertNotEqual(denied.returncode, 0)
        self.assertFalse((self.root / "launched").exists())
        (self.root / "ready").touch()
        positive = self.staged_state(submit, "activated")
        self.assertEqual([value["phase"] for value in self.events(positive, "config_cow_phase_completed")],
                         ["reserve", "hold", "prepare", "install", "activate"])
        (self.root / "transfer-called").unlink()
        self.assertFalse(self.events(self.staged_state(submit, "activated"), "config_cow_phase_started"))
        self.staged_state(cancel, "activated")
        self.assertFalse((self.root / "transfer-called").exists())
        self.assert_clean()

    def test_staged_cancel_before_dispatch_and_wrong_plan(self):
        submit, cancel = self.staged_commands()
        self.staged_state(cancel, "cancelled")
        self.assertFalse(self.events(self.staged_state(submit, "cancelled"), "config_cow_phase_started"))
        self.assertFalse((self.root / "transfer-called").exists())
        self.assertFalse((self.root / "launched").exists())
        plan = json.loads((self.root / "plan").read_bytes())
        plan["target"]["branch_id"] = "4" * 32
        self.write("plan", plan)
        for command in (submit, cancel):
            denied = subprocess.run(command, capture_output=True, timeout=8)
            self.assertNotEqual(denied.returncode, 0)
        self.assertFalse((self.root / "launched").exists())

    def test_b8_cancellation_requires_protected_fence_and_never_starts_install(self):
        submit, _ = self.staged_commands()
        command = [*submit[:3], "--config-cow-b8-cancel-prepared", *submit[4:]]
        self.behavior("success")
        (self.root / "ready").touch()
        denied = subprocess.run(command, capture_output=True, timeout=8)
        self.assertNotEqual(denied.returncode, 0)
        self.assertFalse((self.root / "launched").exists())
        fence = str(self.root / "abandonment")
        startup = json.loads((self.root / "startup").read_bytes())
        startup["config_branches"]["abandonment_root"] = fence
        self.write("startup", startup)
        for phase in ("reserve", "hold", "prepare", "install", "activate"):
            policy = json.loads((self.root / phase).read_bytes())
            policy["records"]["abandonment_root"] = fence
            self.write(phase, policy)
        outcome = self.staged_state(command, "cancelled")
        self.assertEqual([value["phase"] for value in self.events(outcome, "config_cow_phase_started")],
                         ["reserve", "hold", "prepare"])
        self.assertTrue((self.root / "b8-pin-channel").is_file())
        self.assertFalse(self.events(self.staged_state(submit, "cancelled"), "config_cow_phase_started"))
        self.assert_clean()

    def test_staged_cancel_waits_for_installer_and_prevents_activation(self):
        submit, cancel = self.staged_commands()
        self.behavior("stop-with-install")
        (self.root / "ready").touch()
        with subprocess.Popen(submit, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
            try:
                marker = self.root / "install-active"
                until = time.monotonic() + 5
                while not marker.exists() and process.poll() is None and time.monotonic() < until:
                    time.sleep(0.01)
                self.assertTrue(marker.exists())
                self.assertFalse(self.events(self.staged_state(submit, "installing"), "config_cow_phase_started"))
                self.staged_state(cancel, "cancel_pending_install")
                self.assertIsNone(process.poll())
            finally:
                (self.root / "allow-exit").touch()
                stdout, stderr = process.communicate(timeout=8)
        self.assertEqual(process.returncode, 0, stderr)
        self.assertTrue((self.root / "install-drained").exists())
        self.assertEqual([value["phase"] for value in self.events(stdout, "config_cow_phase_completed")],
                         ["reserve", "hold", "prepare", "install"])
        self.staged_state(submit, "cancelled_after_install")
        self.assert_clean()


if __name__ == "__main__":
    if os.geteuid() != 0 or not os.access("/run", os.W_OK):
        sys.exit(77)
    unittest.main()
