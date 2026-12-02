"""Actual QEMU owner cuts and same-boot readback recovery, never mock grants."""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import select
import stat
import subprocess
import time


def protected_file(path, uid=0, maximum=4096):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    try:
        before = os.fstat(fd)
        assert stat.S_ISREG(before.st_mode) and before.st_uid == before.st_gid == uid
        assert before.st_mode & 0o7777 == 0o600 and before.st_nlink == 1 and 0 < before.st_size <= maximum
        raw = os.read(fd, maximum + 1)
        after = os.fstat(fd)
        fields = ('st_dev', 'st_ino', 'st_size', 'st_uid', 'st_gid', 'st_mode', 'st_nlink', 'st_mtime_ns', 'st_ctime_ns')
        assert len(raw) == before.st_size and all(getattr(after, field) == getattr(before, field) for field in fields)
        return raw
    finally:
        os.close(fd)


def nor_sha():
    assert Path('/etc/sbk-health-recovery').read_text() == 'native-health-recovery-v1\n'
    fd = os.open('/dev/mtd0', os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        assert stat.S_ISCHR(os.fstat(fd).st_mode)
        raw = os.pread(fd, 262144, 67108864)
        assert len(raw) == 262144
        return hashlib.sha256(raw).hexdigest()
    finally:
        os.close(fd)


def snapshot(operation):
    assert len(operation) == 32 and set(operation) <= set('0123456789abcdef')
    root = Path('/state/nor-guard')
    raw = {name: protected_file(root / ('healthy-' + operation + '-' + name + '.json')) for name in ('intent', 'receipt')}
    value = {name: json.loads(data) for name, data in raw.items()}
    assert all(value['intent'][key] == value['receipt'][key] for key in ('version', 'operation', 'boot', 'after', 'context'))
    sector_hash = nor_sha(); assert value['receipt']['after'] == sector_hash
    event = {'event': 'uboot_scoped_record_snapshot', **value, 'sha256': {name: hashlib.sha256(data).hexdigest() for name, data in raw.items()}, 'raw_nor_sha256': sector_hash}
    print(json.dumps(event, separators=(',', ':')), flush=True)
    return value


def inject(gateway, info, settings, memory):
    assert Path('/etc/sbk-health-recovery').read_text() == 'native-health-recovery-v1\n'
    assert os.uname().machine == 'aarch64' and os.geteuid() == 0
    slot = Path('/etc/sbk-slot').read_text().strip()
    assert slot in ('A', 'B')
    state = Path('/state/health-recovery'); state.mkdir(mode=0o700, exist_ok=True)
    done = state / (slot + '.json')
    if done.exists():
        previous = json.loads(protected_file(done)); assert previous['slot'] == slot and previous['format'] == 'sbk.edge.qemu.health-recovery'
        return None
    fault = 'after_readback' if slot == 'A' else 'lost_reply'
    config = Path('/run/gateway-health-owner.json')
    config.write_text(json.dumps({'format': 'sbk.edge.qemu.health-owner', 'version': 2, 'catalog': settings,
        'identity': {key: info['catalog_credentials'][key] for key in ('uid', 'gid')}, 'fault': fault})); config.chmod(0o600)
    owner = subprocess.Popen(['/bin/rauc-health-owner-lab', '--serve', str(config)], stdin=subprocess.PIPE,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    buffers = {owner.stdout: bytearray(), owner.stderr: bytearray()}
    started = ready = None
    pidfd = None; events = []; deadline = time.monotonic() + 180
    try:
        active = set(buffers)
        while active:
            assert time.monotonic() < deadline, ('recovery cut deadline', fault)
            gateway.drain(0.02); memory.sample()
            for stream in select.select(list(active), [], [], 0.02)[0]:
                data = os.read(stream.fileno(), 4096)
                if not data: active.remove(stream); continue
                buffers[stream].extend(data); assert len(buffers[stream]) <= 65536
                if stream is owner.stderr: continue
                while b'\n' in buffers[stream]:
                    line, _, rest = buffers[stream].partition(b'\n'); buffers[stream][:] = rest
                    event = json.loads(line); events.append(event)
                    if event['event'] == 'uboot_health_owner_started':
                        started = event; pidfd = os.pidfd_open(started['updater_pid'])
                    if event['event'] == 'update_ready': ready = event
                    if event['event'].startswith('uboot_'): print(json.dumps(event, separators=(',', ':')), flush=True)
        owner.wait(timeout=3)
        assert started and ready, ('cut before actual main ready', owner.returncode, bytes(buffers[owner.stderr])[-8192:])
        assert (owner.returncode == 86) if fault == 'after_readback' else owner.returncode in (0, 1)
        if fault == 'lost_reply': assert any(event['event'] == 'uboot_health_reply_dropped' for event in events)
        assert select.select([pidfd], [], [], 3)[0], 'original updater still live after owner cut'
        boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
        intents = []
        for path in Path('/state/nor-guard').glob('healthy-*-intent.json'):
            value = json.loads(protected_file(path))
            if value['boot'] == boot: intents.append(value)
        assert len(intents) == 1
        intent = intents[0]; operation = intent['operation']
        assert intent['context']['requester']['pid'] == started['updater_pid']
        assert intent['context']['requester']['uid'] == 21005 and intent['after'] == nor_sha()
        receipt = Path('/state/nor-guard') / ('healthy-' + operation + '-receipt.json')
        assert receipt.exists() is (fault == 'lost_reply')
        core = Path('/run/sbk-root-confirmation') / ready['boot'] / 'journal/trial-state.json'
        journal = json.loads(protected_file(core, uid=21005, maximum=8192))['payload']
        assert journal['trial']['phase'] == 2 and journal['trial']['operation'] == operation
        # A new owner may act only after the old effect writer released the lease.
        fd = os.open('/state/nor-guard/owner.lock', os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC)
        try:
            until = time.monotonic() + 3
            while True:
                try: fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB); break
                except BlockingIOError:
                    assert time.monotonic() < until, 'orphan writer kept owner lease'; time.sleep(0.01)
        finally: os.close(fd)
        return {'fault': fault, 'slot': slot, 'boot': boot, 'job': started['job'], 'operation': operation,
            'old_updater_pid': started['updater_pid'], 'before_resume_nor_sha256': nor_sha(), 'state_path': str(done)}
    finally:
        if owner.poll() is None: owner.kill(); owner.wait(timeout=3)
        if pidfd is not None: os.close(pidfd)
        for stream in (owner.stdin, owner.stdout, owner.stderr): stream.close()


def finish(recovery, result, records):
    if recovery is None: return
    assert result['resumed'] and result['job'] == recovery['job'] and result['operation'] == recovery['operation']
    assert result['processes']['updater']['pid'] != recovery['old_updater_pid']
    assert result['main_status']['confirm_calls'] == 0 and result['main_status']['phase'] == 3
    assert nor_sha() == recovery['before_resume_nor_sha256'] and records['receipt']['reconciled'] is (recovery['fault'] == 'after_readback')
    event = {'event': 'uboot_health_recovery_verified', **{key: value for key, value in recovery.items() if key != 'state_path'},
        'new_updater_pid': result['processes']['updater']['pid'], 'new_main_confirm_calls': 0, 'physical_regrant': False,
        'format': 'sbk.edge.qemu.health-recovery', 'version': 1}
    path = Path(recovery['state_path']); path.write_text(json.dumps(event)); path.chmod(0o600)
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try: os.fsync(fd); os.fsync(directory)
    finally: os.close(fd); os.close(directory)
    result['recovery'] = event
    print(json.dumps(event, separators=(',', ':')), flush=True)
