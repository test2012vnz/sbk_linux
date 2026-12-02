#!/usr/bin/env python3
"""Build LAB ARM64 fw_env tools from the already verified QEMU firmware workspace."""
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
    with path.open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def build(args):
    os.umask(0o077)
    metadata_file = args.uboot_json.resolve(strict=True)
    metadata = json.loads(metadata_file.read_text())
    locked = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['u_boot_source_lab']
    if metadata['format'] != 'sbk.edge.qemu-uboot-lab' or metadata['format_version'] != 2 or metadata['source'] != locked or metadata['lab_only'] is not True:
        raise ValueError('verified source-built LAB firmware required')
    config = Path(metadata['config']).resolve(strict=True); build_root = config.parent; workspace = build_root.parent
    if Path('/var/tmp') not in workspace.parents or build_root.name != 'build' or config.name != '.config': raise ValueError('isolated firmware workspace')
    firmware = Path(metadata['firmware']).resolve(strict=True)
    if firmware.parent != build_root or sha(firmware) != metadata['firmware_sha256'] or sha(config) != metadata['config_sha256']:
        raise ValueError('firmware/config changed')
    expected = {'CONFIG_SYS_FLASH_USE_BUFFER_WRITE': ['y', 'n'], 'CONFIG_ENV_SIZE': ['0x40000', '0x4000']}
    if metadata['config_changes'] != expected or metadata['local_patches'] != locked['lab_patches'] or len(metadata['patches']) != 49:
        raise ValueError('firmware recipe mismatch')
    for item in locked['archives'] + locked['host_tools']:
        if sha(workspace / 'inputs' / item['name']) != item['sha256']: raise ValueError('firmware source/tool input changed')
    for index, item in enumerate(locked['lab_patches']):
        if sha(workspace / 'inputs' / f'lab-{index}.patch') != item['sha256']: raise ValueError('LAB patch changed')
    source = workspace / 'sources' / ('u-boot-' + locked['version'].split('-')[0])
    for item in metadata['patches']:
        if sha(source / 'debian/patches' / item['name']) != item['sha256']: raise ValueError('distro patch changed')
    sysroot = args.sysroot.resolve(strict=True)
    if not sysroot.is_dir() or not re.fullmatch(r'/[A-Za-z0-9_./+\-]+-', args.cross_prefix): raise ValueError('compiler/sysroot')
    compiler = Path(args.cross_prefix + 'gcc')
    environment = dict(os.environ, LC_ALL='C', SOURCE_DATE_EPOCH='1760000000', KBUILD_BUILD_USER='sbk-lab', KBUILD_BUILD_HOST='qemu-lab',
        LD_LIBRARY_PATH=str(compiler.parent.parent / 'lib/x86_64-linux-gnu'))
    if subprocess.check_output([compiler, '-dumpmachine'], env=environment, timeout=10, text=True).strip() != 'aarch64-linux-gnu':
        raise ValueError('compiler ABI')
    output = args.output.resolve()
    if Path('/var/tmp') not in output.parents and (REPO / 'build').resolve() not in output.parents: raise ValueError('fresh isolated output')
    output.mkdir(mode=0o700)
    inputs = [{'path': str(path), 'sha256': sha(path)} for path in sorted((source / 'tools/env').iterdir()) if path.is_file() and (path.suffix in ('.c', '.h') or path.name == 'Makefile')]
    (output / 'source-inputs.json').write_text(json.dumps(inputs, indent=2) + '\n')
    argv = ['make', '-C', str(source), 'O=' + str(build_root), 'CROSS_COMPILE=' + args.cross_prefix,
        'CC=' + str(compiler) + ' --sysroot=' + str(sysroot) + ' -L' + str(sysroot / 'usr/aarch64-linux-gnu/lib'), '-j2', 'envtools']
    started = time.monotonic()
    with (output / 'build.log').open('xb') as log:
        process = subprocess.run(argv, env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    status = {'argv': argv, 'code': process.returncode, 'elapsed_seconds': time.monotonic() - started}
    (output / 'build.status.json').write_text(json.dumps(status, indent=2) + '\n')
    if process.returncode: raise ValueError('envtools build failed; inspect ' + str(output / 'build.log'))
    tool = build_root / 'tools/env/fw_printenv'
    with tool.open('rb') as stream: elf = stream.read(20)
    if elf[:6] != b'\x7fELF\x02\x01' or elf[18:20] != b'\xb7\x00': raise ValueError('envtools ELF ABI')
    if sha(firmware) != metadata['firmware_sha256'] or sha(config) != metadata['config_sha256']: raise ValueError('envtools changed firmware/config')
    if any(sha(Path(item['path'])) != item['sha256'] for item in inputs): raise ValueError('envtools source changed during build')
    target = output / 'fw_printenv'; shutil.copyfile(tool, target); target.chmod(0o755)
    (output / 'fw_setenv').symlink_to('fw_printenv')
    report = {'format': 'sbk.edge.qemu-uboot-env-lab', 'format_version': 1, 'lab_only': True, 'source': locked,
        'firmware_metadata_sha256': sha(metadata_file), 'firmware_sha256': metadata['firmware_sha256'], 'config_sha256': metadata['config_sha256'],
        'tool': str(target), 'tool_sha256': sha(target), 'tool_bytes': target.stat().st_size,
        'compiler_sha256': sha(compiler.resolve()), 'sysroot': str(sysroot), 'source_manifest_sha256': sha(output / 'source-inputs.json'),
        'build': status, 'linux_write_verified': False, 'effect_grant_verified': False, 'install_authority': False}
    (output / 'env-tools.json').write_text(json.dumps(report, indent=2) + '\n')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--uboot-json', required=True, type=Path)
    parser.add_argument('--cross-prefix', required=True)
    parser.add_argument('--sysroot', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    print(json.dumps(build(parser.parse_args())))
