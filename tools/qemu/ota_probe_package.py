"""Stage the ARM64 read-only boot-source LAB probe and its measured ELF closure."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import stat


def sha(path):
    with path.open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def arm64(path):
    if not path.is_file() or not 20 <= path.stat().st_size <= 32 * 1024 * 1024: return False
    with path.open('rb') as source: header = source.read(20)
    return header[:6] == b'\x7fELF\x02\x01' and header[18:20] == b'\xb7\x00'


def system_directories(stage):
    for name in ['bin', 'etc', 'dev', 'proc', 'sys', 'run', 'tmp']:
        path = stage / name; path.mkdir(mode=0o755, exist_ok=True); path.chmod(0o755)


def stage_executable(stage, executable, sysroot, name, additional_libraries=None, *, destination=None,
                     interpreter_required=True, library_limit=32):
    if not re.fullmatch(r'[A-Za-z0-9_-]{1,64}', name): raise ValueError('LAB executable name')
    if type(library_limit) is not int or not 1 <= library_limit <= 40:
        raise ValueError('bounded ARM64 ELF closure limit required')
    executable, sysroot = executable.resolve(strict=True), sysroot.resolve(strict=True)
    readelf = shutil.which('readelf')
    if not readelf or not arm64(executable) or not sysroot.is_dir(): raise ValueError('ARM64 probe/sysroot/readelf required')
    directories = [sysroot / name for name in ['usr/lib/aarch64-linux-gnu', 'lib/aarch64-linux-gnu', 'usr/aarch64-linux-gnu/lib', 'usr/lib', 'lib']]
    def library(name):
        if not re.fullmatch(r'[A-Za-z0-9_.+\-]+', name): raise ValueError('ELF dependency name')
        for directory in directories:
            path = (directory / name).resolve()
            if sysroot in path.parents and arm64(path): return path
        if additional_libraries and name in additional_libraries:
            path = Path(additional_libraries[name]).resolve(strict=True)
            if arm64(path): return path
        raise ValueError('missing ARM64 ELF dependency ' + name)
    interpreter = subprocess.check_output([readelf, '-l', str(executable)], timeout=10, text=True)
    if interpreter_required and '[Requesting program interpreter: /lib/ld-linux-aarch64.so.1]' not in interpreter: raise ValueError('probe interpreter ABI')
    closure = {'ld-linux-aarch64.so.1': library('ld-linux-aarch64.so.1')}; queue = [executable, *closure.values()]; visited = set()
    while queue:
        path = queue.pop()
        if path in visited: continue
        visited.add(path)
        dynamic = subprocess.check_output([readelf, '-d', str(path)], timeout=10, text=True)
        if len(dynamic) > 128 * 1024: raise ValueError('ELF dynamic metadata size')
        for required in re.findall(r'\(NEEDED\).*Shared library: \[([^\]]+)\]', dynamic):
            if required in closure: continue
            if len(closure) >= library_limit: raise ValueError('ELF closure bounds')
            closure[required] = library(required); queue.append(closure[required])
    (stage / 'lib').mkdir(mode=0o755, exist_ok=True)
    (stage / 'lib').chmod(0o755)
    relative = Path('bin') / name if destination is None else Path(destination)
    if relative.is_absolute() or '..' in relative.parts or not relative.parts or relative.parts[0] not in ('bin', 'usr'): raise ValueError('ELF destination boundary')
    target = stage / relative
    target.parent.mkdir(mode=0o755, parents=True, exist_ok=True)
    targets = [(executable, target)]
    targets += [(source, stage / 'lib' / name) for name, source in sorted(closure.items())]
    records = []
    for source, destination in targets:
        checksum = sha(source)
        if destination.exists():
            if not destination.is_file() or sha(destination) != checksum: raise ValueError('conflicting ELF in shared stage')
        else:
            shutil.copyfile(source, destination); destination.chmod(0o755)
        if sha(destination) != checksum: raise ValueError('ELF changed during staging')
        records.append({'source': str(source), 'destination': str(destination.relative_to(stage)), 'sha256': checksum, 'bytes': source.stat().st_size})
    return {'files': records, 'readelf_sha256': sha(Path(readelf).resolve())}


def stage_probe(stage, executable, sysroot):
    packaged = stage_executable(stage, executable, sysroot, 'boot-source-probe')
    profile_file = Path(__file__).resolve().parents[2] / 'packaging/ota/qemu-nor-boot-source-v2.json'
    profile = json.loads(profile_file.read_text())
    configuration = stage / 'etc/sbk-boot-source.json'; shutil.copyfile(profile_file, configuration); configuration.chmod(0o444)
    return {**packaged, 'profile': profile, 'profile_sha256': sha(configuration), 'install_authority': False}


def stage_env_tools(stage, metadata_file, sysroot, firmware_sha256):
    metadata = json.loads(metadata_file.read_text())
    dependencies = json.loads((Path(__file__).resolve().parents[2] / 'dependencies.lock.json').read_text())['dependencies']
    tool = Path(metadata['tool'])
    if (metadata.get('format') != 'sbk.edge.qemu-uboot-env-lab' or metadata.get('format_version') != 1
            or metadata.get('lab_only') is not True or metadata['source'] != dependencies['u_boot_source_lab']
            or metadata['firmware_sha256'] != firmware_sha256 or Path(metadata['sysroot']).resolve() != sysroot.resolve()
            or sha(tool) != metadata['tool_sha256'] or tool.stat().st_size != metadata['tool_bytes']):
        raise ValueError('fw_env source/firmware/ABI provenance')
    packaged = stage_executable(stage, tool, sysroot, 'fw_printenv')
    (stage / 'bin/fw_setenv').symlink_to('fw_printenv')
    config = stage / 'etc/fw_env.config'; config.write_text('/dev/mtd0 0x4000000 0x4000 0x40000\n'); config.chmod(0o444)
    (stage / 'etc/sbk-env-tools-required').write_text('lab-marker-only\n')
    return {**packaged, 'tool_sha256': metadata['tool_sha256'], 'profile_sha256': sha(config), 'effect_grant_verified': False, 'install_authority': False}


def stage_rauc(stage, metadata_file, sysroot, handler, launcher, keyring, machine_id):
    metadata = json.loads(metadata_file.read_text())
    repo = Path(__file__).resolve().parents[2]
    locked = json.loads((repo / 'dependencies.lock.json').read_text())['dependencies']
    policy = locked['rauc_qemu_service']
    if (metadata['format'] not in ('sbk.edge.rauc-target-lab', 'sbk.edge.rauc-target-offline') or metadata['format_version'] != 1
            or metadata['source'] != locked[policy['source_dependency']] or metadata['target_policy'] != policy
            or Path(metadata['sysroot']).resolve() != sysroot.resolve()
            or metadata['tool_sha256'] != sha(Path(metadata['tool'])) or metadata['dbus_sha256'] != sha(Path(metadata['dbus_daemon']))
            or metadata['dependencies_sha256'] != sha(repo / policy['dependencies_manifest'])
            or not re.fullmatch(r'[0-9a-f]{32}', machine_id)):
        raise ValueError('RAUC target LAB provenance')
    records = []
    for executable, name in [(Path(metadata['tool']), 'rauc'), (Path(metadata['dbus_daemon']), 'dbus-daemon'),
            (handler, 'boot-handler-lab'), (launcher, 'rauc-process-lab')]:
        records += stage_executable(stage, executable, sysroot, name)['files']
    descriptor = os.open(keyring, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
    with os.fdopen(descriptor, 'rb') as source:
        stamp = os.fstat(source.fileno())
        if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or not 0 < stamp.st_size <= 65536: raise ValueError('LAB CA file')
        public = source.read(65537)
    if len(public) != stamp.st_size or b'PRIVATE KEY' in public or b'-----BEGIN CERTIFICATE-----' not in public: raise ValueError('public LAB CA required')
    (stage / 'etc/rauc').mkdir(mode=0o755)
    (stage / 'etc/rauc').chmod(0o755)
    ca = stage / 'etc/rauc/lab-ca.pem'; ca.write_bytes(public); ca.chmod(0o600)
    templates = [('qemu-rauc-system.conf', 'etc/rauc/system.conf', 0o444), ('qemu-rauc-dbus.conf', 'etc/rauc-lab-dbus.conf', 0o444),
        ('qemu-rauc-boot-backend.sh', 'bin/sbk-rauc-boot-backend', 0o755)]
    files = []
    for source_name, target_name, mode in templates:
        source = repo / 'packaging/ota' / source_name; target = stage / target_name
        target.write_text(source.read_text(), newline='\n'); target.chmod(mode); files.append({'path': target_name, 'sha256': sha(target)})
    guest = stage / 'bin/rauc-readonly-lab.sh'
    guest.write_text((repo / 'tests/qemu/rauc-readonly-lab.sh').read_text(), newline='\n'); guest.chmod(0o755)
    files.append({'path': 'bin/rauc-readonly-lab.sh', 'sha256': sha(guest)})
    (stage / 'etc/sbk-rauc-readonly').write_text('readonly-rauc-v1\n'); (stage / 'etc/sbk-rauc-readonly').chmod(0o444)
    (stage / 'etc/machine-id').write_text(machine_id + '\n'); (stage / 'etc/machine-id').chmod(0o444)
    (stage / 'etc/passwd').write_text('root:x:0:0:root:/root:/bin/sh\nnobody:x:65534:65534:locked:/:/bin/false\n')
    (stage / 'etc/group').write_text('root:x:0:\nnogroup:x:65534:\n')
    (stage / 'etc/passwd').chmod(0o644); (stage / 'etc/group').chmod(0o644)
    return {'files': records, 'configs': files, 'keyring_sha256': sha(ca), 'machine_id': machine_id,
        'tool_sha256': metadata['tool_sha256'], 'install_authority': False}


def stage_guard(stage, metadata_file, sysroot, coordinator, firmware_sha256, rauc_effect=None, rauc_client=None, rauc_guard_launcher=None):
    repo = Path(__file__).resolve().parents[2]
    metadata = json.loads(metadata_file.read_text())
    locked = json.loads((repo / 'dependencies.lock.json').read_text())['dependencies']['u_boot_source_lab']
    if (metadata['format'] != 'sbk.edge.qemu-guarded-env-lab' or metadata['format_version'] != 2 or metadata.get('commit_barrier_version') != 1 or metadata['lab_only'] is not True
            or metadata['source'] != locked or metadata['firmware_sha256'] != firmware_sha256
            or Path(metadata['sysroot']).resolve() != sysroot.resolve() or sha(Path(metadata['tool'])) != metadata['tool_sha256']
            or metadata['install_authority'] is not False or metadata['production_grant_verified'] is not False):
        raise ValueError('guarded env LAB provenance')
    expected = ['tools/ota/fw-env-lab-guard.c', 'tools/ota/boot-effect-lab-wire.h', 'packaging/ota/qemu-fw-env-guard.patch',
        'tools/ota/boot-commit-lab-wire.h']
    if metadata['inputs'] != [{'path': path, 'sha256': sha(repo / path)} for path in expected]: raise ValueError('guard hook/source pin')
    files = stage_executable(stage, Path(metadata['tool']), sysroot, 'fw-env-guarded')['files']
    files += stage_executable(stage, coordinator, sysroot, 'boot-effect-lab')['files']
    marker = stage / 'etc/sbk-nor-guard-lab'; marker.write_text('nor-guard-v1\n'); marker.chmod(0o444)
    (stage / 'state').mkdir(mode=0o700)
    if rauc_effect is not None:
        for executable, name in [(rauc_effect, 'rauc-effect-lab'), (rauc_client, 'rauc-boot-client-lab'), (rauc_guard_launcher, 'rauc-guard-process-lab')]:
            files += stage_executable(stage, executable, sysroot, name)['files']
        (stage / 'etc/sbk-rauc-guard-required').write_text('per-operation-rauc-v1\n')
        public = (stage / 'etc/rauc/lab-ca.pem').read_bytes(); ca = stage / 'etc/rauc-guard-lab-ca.pem'; ca.write_bytes(public); ca.chmod(0o444)
        with (stage / 'etc/passwd').open('a') as accounts, (stage / 'etc/group').open('a') as groups:
            for uid in range(21100, 21116):
                accounts.write(f'rauc{uid}:x:{uid}:{uid}:locked:/:/bin/false\n'); groups.write(f'rauc{uid}:x:{uid}:\n')
    return {'files': files, 'tool_sha256': metadata['tool_sha256'], 'inputs': metadata['inputs'], 'rauc_effect': rauc_effect is not None, 'install_authority': False}
