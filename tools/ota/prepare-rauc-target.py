#!/usr/bin/env python3
"""Build the locked ARM64 RAUC service in a fresh LAB sysroot; never install on host."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tarfile
import time

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    with path.open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def copy_input(source, destination, maximum, checksum):
    descriptor = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(descriptor, 'rb') as stream, destination.open('xb') as target:
        stamp = os.fstat(stream.fileno())
        if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or not 0 < stamp.st_size <= maximum: raise ValueError('input shape')
        size = 0
        while block := stream.read(64 * 1024):
            size += len(block)
            if size > maximum: raise ValueError('input size')
            target.write(block)
    if sha(destination) != checksum: raise ValueError('input checksum')


def prepare(args):
    os.umask(0o077); output = args.output.resolve()
    if Path('/var/tmp') not in output.parents and (REPO / 'build').resolve() not in output.parents: raise ValueError('fresh isolated LAB output')
    output.mkdir(mode=0o700)
    deps = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']
    policy = deps['rauc_qemu_service']; source_pin = deps[policy['source_dependency']]
    if policy['role'] != 'readonly-service' or not policy['lab_only'] or policy['abi'] != 'aarch64-linux-gnu': raise ValueError('target policy')
    manifest_file = REPO / policy['dependencies_manifest']
    if sha(manifest_file) != policy['dependencies_sha256']: raise ValueError('target dependency manifest')
    manifest = json.loads(manifest_file.read_text())
    if manifest['architecture'] != 'arm64' or not 0 < len(manifest['packages']) <= 64: raise ValueError('target packages')
    host_file = args.host_tool_json.resolve(strict=True); host = json.loads(host_file.read_text())
    if host['source'] != source_pin or sha(Path(host['tool'])) != host['tool_sha256']: raise ValueError('host tool source provenance')
    host_prefix = host_file.parent; base = args.base_sysroot.resolve(strict=True)
    if not (base / 'usr/aarch64-linux-gnu').is_dir(): raise ValueError('base ARM64 sysroot')
    if not re.fullmatch(r'/[A-Za-z0-9_./+\-]+-', args.cross_prefix): raise ValueError('cross prefix')
    compiler = Path(args.cross_prefix + 'gcc'); environment = dict(os.environ)
    environment.update(host['environment']); environment['LC_ALL'] = 'C'
    environment['LD_LIBRARY_PATH'] = str(host_prefix / 'deps/usr/lib/x86_64-linux-gnu') + ':' + str(compiler.parent.parent / 'lib/x86_64-linux-gnu')
    if subprocess.check_output([compiler, '-dumpmachine'], env=environment, timeout=10, text=True).strip() != policy['abi']: raise ValueError('compiler ABI')
    sysroot = output / 'sysroot'; shutil.copytree(base, sysroot, symlinks=True)
    inputs, sources = output / 'inputs', output / 'sources'; inputs.mkdir(); sources.mkdir()
    def run(name, argv, timeout=180):
        began = time.monotonic()
        with (output / (name + '.log')).open('xb') as stream:
            result = subprocess.run(list(map(str, argv)), env=environment, stdout=stream, stderr=subprocess.STDOUT, timeout=timeout)
        value = {'argv': list(map(str, argv)), 'code': result.returncode, 'elapsed_seconds': time.monotonic() - began}
        (output / (name + '.status.json')).write_text(json.dumps(value, indent=2) + '\n')
        print(json.dumps({'step': name, **value}), flush=True)
        if result.returncode: raise ValueError('target step failed: ' + name)
    packages = []
    for item in manifest['packages']:
        filename = item['filename']
        if Path(filename).name != filename or item['architecture'] != 'arm64': raise ValueError('package identity')
        target = inputs / filename
        copy_input(args.packages / filename, target, item['bytes'], item['sha256'])
        actual = subprocess.check_output(['dpkg-deb', '-f', str(target), 'Package', 'Version', 'Architecture'], text=True, timeout=10)
        fields = dict(line.split(': ', 1) for line in actual.splitlines())
        if fields != {'Package': item['name'], 'Version': item['version'], 'Architecture': 'arm64'}: raise ValueError('package metadata differs')
        run('extract-' + item['name'], ['dpkg-deb', '-x', target, sysroot], 30)
        packages.append(item)
    archive = inputs / 'rauc.tar.gz'; copy_input(Path(host['source_archive']), archive, 32 * 1024 * 1024, source_pin['sha256'])
    with tarfile.open(archive) as source:
        members = source.getmembers()
        if len(members) > 5000 or sum(member.size for member in members) > 64 * 1024 * 1024: raise ValueError('source archive bounds')
        source.extractall(sources, members=members, filter='data')
    source = sources / ('rauc-' + source_pin['commit']); build = output / 'build'
    if not source.is_dir(): raise ValueError('RAUC source root')
    wrappers = {}
    for kind, root in [('host', host_prefix / 'deps'), ('target', sysroot)]:
        directories = [root / 'usr/lib' / ('x86_64-linux-gnu' if kind == 'host' else 'aarch64-linux-gnu') / 'pkgconfig', root / 'usr/lib/pkgconfig', root / 'usr/share/pkgconfig']
        wrapper = output / (kind + '-pkg-config')
        values = {'PKG_CONFIG_SYSROOT_DIR': str(root), 'PKG_CONFIG_PATH': '', 'PKG_CONFIG_LIBDIR': ':'.join(map(str, directories))}
        wrapper.write_text('#!/usr/bin/python3\nimport os,sys\ne=dict(os.environ)\ne.update(' + repr(values) + ')\nos.execve("/usr/bin/pkg-config",["/usr/bin/pkg-config",*sys.argv[1:]],e)\n')
        wrapper.chmod(0o700); wrappers[kind] = wrapper
    emulator = base / 'usr/bin/qemu-aarch64'
    target_libraries = str(sysroot / 'usr/lib/aarch64-linux-gnu') + ':' + str(sysroot / 'usr/aarch64-linux-gnu/lib')
    wrapper = [str(emulator), '-L', str(sysroot), '-E', 'LD_LIBRARY_PATH=' + target_libraries]
    cross = output / 'cross.ini'
    cross.write_text('[binaries]\nc = ' + repr([str(compiler), '--sysroot=' + str(sysroot), '-L' + str(sysroot / 'usr/aarch64-linux-gnu/lib'),
        '-Wl,-rpath-link,' + str(sysroot / 'usr/lib/aarch64-linux-gnu')]) + '\nar = ' + repr(args.cross_prefix + 'ar') +
        '\nstrip = ' + repr(args.cross_prefix + 'strip') + '\npkg-config = ' + repr(str(wrappers['target'])) + '\nexe_wrapper = ' + repr(wrapper) +
        '\n[properties]\nneeds_exe_wrapper = true\nsys_root = ' + repr(str(sysroot)) +
        '\n[host_machine]\nsystem = \'linux\'\ncpu_family = \'aarch64\'\ncpu = \'cortex-a53\'\nendian = \'little\'\n')
    native = output / 'native.ini'; native.write_text('[binaries]\npkg-config = ' + repr(str(wrappers['host'])) + '\n')
    meson = host_prefix / 'deps/usr/bin/meson'
    features = ['-D' + key + '=' + (str(value).lower() if isinstance(value, bool) else value) for key, value in policy['features'].items()]
    run('configure', [meson, 'setup', build, source, '--cross-file', cross, '--native-file', native, '--prefix=/usr', '--buildtype=release', '--wrap-mode=nodownload',
        '-Dtests=false', '-Dhtmldocs=false', '-Dmanpages=false', '-Dsystemdunitdir=/usr/lib/systemd/system', '-Dsystemdcatalogdir=/usr/lib/systemd/catalog',
        '-Ddbuspolicydir=/etc/dbus-1/system.d', '-Ddbussystemservicedir=/usr/share/dbus-1/system-services', '-Ddbusinterfacesdir=/usr/share/dbus-1/interfaces', *features])
    run('build', ['ninja', '-C', build, '-j2'], 600)
    tool = build / 'rauc'; run('version', [*wrapper, str(tool), '--version'], 20)
    if not (output / 'version.log').read_text().startswith('rauc ' + source_pin['version']): raise ValueError('RAUC target version')
    dbus = sysroot / 'usr/bin/dbus-daemon'
    for path in [tool, dbus]:
        with path.open('rb') as stream: header = stream.read(20)
        if header[:6] != b'\x7fELF\x02\x01' or header[18:20] != b'\xb7\x00': raise ValueError('target executable ABI')
    report = {'format': 'sbk.edge.rauc-target-lab', 'format_version': 1, 'source': source_pin, 'target_policy': policy,
        'tool': str(tool), 'tool_sha256': sha(tool), 'dbus_daemon': str(dbus), 'dbus_sha256': sha(dbus),
        'sysroot': str(sysroot), 'base_sysroot': str(base), 'compiler_sha256': sha(compiler.resolve()),
        'dependencies_sha256': sha(manifest_file), 'packages': packages, 'cross_file_sha256': sha(cross),
        'target_version_run': True, 'guest_service_verified': False, 'effect_grant_verified': False, 'install_authority': False}
    (output / 'rauc-target.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({'tool': str(tool), 'tool_sha256': report['tool_sha256'], 'target_metadata': str(output / 'rauc-target.json')}), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host-tool-json', required=True, type=Path)
    parser.add_argument('--base-sysroot', required=True, type=Path)
    parser.add_argument('--cross-prefix', required=True)
    parser.add_argument('--packages', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    prepare(parser.parse_args())
