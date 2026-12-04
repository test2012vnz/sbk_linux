"""Explicit readonly-payload startup fault; never boot or update authority."""
import hashlib
import json
import os
from pathlib import Path
import stat
import struct
import sys
import uuid
import zlib

MARKER = {'format': 'sbk.edge.qemu.generation-lab', 'version': 2,
          'scenario': 'post-confirm-fallback-v1', 'production_admission': False}
SCHEDULE = {'format': 'sbk.edge.qemu.startup-fault', 'version': 1, 'slot': 'A',
            'release': 'generation-A2', 'step': 5, 'attempts': 3,
            'cutpoint': 'before_gateway_startup', 'production_admission': False}
STEPS = (('A', 0, 1), ('B', 1, None), ('B', 1, 2), ('A', 2, None),
         ('A', 2, None), ('B', 2, None), ('B', 2, 3), ('A', 3, None))
ARCHIVE_RECORDS = 4096
ARCHIVE_ACTIVE_BUDGET_MS = 600_000  # Eight gateway boots, three installs and margin.
ARCHIVE_SEED_RESERVE = 64
FAULT_STATE = Path('/state/generation-startup-fault.json')
PROGRESS = Path('/state/generation-progress.json')
MACS = ('52:54:00:ab:00:01', '52:54:00:ab:00:02')
ENV_BYTES, SECTOR_BYTES, NOR_OFFSET = 16384, 262144, 67108864


def need(condition, message):
    if not condition: raise ValueError(message)


def pairs(items):
    value = {}
    for name, child in items:
        need(name not in value, 'duplicate fixture field'); value[name] = child
    return value


def read(path, maximum=4096):
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        before = os.fstat(fd)
        need(stat.S_ISREG(before.st_mode) and before.st_uid == before.st_gid == 0 and before.st_nlink == 1
             and not before.st_mode & 0o022 and 0 < before.st_size <= maximum, 'protected bounded fixture file')
        raw = os.read(fd, maximum + 1); after = os.fstat(fd); named = os.stat(path, follow_symlinks=False)
        stamp = lambda item: (item.st_dev, item.st_ino, item.st_mode, item.st_uid, item.st_gid,
                              item.st_nlink, item.st_size, item.st_mtime_ns, item.st_ctime_ns)
        need(len(raw) == before.st_size and stamp(before) == stamp(after) == stamp(named), 'fixture file changed')
        return raw
    finally: os.close(fd)


def decode(raw):
    need(0 < len(raw) <= 4096 and b'\0' not in raw, 'fixture JSON bound')
    return json.loads(raw, object_pairs_hook=pairs)


def exact(value, expected):
    return type(value) is type(expected) and (set(value) == set(expected) and all(exact(value[key], child)
            for key, child in expected.items()) if type(expected) is dict else value == expected)


def progress():
    value = decode(read(PROGRESS)) if PROGRESS.exists() else {'step': 0}
    need(type(value) is dict and set(value) == {'step'} and type(value['step']) is int
         and 0 <= value['step'] < len(STEPS), 'fallback fixture progress')
    return value['step']


def validate_history(value):
    need(type(value) is dict and set(value) == {'format', 'version', 'boots'}
         and value['format'] == 'sbk.edge.qemu.startup-fault-progress' and type(value['version']) is int
         and value['version'] == 1 and type(value['boots']) is list and len(value['boots']) <= 3, 'fault progress shape')
    seen = set()
    for index, entry in enumerate(value['boots']):
        need(type(entry) is dict and set(entry) == {'boot', 'a_left', 'b_left', 'sector_sha256'}, 'fault boot shape')
        boot = entry['boot']; canonical = str(uuid.UUID(boot))
        need(canonical == boot and uuid.UUID(boot).int != 0 and boot not in seen, 'fault boot identity')
        need(type(entry['a_left']) is int and type(entry['b_left']) is int
             and entry['a_left'] == 2-index and entry['b_left'] == 3, 'fault consumed counter sequence')
        need(type(entry['sector_sha256']) is str and len(entry['sector_sha256']) == 64
             and all(c in '0123456789abcdef' for c in entry['sector_sha256']), 'fault sector hash')
        seen.add(boot)
    return value


def history():
    return validate_history(decode(read(FAULT_STATE)) if FAULT_STATE.exists() else
                            {'format': 'sbk.edge.qemu.startup-fault-progress', 'version': 1, 'boots': []})


def payload_job(step, slot):
    need(type(step) is int and 0 <= step < len(STEPS) and slot in ('A', 'B'), 'payload selection scope')
    need(slot == STEPS[step][0] or (step == 5 and slot == 'A'), 'payload selection slot')
    return 3 if step == 6 else 1 if slot == 'A' else 2


def native_fixture_scope():
    need(os.geteuid() == 0 and os.uname().machine == 'aarch64', 'QEMU-only startup fixture')
    need(exact(decode(read(Path('/etc/sbk-generation-lab.json'))), MARKER), 'fallback marker')
    need(exact(decode(read(Path('/payload/startup-fault.json'))), SCHEDULE), 'immutable fault schedule')
    need(os.statvfs('/').f_flag & os.ST_RDONLY and os.statvfs('/payload').f_flag & os.ST_RDONLY,
         'fixture root and payload must be readonly')
    slot = read(Path('/etc/sbk-slot'), 16).decode().strip()
    need(slot in ('A', 'B') and ('rauc.slot='+slot) in Path('/proc/cmdline').read_text().split(), 'actual fixture slot')
    return slot, progress()


def archive_record_limit(marker, settings):
    """Bounded fixture budget, never a production archive policy override."""
    need(exact(marker, MARKER), 'fallback archive marker')
    need(type(settings) is dict and settings.get('fixture_capture_ms') == 200
         and settings.get('fixture_flush_ms') == 100 and settings.get('max_db_pages') == 128
         and settings.get('retention_ms') == 864000000, 'fallback archive budget assumptions')
    native_fixture_scope()
    return ARCHIVE_RECORDS


