"""QEMU-only actual Main/Root/RAUC unchanged-outcome recovery and negative probes."""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import select
import stat
import subprocess
import time
from types import SimpleNamespace
from gateway_rauc_recovery import protected_file

ROOT = Path('/state/nor-guard')


def event(name, **values):
    print(json.dumps({'event': name, **values}, separators=(',', ':')), flush=True)


def digest(raw): return hashlib.sha256(raw).hexdigest()


def nor_sha():
    assert Path('/etc/sbk-health-no-effect').read_text() == 'native-health-no-effect-v1\n'
    assert os.geteuid() == 0 and os.uname().machine == 'aarch64'
    fd = os.open('/dev/mtd0', os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        assert stat.S_ISCHR(os.fstat(fd).st_mode)
        raw = os.pread(fd, 262144, 67108864); assert len(raw) == 262144
        return digest(raw)
    finally: os.close(fd)


def lease_available():
    fd = os.open(ROOT / 'owner.lock', os.O_RDWR | os.O_CLOEXEC | os.O_NOFOLLOW)
    try:
        stamp = os.fstat(fd)
        assert stat.S_ISREG(stamp.st_mode) and stamp.st_uid == stamp.st_gid == 0 and stamp.st_nlink == 1 and stamp.st_mode & 0o7777 == 0o600
        end = time.monotonic() + 12
        while True:
            try: fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB); return
            except BlockingIOError:
                assert time.monotonic() < end, 'old writer still owns lease'; time.sleep(0.01)
    finally: os.close(fd)


def write_record(name, raw, exclusive=False):
    assert '/' not in name and name.startswith('healthy-') and len(raw) <= 4096
    directory = os.open(ROOT, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    descriptor = None
    try:
        stamp = os.fstat(directory)
        assert stamp.st_uid == stamp.st_gid == 0 and stamp.st_mode & 0o7777 == 0o700
        descriptor = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_NOFOLLOW | os.O_CLOEXEC | (os.O_EXCL if exclusive else 0), 0o600, dir_fd=directory)
        stamp = os.fstat(descriptor)
        assert stat.S_ISREG(stamp.st_mode) and stamp.st_uid == stamp.st_gid == 0 and stamp.st_nlink == 1 and stamp.st_mode & 0o7777 == 0o600
        os.ftruncate(descriptor, 0)
        rest = memoryview(raw)
        while rest:
            count = os.write(descriptor, rest); assert count > 0; rest = rest[count:]
        os.fsync(descriptor); os.fsync(directory)
    finally:
        if descriptor is not None: os.close(descriptor)
        os.close(directory)


