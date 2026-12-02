#!/usr/bin/env python3
"""Build QEMU-only word-programmed CFI firmware from locked Ubuntu sources."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import stat
import subprocess
import tarfile
import time

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    with path.open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def snapshot(directory, destination, specification):
    path = directory / specification['name']
    descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(descriptor, 'rb') as source, destination.open('xb') as target:
        stamp = os.fstat(source.fileno())
        if not stat.S_ISREG(stamp.st_mode) or stamp.st_size != specification['bytes'] or stamp.st_nlink != 1:
            raise ValueError('invalid locked input ' + specification['name'])
        count = 0
        while chunk := source.read(64 * 1024):
            count += len(chunk)
            if count > specification['bytes']: raise ValueError('input grew')
            target.write(chunk)
    if count != specification['bytes'] or sha(destination) != specification['sha256']: raise ValueError('input checksum mismatch')


def extract(path, root):
    with tarfile.open(path) as archive:
        members = archive.getmembers()
        if len(members) > 100000 or sum(member.size for member in members) > 1024 * 1024 * 1024:
            raise ValueError('source archive bounds')
        archive.extractall(root, members=members, filter='data')


def config_values(path):
    result = {}
    for line in path.read_text().splitlines():
        if line.startswith('CONFIG_') and '=' in line:
            key, value = line.split('=', 1); result[key] = value
        elif line.startswith('# CONFIG_') and line.endswith(' is not set'):
            result[line[2:-11]] = 'n'
    return result


def build(args):
    os.umask(0o077); output = args.output.resolve()
    if Path('/var/tmp') not in output.parents and (REPO / 'build').resolve() not in output.parents:
        raise ValueError('fresh isolated LAB root required')
    output.mkdir(mode=0o700)
    policy = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['u_boot_source_lab']
    if not policy['lab_only'] or policy['build_variant'] != 'qemu-arm64-cfi-word-write-env16k-noop': raise ValueError('build policy')
    source_inputs, tools, sources, build_root = (output / name for name in ['inputs', 'host-tools', 'sources', 'build'])
    for path in [source_inputs, tools, sources, build_root]: path.mkdir(mode=0o700)
    environment = dict(os.environ, LC_ALL='C', SOURCE_DATE_EPOCH='1760000000', KBUILD_BUILD_USER='sbk-lab', KBUILD_BUILD_HOST='qemu-lab')
    prefix = args.cross_prefix
    if not re.fullmatch(r'/[A-Za-z0-9_./+\-]+-', prefix) or len(prefix) > 1024: raise ValueError('canonical cross prefix')
    compiler = Path(prefix + 'gcc')
    gnutls = args.host_gnutls_library.resolve(strict=True)
    if not stat.S_ISREG(gnutls.stat().st_mode): raise ValueError('host GnuTLS library')
    environment['LD_LIBRARY_PATH'] = str(compiler.parent.parent / 'lib/x86_64-linux-gnu')
    environment['PATH'] = str(tools / 'usr/bin') + ':' + environment['PATH']
    environment['BISON_PKGDATADIR'] = str(tools / 'usr/share/bison')

    def run(name, argv, cwd=None, timeout=120):
        began = time.monotonic(); print(json.dumps({'step': name, 'state': 'running'}), flush=True)
        with (output / (name + '.log')).open('xb') as log:
            result = subprocess.run(list(map(str, argv)), cwd=cwd, env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=timeout)
        status = {'argv': list(map(str, argv)), 'code': result.returncode, 'elapsed_seconds': time.monotonic() - began}
        (output / (name + '.status.json')).write_text(json.dumps(status, indent=2) + '\n')
        print(json.dumps({'step': name, **status}), flush=True)
        if result.returncode: raise ValueError('build step failed: ' + name)

    for number, specification in enumerate(policy['host_tools']):
        target = source_inputs / specification['name']; snapshot(args.packages, target, specification)
        run('extract-tool-' + str(number), ['dpkg-deb', '-x', target, tools])
    for specification in policy['archives']:
        snapshot(args.packages, source_inputs / specification['name'], specification)
    extract(source_inputs / policy['archives'][0]['name'], sources)
    directories = list(sources.iterdir())
    if len(directories) != 1 or not directories[0].is_dir(): raise ValueError('source tree shape')
    source = directories[0]
    extract(source_inputs / policy['archives'][1]['name'], source)
    patches = source / 'debian/patches'
    applied = []
    for line in (patches / 'series').read_text().splitlines():
        fields = shlex.split(line, comments=True)
        if not fields: continue
        relative = Path(fields[0])
        if relative.is_absolute() or '..' in relative.parts or fields[1:] not in ([], ['-p0'], ['-p1']): raise ValueError('patch series shape')
        patch = patches / relative
        run('patch-' + str(len(applied)), ['patch', '--batch', '--forward', fields[1] if len(fields) == 2 else '-p1', '-i', patch], source)
        applied.append({'name': str(relative), 'sha256': sha(patch)})
    if not 0 < len(policy['lab_patches']) <= 8: raise ValueError('LAB patch bounds')
    for number, specification in enumerate(policy['lab_patches']):
        relative = Path(specification['path'])
        if relative.is_absolute() or '..' in relative.parts or len(relative.parts) < 3 or relative.parts[:2] != ('packaging', 'ota'):
            raise ValueError('LAB patch path')
        local = REPO / relative
        target = source_inputs / ('lab-' + str(number) + '.patch')
        snapshot(local.parent, target, dict(specification, name=local.name))
        run('lab-patch-' + str(number), ['patch', '--batch', '--forward', '-p1', '-i', target], source)
    machine = subprocess.check_output([compiler, '-dumpmachine'], env=environment, text=True).strip()
    if machine != 'aarch64-linux-gnu': raise ValueError('compiler target')
    make = ['make', '-C', source, 'O=' + str(build_root), 'CROSS_COMPILE=' + prefix,
        'HOSTCFLAGS_mkeficapsule.o=-I' + str(tools / 'usr/include'), 'HOSTLDLIBS_mkeficapsule=' + str(gnutls)]
    run('defconfig', [*make, 'qemu_arm64_defconfig'])
    before = config_values(build_root / '.config')
    if before.get('CONFIG_SYS_FLASH_USE_BUFFER_WRITE') != 'y' or before.get('CONFIG_ENV_SIZE') != '0x40000' or before.get('CONFIG_ENV_SECT_SIZE') != '0x40000':
        raise ValueError('unexpected baseline CFI config')
    run('word-write-config', [source / 'scripts/config', '--file', build_root / '.config',
        '--disable', 'SYS_FLASH_USE_BUFFER_WRITE', '--set-val', 'ENV_SIZE', '0x4000'])
    run('olddefconfig', [*make, 'olddefconfig'])
    after = config_values(build_root / '.config')
    delta = {key: [before.get(key), after.get(key)] for key in before.keys() | after.keys() if before.get(key) != after.get(key)}
    if delta != {'CONFIG_SYS_FLASH_USE_BUFFER_WRITE': ['y', 'n'], 'CONFIG_ENV_SIZE': ['0x40000', '0x4000']}:
        raise ValueError('unexpected config changes: ' + str(delta))
    run('firmware', [*make, '-j2', 'u-boot.bin'], timeout=1200)
    firmware = build_root / 'u-boot.bin'
    report = {'format': 'sbk.edge.qemu-uboot-lab', 'format_version': 2, 'source': policy, 'lab_only': True,
        'firmware': str(firmware), 'firmware_bytes': firmware.stat().st_size, 'firmware_sha256': sha(firmware),
        'build_variant': policy['build_variant'], 'config': str(build_root / '.config'), 'config_sha256': sha(build_root / '.config'),
        'config_changes': delta, 'compiler': subprocess.check_output([compiler, '--version'], env=environment, text=True).splitlines()[0],
        'patches': applied, 'local_patches': policy['lab_patches'], 'host_gnutls': {'path': str(gnutls), 'sha256': sha(gnutls)},
        'boot_verified': False, 'real_ab_verified': False, 'install_authority': False}
    (output / 'uboot.json').write_text(json.dumps(report, indent=2) + '\n')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packages', required=True, type=Path)
    parser.add_argument('--cross-prefix', required=True)
    parser.add_argument('--host-gnutls-library', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    print(json.dumps(build(parser.parse_args())))
