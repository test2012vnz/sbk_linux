#!/usr/bin/env python3
"""Provision locked QEMU ARM64 U-Boot into a fresh LAB root; no system install."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess

REPO = Path(__file__).resolve().parents[2]
MAX_PACKAGE_BYTES = 32 * 1024 * 1024


def copy_package(source, target, expected):
    count = 0
    while chunk := source.read(64 * 1024):
        count += len(chunk)
        if count > expected: raise ValueError('firmware package size cap')
        target.write(chunk)
    if count != expected: raise ValueError('firmware package size mismatch')


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def prepare(output, package_file=None):
    os.umask(0o077)
    output = output.resolve()
    if Path('/var/tmp') not in output.parents and (REPO / 'build').resolve() not in output.parents:
        raise ValueError('fresh /var/tmp or repository build LAB root required')
    output.mkdir(mode=0o700)  # Exclusive: never reuse/clean another job directory.
    lock = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['u_boot_qemu_lab']
    if not lock['lab_only'] or lock['architecture'] != 'all' or not 0 < lock['bytes'] <= MAX_PACKAGE_BYTES:
        raise ValueError('unsupported LAB firmware policy')
    filename = lock['url'].rsplit('/', 1)[1]
    source_path = package_file if package_file is not None else REPO / '.cache/dependencies' / filename
    package = output / 'u-boot-qemu.deb'
    descriptor = os.open(source_path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(descriptor, 'rb') as source, package.open('xb') as target:
        stamp = os.fstat(source.fileno())
        if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or stamp.st_size != lock['bytes']:
            raise ValueError('invalid input firmware package')
        copy_package(source, target, lock['bytes'])
    # Extract only our private immutable snapshot, not a shared mutable cache.
    if sha(package) != lock['sha256']: raise ValueError('firmware package checksum mismatch')
    for field, expected in [('Version', lock['version']), ('Architecture', lock['architecture'])]:
        actual = subprocess.check_output(['dpkg-deb', '-f', str(package), field], text=True, timeout=10).strip()
        if actual != expected: raise ValueError('firmware control mismatch: ' + field)
    extracted = output / 'package'; extracted.mkdir(mode=0o700)
    with (output / 'extract.log').open('xb') as log:
        subprocess.run(['dpkg-deb', '-x', str(package), str(extracted)], stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)
    firmware = extracted / lock['payload']
    stamp = firmware.lstat()
    if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or not 64 * 1024 <= stamp.st_size <= 8 * 1024 * 1024:
        raise ValueError('invalid qemu_arm64 firmware payload')
    if stamp.st_size != lock['firmware_bytes'] or sha(firmware) != lock['firmware_sha256']:
        raise ValueError('firmware payload checksum/size mismatch')
    report = {'format': 'sbk.edge.qemu-uboot-lab', 'format_version': 1, 'source': lock,
        'package_sha256': sha(package), 'firmware': str(firmware), 'firmware_bytes': stamp.st_size,
        'firmware_sha256': sha(firmware), 'lab_only': True, 'boot_verified': False,
        'install_authority': False, 'real_ab_verified': False}
    (output / 'uboot.json').write_text(json.dumps(report, indent=2) + '\n')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--package-file', type=Path, help='locked local .deb; default is a read-only repository cache entry')
    arguments = parser.parse_args()
    print(json.dumps(prepare(arguments.output, arguments.package_file)))
