#!/usr/bin/env python3
"""Seed and audit the IEC104 store of closed, private Horus VMware images."""

import argparse
from contextlib import closing
import hashlib
import json
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import tempfile

from check_compact_vmware import DISK_BYTES
from check_maintenance_ota_vmware import clone, ranges


MIB = 1 << 20
USERDATA = (132 * MIB, 36 * MIB)
STAGING = (168 * MIB, 64 * MIB)
ARCHIVE = (232 * MIB, 10 * MIB)
B_ROOT = (204800 * 512, 65536 * 512)
CONNECTOR = 'etc/sbk-edge/horus-ota/startup/connector.json'


def run(*args):
    result = subprocess.run(args, check=True, capture_output=True, timeout=45)
    return result.stdout


def extract(image, region, target):
    if not image.is_file() or image.is_symlink() or image.stat().st_size != DISK_BYTES:
        raise ValueError('Expected a complete Horus VMware regular file')
    start, size = region
    with image.open('rb') as source, target.open('xb') as output:
        source.seek(start)
        for _ in range(size // MIB):
            chunk = source.read(MIB)
            if len(chunk) != MIB:
                raise ValueError('Short disk image read')
            output.write(chunk)


def get_profile(image, tmp):
    root = tmp / 'source.squashfs'
    extract(image, B_ROOT, root)
    cfg = json.loads(run('unsquashfs', '-cat', root, CONNECTOR))['iec104']
    profile = cfg['archive']
    path = profile['path']
    if ((profile['max_records'], profile['max_db_pages']) != (256, 128) or
            not re.fullmatch(r'/data/(?:[a-zA-Z0-9_-]+/)+evn\.db', path)):
        raise ValueError('Unexpected archive quota or path in signed r27')
    return path.removeprefix('/data'), bytes(profile['identity']).hex(), str(cfg['common_address'])


def read_db(volume, path, output, *, allow_wal=False):
    info = run('debugfs', '-R', f'stat {path}', volume).decode()
    mode = re.search(r'Type:\s+regular\s+Mode:\s+([0-7]+)', info)
    owner = re.search(r'User:\s+(\d+)\s+Group:\s+(\d+)', info)
    if not mode or not owner:
        raise ValueError('Expected regular Connector archive database')
    run('debugfs', '-R', f'dump {path} {output}', volume)
    if not output.is_file() or not output.stat().st_size:
        raise ValueError('Archive extraction failed')
    for suffix in ('-wal', '-shm'):
        stat = subprocess.run(['debugfs', '-R', f'stat {path}{suffix}', volume], check=True,
                              capture_output=True, timeout=10)
        if b'File not found' in stat.stderr:
            continue
        if not allow_wal:
            raise ValueError('Archive was not closed before preparing a new clone')
        # Replay, if required, only against this private copy. SQLite rebuilds
        # the shared-memory index in the scratch directory.
        if suffix == '-wal':
            run('debugfs', '-R', f'dump {path}{suffix} {output}{suffix}', volume)
    return mode[1], owner[1], owner[2]


def audit_db(db, keep):
    uri = db.resolve().as_uri() + '?mode=ro'
    with sqlite3.connect(uri, uri=True) as connection:
        if connection.execute('PRAGMA quick_check').fetchone() != ('ok',):
            raise ValueError('IEC104 database integrity failed')
        pages = connection.execute('PRAGMA page_count').fetchone()[0]
        cursor, last, expired = connection.execute('SELECT cursor,last_seq,expired FROM station WHERE id=1').fetchone()
        records, pending = connection.execute('SELECT count(*),count(CASE WHEN seq>? THEN 1 END) FROM sample',
                                              (cursor,)).fetchone()
        digest = hashlib.sha256()
        for row in connection.execute('SELECT seq,utc_ms,offset_min,valid,hex(payload) FROM sample '
                                      'WHERE seq<=? ORDER BY seq', (keep if keep is not None else last,)):
            digest.update(json.dumps(row, separators=(',', ':')).encode() + b'\n')
        return dict(records=records, pending=pending, cursor=cursor, last_sequence=last, expired=expired, pages=pages,
                    retained_sha256=digest.hexdigest())


def describe(image, path, tmp, keep=None, *, allow_wal=False):
    volume, db = tmp / 'userdata.img', tmp / 'existing.db'
    extract(image, USERDATA, volume)
    props = read_db(volume, path, db, allow_wal=allow_wal)
    return volume, db, props, audit_db(db, keep)


def seed(parent, output, seed_count, tool, tmp):
    path, identity, address = get_profile(parent, tmp)
    volume, original, props, before = describe(parent, path, tmp, allow_wal=True)
    clone(parent, output)
    mode, uid, gid = props
    db = tmp / 'seed.db'
    # Copy committed SQLite state before changing the clone. The parent may
    # retain its WAL after the bench fixture stops the VM.
    with closing(sqlite3.connect(original.resolve().as_uri() + '?mode=ro', uri=True)) as source:
        with closing(sqlite3.connect(db)) as destination:
            source.backup(destination)
    run(tool, 'seed', db, identity, address, str(seed_count))
    seeded_original = audit_db(db, before['last_sequence'])
    if seeded_original['retained_sha256'] != before['retained_sha256']:
        raise ValueError('Seeding changed existing records')
    command_file = tmp / 'update-userdata.debugfs'
    regular_mode = 0o100000 | int(mode, 8)
    sidecars = []
    for suffix in ('-wal', '-shm'):
        if run('debugfs', '-R', f'stat {path}{suffix}', volume):
            sidecars.append(f'rm {path}{suffix}\n')
    command_file.write_text(''.join(sidecars) + f'rm {path}\nwrite {db} {path}\nsif {path} mode 0{regular_mode:o}\n'
                            f'sif {path} uid {uid}\nsif {path} gid {gid}\n')
    run('debugfs', '-w', '-f', command_file, volume)
    copy = tmp / 'readback.db'
    if read_db(volume, path, copy) != props or copy.read_bytes() != db.read_bytes():
        raise ValueError('Archive bytes or ownership changed when copying onto the clone')
    run('e2fsck', '-fn', volume)
    with output.open('r+b') as disk, volume.open('rb') as data:
        disk.seek(USERDATA[0])
        shutil.copyfileobj(data, disk, length=MIB)
    if ranges(output, 'AB') != ranges(parent, 'AB'):
        raise ValueError('Seeding changed boot partitions')
    result = audit_db(db, None)
    if (result['records'], result['pending'], result['expired']) != (seed_count, seed_count, 0):
        raise ValueError('Seed counts do not match the proposed fixture')
    return {'archive_path': path, 'parent': before, 'seeded': result, 'copied_archive_sidecars': len(sidecars)}


def stage(image, tmp):
    volume = tmp / 'staging.img'
    extract(image, STAGING, volume)
    result = {}
    for name in ('install-plan.json', 'install-request.json', 'web-state.json'):
        body = run('debugfs', '-R', f'cat /control/{name}', volume)
        result[name] = json.loads(body) if body else None
    return result


def directory_hash(image, tmp, region, path):
    volume = tmp / 'archive.img'
    extract(image, region, volume)
    destination = tmp / 'inventory'
    destination.mkdir()
    run('debugfs', '-R', f'rdump {path} {destination}', volume)
    root = destination / Path(path).name
    if not root.is_dir():
        raise ValueError('Could not extract the installed job metadata')
    return {str(file.relative_to(root)): hashlib.sha256(file.read_bytes()).hexdigest()
            for file in sorted(root.rglob('*')) if file.is_file()}


def audit(parent, result, job, state, tmp):
    path, _, _ = get_profile(parent, tmp)
    before_dir, after_dir = tmp / 'before', tmp / 'after'
    before_dir.mkdir()
    after_dir.mkdir()
    _, _, _, before = describe(parent, path, before_dir)
    _, _, _, after = describe(result, path, after_dir, before['last_sequence'], allow_wal=True)
    if (before['retained_sha256'] != after['retained_sha256'] or before['cursor'] != after['cursor'] or
            after['pending'] < before['pending'] or after['expired']):
        raise ValueError('IEC104 existing records, cursor or retention changed')
    before_stage, after_stage = stage(parent, before_dir), stage(result, after_dir)
    receipt = after_stage.pop('web-state.json')
    before_stage.pop('web-state.json')
    if receipt['job'] != job or receipt['state'] != state:
        raise ValueError('Unexpected Web OTA receipt')
    jobs_unchanged = None
    if state == 'install_failed':
        jobs_unchanged = (directory_hash(parent, before_dir, ARCHIVE, '/metadata-jobs') ==
                          directory_hash(result, after_dir, ARCHIVE, '/metadata-jobs'))
        if (after['records'] not in (255, 256) or any(value and job in json.dumps(value) for value in after_stage.values()) or
                ranges(result, 'AB') != ranges(parent, 'AB') or not jobs_unchanged):
            raise ValueError('Refusal changed slot contents or created an install plan or reservation')
    return {'state': state, 'job': job, 'before': before, 'after': after, 'slots': ranges(result, 'AB'),
            'stage_metadata_retained': before_stage == after_stage, 'archive_job_metadata_unchanged': jobs_unchanged}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('parent', type=Path)
    parser.add_argument('output', type=Path)
    modes = parser.add_subparsers(dest='mode', required=True)
    make = modes.add_parser('seed')
    make.add_argument('--count', type=int, choices=(32, 255), required=True)
    make.add_argument('--tool', type=Path, required=True)
    check = modes.add_parser('audit')
    check.add_argument('--job', required=True)
    check.add_argument('--state', choices=('confirmed', 'rolled_back', 'install_failed'), required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='iec104-audit-') as folder:
        tmp = Path(folder).resolve()
        if args.mode == 'seed':
            result = seed(args.parent, args.output, args.count, args.tool, tmp)
        else:
            result = audit(args.parent, args.output, args.job, args.state, tmp)
    print(json.dumps(result, indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
