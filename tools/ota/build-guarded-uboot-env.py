#!/usr/bin/env python3
"""Build a QEMU-only guarded fw_env clone; never execute the tool on the host."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    with Path(path).open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def build(args):
    os.umask(0o077)
    metadata = json.loads(args.uboot_json.read_text())
    locked = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['u_boot_source_lab']
    original = Path(metadata['config']).resolve(strict=True).parent
    source = original.parent / 'sources' / ('u-boot-' + locked['version'].split('-')[0])
    if (metadata['format'] != 'sbk.edge.qemu-uboot-lab' or metadata['format_version'] != 2 or metadata['source'] != locked
            or metadata['lab_only'] is not True or Path('/var/tmp') not in original.parents
            or sha(Path(metadata['firmware'])) != metadata['firmware_sha256'] or sha(original / '.config') != metadata['config_sha256']):
        raise ValueError('verified isolated U-Boot LAB source/config required')
    sysroot = args.sysroot.resolve(strict=True)
    if not re.fullmatch(r'/[A-Za-z0-9_./+\-]+-', args.cross_prefix): raise ValueError('cross prefix')
    compiler = Path(args.cross_prefix + 'gcc'); compiler.resolve(strict=True)
    output = args.output.resolve()
    if Path('/var/tmp') not in output.parents: raise ValueError('fresh /var/tmp workspace required')
    output.mkdir(mode=0o700)
    host_tools = output / 'host-tools'; host_tools.mkdir(mode=0o700)
    for item in locked['archives'] + locked['host_tools']:
        package = original.parent / 'inputs' / item['name']
        if sha(package) != item['sha256']: raise ValueError('locked source/host tool archive changed')
        if item in locked['host_tools']:
            subprocess.run(['dpkg-deb', '-x', str(package), str(host_tools)], check=True, timeout=30, stdout=subprocess.DEVNULL)
    baseline = {str(path): sha(path) for path in sorted((source / 'tools/env').glob('*')) if path.is_file()}
    # Full independent copies: no hard links and no mutation of the firmware recipe.
    copied = output / 'source'; generated = output / 'build'
    shutil.copytree(source, copied, symlinks=True); shutil.copytree(original, generated, symlinks=True)
    files = ['tools/ota/fw-env-lab-guard.c', 'tools/ota/boot-effect-lab-wire.h', 'packaging/ota/qemu-fw-env-guard.patch',
        'tools/ota/boot-commit-lab-wire.h']
    inputs = [{'path': name, 'sha256': sha(REPO / name)} for name in files]
    shutil.copyfile(REPO / files[0], copied / 'tools/env/sbk_boot_guard.c')
    shutil.copyfile(REPO / files[1], copied / 'tools/env/boot-effect-lab-wire.h')
    shutil.copyfile(REPO / files[3], copied / 'tools/env/boot-commit-lab-wire.h')
    patch = output / 'guard.patch'; shutil.copyfile(REPO / files[2], patch)
    with (output / 'patch.log').open('xb') as log:
        subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i', str(patch)], cwd=copied, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=20)
    makefile = copied / 'tools/env/Makefile'; text = makefile.read_text()
    anchor = 'fw_printenv-objs := fw_env_main.o $(lib-y)'
    if text.count(anchor) != 1: raise ValueError('envtools makefile source anchor')
    makefile.write_text(text.replace(anchor, 'lib-y += sbk_boot_guard.o\nHOSTLDLIBS_fw_printenv += -lcrypto\n' + anchor))
    environment = dict(os.environ, LC_ALL='C', LD_LIBRARY_PATH=str(compiler.parent.parent / 'lib/x86_64-linux-gnu'),
        SOURCE_DATE_EPOCH='1760000000', KBUILD_BUILD_USER='sbk-lab', KBUILD_BUILD_HOST='qemu-lab',
        PATH=str(host_tools / 'usr/bin') + ':' + os.environ['PATH'], BISON_PKGDATADIR=str(host_tools / 'usr/share/bison'))
    if subprocess.check_output([compiler, '-dumpmachine'], env=environment, timeout=10, text=True).strip() != 'aarch64-linux-gnu': raise ValueError('compiler ABI')
    argv = ['make', '-C', str(copied), 'O=' + str(generated), 'CROSS_COMPILE=' + args.cross_prefix,
        'CC=' + str(compiler) + ' --sysroot=' + str(sysroot) + ' -L' + str(sysroot / 'usr/aarch64-linux-gnu/lib'), '-j2', 'envtools']
    started = time.monotonic()
    with (output / 'build.log').open('xb') as log:
        process = subprocess.run(argv, env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=240)
    status = {'argv': argv, 'returncode': process.returncode, 'elapsed_seconds': time.monotonic() - started}
    (output / 'build.status.json').write_text(json.dumps(status, indent=2) + '\n')
    if process.returncode: raise ValueError('guarded env build failed; inspect ' + str(output / 'build.log'))
    tool = output / 'fw-env-guarded'; shutil.copyfile(generated / 'tools/env/fw_printenv', tool); tool.chmod(0o755)
    with tool.open('rb') as source_file: header = source_file.read(20)
    if header[:6] != b'\x7fELF\x02\x01' or header[18:20] != b'\xb7\x00': raise ValueError('ELF AArch64 required')
    if any(sha(Path(path)) != digest for path, digest in baseline.items()): raise ValueError('baseline env source changed')
    if sha(Path(metadata['firmware'])) != metadata['firmware_sha256'] or sha(original / '.config') != metadata['config_sha256']: raise ValueError('firmware/config changed')
    if sha(generated / '.config') != metadata['config_sha256']: raise ValueError('guard tool changed cloned layout config')
    if any(sha(REPO / item['path']) != item['sha256'] for item in inputs): raise ValueError('guard inputs changed')
    report = {'format': 'sbk.edge.qemu-guarded-env-lab', 'format_version': 2, 'commit_barrier_version': 1, 'lab_only': True, 'source': locked,
        'inputs': inputs, 'firmware_sha256': metadata['firmware_sha256'], 'config_sha256': metadata['config_sha256'],
        'tool': str(tool), 'tool_sha256': sha(tool), 'tool_bytes': tool.stat().st_size, 'sysroot': str(sysroot),
        'compiler_sha256': sha(compiler.resolve()), 'build': status, 'install_authority': False, 'production_grant_verified': False}
    (output / 'guarded-env.json').write_text(json.dumps(report, indent=2) + '\n')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--uboot-json', required=True, type=Path)
    parser.add_argument('--sysroot', required=True, type=Path)
    parser.add_argument('--cross-prefix', required=True)
    parser.add_argument('--output', required=True, type=Path)
    print(json.dumps(build(parser.parse_args())))