def remove_record(name):
    assert '/' not in name and name.startswith('healthy-')
    fd = os.open(ROOT, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try: os.unlink(name, dir_fd=fd); os.fsync(fd)
    finally: os.close(fd)


class Owner:
    def __init__(self, gateway, info, settings, memory, expected, process_files, fault=False):
        self.gateway, self.memory, self.expected, self.process_files = gateway, memory, expected, process_files
        value = {'format': 'sbk.edge.qemu.health-owner', 'version': 3 if fault else 1, 'catalog': settings,
            'identity': {key: info['catalog_credentials'][key] for key in ('uid', 'gid')}}
        if fault: value['fault'] = 'before_commit'
        config = Path('/run/gateway-health-owner.json'); config.write_text(json.dumps(value)); config.chmod(0o600)
        self.child = subprocess.Popen(['/bin/rauc-health-owner-lab', '--serve', str(config)], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.buffers = {self.child.stdout: bytearray(), self.child.stderr: bytearray()}; self.active = set(self.buffers)
        self.events = []; self.started = self.ready = self.status = self.processes = None; self.main_pidfd = None
        self.want_processes = not fault

    def pump(self):
        self.gateway.drain(0.02); self.memory.sample()
        assert self.gateway.child.poll() is None, 'gateway exited during no-effect recovery'
        for stream in select.select(list(self.active), [], [], 0.02)[0] if self.active else []:
            raw = os.read(stream.fileno(), 4096)
            if not raw: self.active.remove(stream); continue
            self.buffers[stream].extend(raw); assert len(self.buffers[stream]) <= 65536
            if stream is self.child.stderr: continue
            while b'\n' in self.buffers[stream]:
                line, _, rest = self.buffers[stream].partition(b'\n'); self.buffers[stream][:] = rest
                value = json.loads(line); self.events.append(value); assert len(self.events) <= 1024
                if value['event'] == 'uboot_health_owner_started':
                    self.started = value; self.main_pidfd = os.pidfd_open(value['updater_pid'])
                elif value['event'] == 'update_ready': self.ready = value
                elif value['event'] == 'update_status': self.status = value
                if value['event'].startswith('uboot_'): print(json.dumps(value, separators=(',', ':')), flush=True)
        if self.want_processes and self.ready and self.processes is None:
            assert self.started and self.ready['owner_updater_pid'] == self.started['updater_pid']
            self.processes = self.process_files(self.gateway, SimpleNamespace(child=SimpleNamespace(pid=self.started['updater_pid'])), self.expected)

    def until(self, predicate, seconds=180):
        end = time.monotonic() + seconds
        while not predicate():
            assert time.monotonic() < end, ('no-effect owner deadline', bytes(self.buffers[self.child.stderr])[-8192:])
            self.pump()
            assert self.child.poll() is None or predicate() or self.active, ('Root exited before expected evidence', self.child.returncode, bytes(self.buffers[self.child.stderr])[-8192:])

    def exited(self):
        self.until(lambda: self.child.poll() is not None and not self.active)
        self.child.wait(timeout=3)

    def terminal(self, operation):
        self.until(lambda: self.ready and self.status and self.status['phase'] == 8 and self.processes)
        assert self.status['journal_phase'] == 2 and self.status['confirm_calls'] == 0 and self.status['operation'] == operation
        matches = [r for r in self.events if r['event'] == 'uboot_health_no_effect_resume']
        assert len(matches) == 1 and matches[0]['operation'] == operation and matches[0]['physical_dispatches_this_process'] == 0
        assert not any(r['event'] == 'uboot_scoped_confirmation' for r in self.events)
        until = time.monotonic() + 0.7
        while time.monotonic() < until:
            self.pump(); assert self.child.poll() is None
            assert self.status['phase'] == 8 and self.status['confirm_calls'] == 0
        return matches[0]

    def stop(self):
        if self.child.poll() is None:
            self.child.stdin.write(b'quit\n'); self.child.stdin.flush(); self.exited()
        self.child.wait(timeout=3); assert self.child.returncode == 0, bytes(self.buffers[self.child.stderr])[-8192:]
        lease_available()

    def close(self):
        if self.child.poll() is None:
            try: self.stop()
            except BaseException: self.child.kill(); self.child.wait(timeout=3); lease_available()
        if self.main_pidfd is not None: os.close(self.main_pidfd); self.main_pidfd = None
        for stream in (self.child.stdin, self.child.stdout, self.child.stderr): stream.close()


def confirm_no_effect(gateway, info, settings, expected, memory, process_files):
    assert Path('/etc/sbk-slot').read_text() == 'B\n' and Path('/etc/sbk-trial-mode').read_text() == 'fallback\n'
    assert Path('/etc/sbk-health-no-effect').read_text() == 'native-health-no-effect-v1\n'
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip(); instances = []
    def start(fault=False):
        value = Owner(gateway, info, settings, memory, expected, process_files, fault); instances.append(value); return value
    try:
        cut = start(True); cut.exited()
        assert cut.child.returncode == 87 and cut.started and cut.ready
        assert cut.main_pidfd is not None and select.select([cut.main_pidfd], [], [], 3)[0]
        lease_available()
        current = [p for p in ROOT.glob('healthy-*-intent.json') if json.loads(protected_file(p))['boot'] == boot]
        assert len(current) == 1
        raw_intent = protected_file(current[0]); intent = json.loads(raw_intent); operation = intent['operation']
        assert len(operation) == 32 and set(operation) <= set('0123456789abcdef')
        prefix = 'healthy-' + operation + '-'; before = nor_sha()
        assert intent['version'] == 4 and intent['before'] == before and intent['after'] != before
        assert intent['context']['requester']['pid'] == cut.started['updater_pid']
        assert not (ROOT/(prefix+'receipt.json')).exists() and not (ROOT/(prefix+'outcome.json')).exists()
        core_path = Path('/run/sbk-root-confirmation')/cut.ready['boot']/'journal/trial-state.json'
        raw_core = protected_file(core_path, uid=21005, maximum=8192)
        assert json.loads(raw_core)['payload']['trial']['phase'] == 2
        assert json.loads(raw_core)['payload']['trial']['operation'] == operation
        expiry = [r for r in cut.events if r['event'] == 'uboot_health_precommit_expired']
        outcome_cut = [r for r in cut.events if r['event'] == 'uboot_health_no_effect_cut']
        assert len(expiry) == len(outcome_cut) == 1
        assert expiry[0]['operation'] == operation and expiry[0]['validated_ms'] < expiry[0]['deadline_ms'] <= expiry[0]['expired_ms']
        assert 0 < expiry[0]['deadline_ms'] - expiry[0]['issued_ms'] <= 500
        assert outcome_cut[0]['child_quiesced'] and not outcome_cut[0]['outcome_published'] and outcome_cut[0]['observed_sha256'] == before
        # Explicit partial-file injection; this is not a physical powercut claim.
        write_record(prefix+'outcome.next', b'{partial', exclusive=True)
        first = start(); first_resume = first.terminal(operation)
        raw_outcome = protected_file(ROOT/(prefix+'outcome.json')); outcome = json.loads(raw_outcome)
        assert outcome['intent_sha256'] == digest(raw_intent) and outcome['observed_sha256'] == before
        assert outcome['no_regrant'] and outcome['child_quiesced'] and not (ROOT/(prefix+'outcome.next')).exists()
        assert first.started['job'] == cut.started['job'] and first.started['native_admission_sha256'] == cut.started['native_admission_sha256']
        first.stop()
        denials = []
        for probe in ('intent_hash', 'conflicting_receipt'):
            if probe == 'intent_hash':
                corrupted = dict(outcome); corrupted['intent_sha256'] = 'a'*64 if outcome['intent_sha256'] != 'a'*64 else 'b'*64
                write_record(prefix+'outcome.json', json.dumps(corrupted).encode())
            else:
                fake = {'format':'sbk.edge.nor-guard-lab-receipt','version':4,'action':intent['action'],'operation':operation,'boot':boot,
                    'after':intent['after'],'context':intent['context'],'resolved_by_readback':True,'child_quiesced':True,
                    'completion_ack_used':False,'effect_dispatches':1,'observed_exit':0,'reconciled':False,'install_authority':False}
                write_record(prefix+'receipt.json',json.dumps(fake,separators=(',',':')).encode(),exclusive=True)
            denied = start(); denied.exited()
            assert denied.child.returncode != 0 and denied.started is None and denied.ready is None
            assert not any(r['event'] == 'uboot_scoped_confirmation' for r in denied.events)
            assert nor_sha() == before and protected_file(current[0]) == raw_intent
            lease_available(); denials.append(probe)
            event('uboot_health_no_effect_denial', boot=boot, operation=operation, probe=probe, before_main_launch=True, raw_nor_sha256=before, physical_regrant=False)
            if probe == 'intent_hash': write_record(prefix+'outcome.json',raw_outcome)
            else: remove_record(prefix+'receipt.json')
        final = start(); final_resume = final.terminal(operation)
        assert final.started['job'] == cut.started['job'] and final.started['native_admission_sha256'] == cut.started['native_admission_sha256']
        assert len({cut.started['updater_pid'],first.started['updater_pid'],final.started['updater_pid']}) == 3
        assert nor_sha() == before and protected_file(current[0]) == raw_intent and protected_file(ROOT/(prefix+'outcome.json')) == raw_outcome
        assert protected_file(core_path,uid=21005,maximum=8192) == raw_core
        event('uboot_health_no_effect_snapshot', boot=boot, operation=operation, intent=intent, outcome=outcome,
            sha256={'intent':digest(raw_intent),'outcome':digest(raw_outcome)}, raw_nor_sha256=before)
        proof = {'event':'uboot_health_no_effect_verified','boot':boot,'operation':operation,'job':cut.started['job'],
            'old_updater_pid':cut.started['updater_pid'],'new_updater_pids':[first.started['updater_pid'],final.started['updater_pid']],
            'same_boot_resumes':2,'new_main_confirm_calls':0,'physical_regrant':False,'partial_staging_injected':True,
            'denials':denials,'before_resume_nor_sha256':before,'response_version':2,'outcome_version':1,'journal_version':4,
            'core_intent_unchanged':True,'production_admission':False}
        print(json.dumps(proof,separators=(',',':')),flush=True)
        return {'confirmed':False,'processes':final.processes,'job':final.started['job'],'resumed':True,'operation':operation,
            'native_admission_sha256':final.started['native_admission_sha256'],'service_fault':'precommit_expired',
            'root_gate_verified':False,'file_backend_only':False,'main_status':final.status,'no_effect':proof}
    finally:
        for instance in reversed(instances): instance.close()