def environment(sector):
    need(len(sector) == SECTOR_BYTES and struct.unpack('<I', sector[:4])[0] == zlib.crc32(sector[4:ENV_BYTES]), 'fixture NOR CRC/size')
    end = sector.find(b'\0\0', 4, ENV_BYTES)
    need(end >= 0 and not any(sector[end+2:ENV_BYTES]), 'fixture NOR padding')
    values = {}
    for entry in sector[4:end].split(b'\0'):
        key, equal, value = entry.partition(b'=')
        need(equal and key not in values, 'fixture NOR duplicate')
        values[key] = value
    return {name.decode('ascii'): value.decode('ascii') for name, value in values.items()}


def store(value):
    validate_history(value)
    temporary = FAULT_STATE.with_suffix('.next')
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_CLOEXEC | os.O_NOFOLLOW, 0o600)
    try:
        raw = (json.dumps(value, sort_keys=True) + '\n').encode(); need(len(raw) <= 4096, 'fault state quota')
        with os.fdopen(fd, 'wb', closefd=False) as stream:
            stream.write(raw); stream.flush(); os.fsync(fd)
    finally: os.close(fd)
    os.replace(temporary, FAULT_STATE)
    directory = os.open(FAULT_STATE.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try: os.fsync(directory)
    finally: os.close(directory)


def sector_measurement():
    descriptor = os.open('/dev/mtd0', os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
    try:
        need(stat.S_ISCHR(os.fstat(descriptor).st_mode), 'fixture NOR character device')
        sector = os.pread(descriptor, SECTOR_BYTES, NOR_OFFSET)
    finally: os.close(descriptor)
    environment(sector)
    return sector


def record_sector(kind, step, slot, sector):
    need(kind in ('startup', 'pre-action') and type(step) is int and 0 <= step < len(STEPS), 'sector measurement kind/step')
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    need(str(uuid.UUID(boot)) == boot and uuid.UUID(boot).int != 0, 'measurement boot')
    need(len(list(Path('/state').glob('generation-*-sector-*.bin'))) < 13, 'private sector snapshot quota')
    leaf = 'generation-' + kind + '-sector-' + boot.replace('-', '') + '.bin'
    target = Path('/state') / leaf; temporary = target.with_suffix('.next')
    need(len(sector) == SECTOR_BYTES, 'bounded sector snapshot')
    with temporary.open('xb') as stream:
        os.chmod(temporary, 0o600); stream.write(sector); stream.flush(); os.fsync(stream.fileno())
    os.link(temporary, target, follow_symlinks=False); temporary.unlink()
    directory = os.open(target.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try: os.fsync(directory)
    finally: os.close(directory)
    print(json.dumps({'event': 'uboot_generation_' + kind.replace('-', '_') + '_nor', 'step': step,
        'boot': boot, 'slot': slot, 'file': leaf, 'bytes': len(sector), 'sha256': hashlib.sha256(sector).hexdigest(),
        'effect_dispatches': 0, 'production_admission': False}, separators=(',', ':')), flush=True)


def pre_action():
    slot, step = native_fixture_scope()
    need(step in (2, 6) and slot == 'B', 'snapshot before declared signed install')
    record_sector('pre-action', step, slot, sector_measurement())


def before_startup():
    slot, step = native_fixture_scope()
    state = history()
    sector = sector_measurement(); record_sector('startup', step, slot, sector)
    if step < 5:
        need(not state['boots'], 'fault history precedes confirmed prefix'); return False
    if slot != 'A' or step != 5:
        need(len(state['boots']) == 3, 'fallback must follow three real fault boots'); return False
    need(read(Path('/etc/sbk-release'), 64).decode().strip() == SCHEDULE['release'], 'fault release image')
    need(len(state['boots']) < 3 and not Path('/run/sbk-root-confirmation').exists(), 'fault before health owner only')
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    need(str(uuid.UUID(boot)) == boot and uuid.UUID(boot).int != 0 and all(row['boot'] != boot for row in state['boots']), 'new fault boot')
    values = environment(sector)
    need(values['BOOT_ORDER'] == 'A B' and values['SBK_TRIAL_GENERATION'] == '2', 'fault generation/order')
    entry = {'boot': boot, 'a_left': int(values['BOOT_A_LEFT']), 'b_left': int(values['BOOT_B_LEFT']),
             'sector_sha256': hashlib.sha256(sector).hexdigest()}
    macs = sorted(path.joinpath('address').read_text().strip() for path in Path('/sys/class/net').iterdir() if path.name != 'lo')
    memory = int(next(row.split()[1] for row in Path('/proc/meminfo').read_text().splitlines() if row.startswith('MemTotal:')))
    need(macs == sorted(MACS) and 196608 <= memory <= 262144, '256MiB and two NICs on fault boot')
    state['boots'].append(entry); store(state)
    print(json.dumps({'event': 'uboot_generation_fault_boot', **entry, 'slot': slot, 'attempt': len(state['boots']),
        'cutpoint': SCHEDULE['cutpoint'], 'memtotal_kib': memory, 'macs': macs,
        'native_health_started': False, 'effect_dispatches': 0, 'production_admission': False}, separators=(',', ':')), flush=True)
    return True


def main():
    need(sys.argv[1:] in (['--job'], ['--startup']), 'closed fixture arguments')
    if sys.argv[1] == '--job':
        slot, step = native_fixture_scope(); print(payload_job(step, slot)); return 0
    return 75 if before_startup() else 0


if __name__ == '__main__': sys.exit(main())
