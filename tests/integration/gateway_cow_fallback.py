"""Declared pre-service COW startup faults, with no NOR write authority."""
import hashlib
import json
import os
from pathlib import Path
import stat
import struct
import subprocess
import uuid
import zlib

SCENARIO = {'mode': 'fallback-health', 'job': 1}
PROGRESS = Path('/state/rl09-cow-fallback-progress.json')
ENV_BYTES, SECTOR_BYTES, NOR_OFFSET = 16384, 262144, 67108864


def need(condition, message):
    if not condition:
        raise ValueError(message)


def pairs(items):
    value = {}
    for key, child in items:
        need(key not in value, 'duplicate fallback fixture field')
        value[key] = child
    return value


def read(path, maximum=4096):
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        before = os.fstat(fd)
        need(stat.S_ISREG(before.st_mode) and before.st_uid == before.st_gid == 0 and
             before.st_nlink == 1 and not before.st_mode & 0o022 and 0 < before.st_size <= maximum,
             'protected bounded fallback fixture')
        raw = os.read(fd, maximum + 1)
        stamp = lambda s: (s.st_dev, s.st_ino, s.st_mode, s.st_uid, s.st_gid, s.st_nlink,
                           s.st_size, s.st_mtime_ns, s.st_ctime_ns)
        need(len(raw) == before.st_size and stamp(before) == stamp(os.fstat(fd)) ==
             stamp(os.stat(path, follow_symlinks=False)), 'fallback fixture changed')
        return raw
    finally:
        os.close(fd)


def validate_history(value):
    need(type(value) is dict and set(value) == {'version', 'boots'} and
         type(value['version']) is int and value['version'] == 1 and
         type(value['boots']) is list and len(value['boots']) <= 3, 'fallback fault history shape')
    seen = set()
    for index, row in enumerate(value['boots']):
        need(type(row) is dict and set(row) == {'boot', 'a_left', 'b_left', 'sector_sha256'},
             'fallback fault boot shape')
        boot = row['boot']
        need(type(boot) is str and str(uuid.UUID(boot)) == boot and uuid.UUID(boot).int != 0 and
             boot not in seen, 'unique canonical fallback fault boot')
        need(type(row['a_left']) is int and type(row['b_left']) is int and
             row['a_left'] == 2 and row['b_left'] == 2-index, 'natural B fault counter sequence')
        digest = row['sector_sha256']
        need(type(digest) is str and len(digest) == 64 and
             all(c in '0123456789abcdef' for c in digest), 'fallback fault sector digest')
        seen.add(boot)
    return value


def sector():
    fd = os.open('/dev/mtd0', os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
    try:
        need(stat.S_ISCHR(os.fstat(fd).st_mode), 'fallback LAB NOR device')
        raw = os.pread(fd, SECTOR_BYTES, NOR_OFFSET)
    finally:
        os.close(fd)
    need(len(raw) == SECTOR_BYTES and struct.unpack('<I', raw[:4])[0] == zlib.crc32(raw[4:ENV_BYTES]),
         'fallback NOR CRC/size')
    end = raw.find(b'\0\0', 4, ENV_BYTES)
    need(end >= 0 and not any(raw[end+2:ENV_BYTES]), 'fallback NOR padding')
    values = {}
    for entry in raw[4:end].split(b'\0'):
        key, equal, value = entry.partition(b'=')
        need(equal and key not in values, 'fallback NOR duplicate key')
        values[key] = value
    return raw, {key.decode('ascii'): value.decode('ascii') for key, value in values.items()}


def before_startup(request):
    need(type(request) is dict and {key:value for key,value in request.items() if key!='pre_ota_services'} == SCENARIO and
         type(request['job']) is int,
         'explicit fallback health fixture')
    need(os.geteuid() == 0 and os.uname().machine == 'aarch64' and
         read(Path('/etc/sbk-cow-rl09-lab'), 64) == b'factory-and-boot-v1\n', 'QEMU COW fallback scope')
    need(os.statvfs('/').f_flag & os.ST_RDONLY and os.statvfs('/payload').f_flag & os.ST_RDONLY,
         'readonly signed root and fault payload')
    slot = read(Path('/etc/sbk-slot'), 16).decode().strip()
    need(slot in ('A', 'B') and 'rauc.slot='+slot in Path('/proc/cmdline').read_text().split(),
         'actual fallback boot slot')
    need(Path('/state/cow/factory.json').is_file() and Path('/state/cow-services').is_dir() and
         not Path('/run/sbk-root-confirmation').exists(), 'existing state before any health owner')
    history = validate_history(json.loads(read(PROGRESS), object_pairs_hook=pairs) if PROGRESS.exists()
                               else {'version': 1, 'boots': []})
    raw, values = sector()
    need(values['BOOT_ORDER'] == 'B A' and values['SBK_TRIAL_GENERATION'] == '1' and
         len(values.get('SBK_HEALTH_OP', '')) == 32, 'confirmed COW fallback preimage')
    if slot == 'A':
        need(len(history['boots']) == 3 and int(values['BOOT_B_LEFT'], 16) == 0 and
             int(values['BOOT_A_LEFT'], 16) == 1, 'source A only after three failed B boots')
        return False
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    need(len(history['boots']) < 3 and all(row['boot'] != boot for row in history['boots']),
         'new bounded B fault boot')
    row = {'boot': boot, 'a_left': int(values['BOOT_A_LEFT'], 16),
           'b_left': int(values['BOOT_B_LEFT'], 16), 'sector_sha256': hashlib.sha256(raw).hexdigest()}
    history['boots'].append(row)
    validate_history(history)
    temporary = PROGRESS.with_suffix('.next')
    with temporary.open('xb') as stream:
        os.chmod(temporary, 0o600)
        stream.write((json.dumps(history, separators=(',', ':'))+'\n').encode())
        stream.flush()
        os.fsync(stream.fileno())
    os.replace(temporary, PROGRESS)
    directory = os.open(PROGRESS.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)
    need(sector()[0] == raw, 'fault has no NOR write effect')
    print(json.dumps({'event': 'rl09_cow_fault_boot', **row, 'slot': slot, 'attempt': len(history['boots']),
        'cutpoint': 'before_gateway_startup', 'native_health_started': False, 'effect_dispatches': 0,
        'production_admission': False}, separators=(',', ':')), flush=True)
    os.sync()
    for path in ('/payload', '/state'):
        subprocess.run(['/bin/busybox', 'umount', path], check=True)
    subprocess.run(['/bin/busybox', 'poweroff', '-f'], check=True)
    # Never continue to Manager if the kernel unexpectedly returns from poweroff.
    raise RuntimeError('fault poweroff returned')


def source_boot(observed):
    import gateway_cow_rl09 as cow
    plan = json.loads((cow.ROOT/'job-1/plan.json').read_text())
    source = plan['source']
    cow.require(observed['slot'] == 'A' and observed['config_branch'] ==
                {'branch_id': source['branch_id'], 'version': source['expected']},
                'actual source Manager and full held version on fallback')
    cow.emit('rl09_cow_fallback_boot', **observed, health_confirmed=False, counter_rearmed=False)
