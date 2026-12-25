"""File-only QEMU boot lab helpers. Nothing here grants updater installation."""
import gzip
import hashlib
import json
import os
import re
from pathlib import Path
import selectors
import shutil
import signal
import stat
import struct
import subprocess
import time
import zlib
import uuid

REPO = Path(__file__).resolve().parents[2]
MIB = 1024 * 1024
MACS = ('52:54:00:ab:00:01', '52:54:00:ab:00:02')
ENV_BYTES = 16 * 1024
FLASH_BYTES = 64 * MIB
TAIL_OFFSET = 0x8000
TAIL_SENTINEL = b'SBK-LAB-SECTOR-TAIL-V1'


def sha(path):
    with Path(path).open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def uimage_script(text):
    data = text.encode('ascii')
    if not 0 < len(data) <= 16 * 1024: raise ValueError('boot script size')
    payload = struct.pack('!II', len(data), 0) + data
    fields = (0x27051956, 0, 0, len(payload), 0, 0, zlib.crc32(payload), 5, 22, 6, 0, b'sbk-edge LAB boot script')
    header = struct.pack('!7I4B32s', *fields)
    return struct.pack('!7I4B32s', fields[0], zlib.crc32(header), *fields[2:]) + payload


def boot_script(paired_kernel=False, *, transient_scratch=False):
    text = '''setenv sbk_selected
for slot in ${BOOT_ORDER}; do
  if test "${slot}" = "B"; then
    if test ${BOOT_B_LEFT} -gt 0; then
      setexpr BOOT_B_LEFT ${BOOT_B_LEFT} - 1
      setenv sbk_selected B
      setenv sbk_root /dev/vdc
    fi
  fi
  if test "${slot}" = "A"; then
    if test ${BOOT_A_LEFT} -gt 0; then
      setexpr BOOT_A_LEFT ${BOOT_A_LEFT} - 1
      setenv sbk_selected A
      setenv sbk_root /dev/vdb
    fi
  fi
  if test -n "${sbk_selected}"; then
    echo SBK_BOOT_SELECTION slot=${sbk_selected} A=${BOOT_A_LEFT} B=${BOOT_B_LEFT}
    if saveenv; then
      setenv bootargs console=ttyAMA0 root=${sbk_root} rootfstype=ext4 ro rootwait init=/init panic=1 quiet rauc.slot=${sbk_selected}
      if load virtio 0:0 ${kernel_addr_r} /Image; then
        booti ${kernel_addr_r} - ${fdtcontroladdr}
      fi
    fi
    echo SBK_BOOT_FAILED
    exit
  fi
done
echo SBK_NO_BOOTABLE_SLOT
exit
'''
    if paired_kernel:
        text = text.replace('for slot in ${BOOT_ORDER}; do', 'for slot in ${BOOT_ORDER}; do\n  setenv sbk_selected')
        text = text.replace('setenv sbk_root /dev/vdc', 'setenv sbk_root /dev/vdc\n      setenv sbk_kernel_device 2:0')
        text = text.replace('setenv sbk_root /dev/vdb', 'setenv sbk_root /dev/vdb\n      setenv sbk_kernel_device 1:0')
        text = text.replace('if load virtio 0:0 ${kernel_addr_r} /Image; then', 'echo SBK_BOOT_KERNEL slot=${sbk_selected} device=${sbk_kernel_device}\n      if load virtio ${sbk_kernel_device} ${kernel_addr_r} /boot/Image; then')
        text = text.replace('    fi\n    echo SBK_BOOT_FAILED\n    exit\n  fi', '    else\n      echo SBK_BOOT_FAILED\n      exit\n    fi\n    echo SBK_SLOT_BOOT_FAILED slot=${sbk_selected}\n  fi')
    if transient_scratch:
        # Hush local assignments select this boot only. saveenv must persist
        # counters/markers, never a different root/kernel scratch tuple after
        # A/B selection. Keep the legacy script byte-for-byte by default.
        for key, values in {'sbk_selected': ('A', 'B'), 'sbk_root': ('/dev/vdb', '/dev/vdc'),
                            'sbk_kernel_device': ('1:0', '2:0')}.items():
            for value in values:
                text = text.replace('setenv ' + key + ' ' + value, key + '=' + value)
        text = text.replace('setenv sbk_selected', 'sbk_selected=')
        # A saved legacy environment can contain the old scratch names. Hush
        # gives environment variables precedence over same-named locals.
        for key in ('sbk_selected','sbk_root','sbk_kernel_device'):
            text = text.replace(key,key.replace('sbk_','sbk_local_',1))
        text = text.replace('for slot in ', 'for sbk_local_slot in ')
        text = text.replace('${slot}', '${sbk_local_slot}')
        if paired_kernel:
            bootargs_line = next(line for line in text.splitlines() if line.startswith('      setenv bootargs '))
            text = text.replace(bootargs_line + '\n', '')
            # A failed attempt may fall through to another saveenv. Restore
            # bootargs if booti returns, and leave it alone if load fails.
            boot = '        booti ${kernel_addr_r} - ${fdtcontroladdr}'
            text = text.replace(boot, '\n'.join((
                '        sbk_local_saved_bootargs="${bootargs}"',
                '        sbk_local_had_bootargs=',
                '        if env exists bootargs; then sbk_local_had_bootargs=1; fi',
                '  ' + bootargs_line,
                boot,
                '        if test "${sbk_local_had_bootargs}" = "1"; then',
                '          setenv bootargs "${sbk_local_saved_bootargs}"',
                '        else',
                '          setenv bootargs',
                '        fi',
            )))
    return text


def run_logged(path, argv, environment=None, timeout=30):
    with Path(path).open('xb') as log:
        subprocess.run(list(map(str, argv)), env=environment, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=timeout)


def one(paths):
    values = list(paths)
    if len(values) != 1: raise ValueError('one pinned input package required: ' + str(values))
    return values[0]


def image_file(path, size):
    if not 0 < size <= 256 * MIB: raise ValueError('LAB image size cap')
    with path.open('xb') as output: output.truncate(size)


def create_erased_flash(path):
    with path.open('xb') as output:
        erased = b'\xff' * (64 * 1024)
        for _ in range(FLASH_BYTES // len(erased)): output.write(erased)
        output.seek(TAIL_OFFSET); output.write(TAIL_SENTINEL)


def decode_environment(data):
    if len(data) != ENV_BYTES or struct.unpack('<I', data[:4])[0] != zlib.crc32(data[4:]):
        raise ValueError('persisted environment CRC/size')
    end = data.find(b'\0\0', 4)
    if end < 0 or any(data[end + 2:]): raise ValueError('environment terminator/padding')
    entries = data[4:end].split(b'\0')
    if not 0 < len(entries) <= 512: raise ValueError('environment entry bounds')
    values = {}
    for entry in entries:
        key, equal, value = entry.partition(b'=')
        if not equal or len(key) > 64 or len(value) > 4096 or not re.fullmatch(rb'[A-Za-z_][A-Za-z0-9_]*', key):
            raise ValueError('environment entry shape')
        key, value = key.decode('ascii'), value.decode('ascii')
        if key in values: raise ValueError('duplicate environment key')
        values[key] = value
    return values


def verify_environment(path, a_left, expected_marker=None, expected_guard=None):
    descriptor = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(descriptor, 'rb') as source:
        stamp = os.fstat(source.fileno())
        if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or stamp.st_size != FLASH_BYTES:
            raise ValueError('raw flash image shape')
        data = source.read(ENV_BYTES); values = decode_environment(data)
        source.seek(TAIL_OFFSET)
        if source.read(len(TAIL_SENTINEL)) != TAIL_SENTINEL: raise ValueError('sector tail not preserved')
    expected = {'BOOT_ORDER': 'A B' if expected_guard else 'B A', 'BOOT_A_LEFT': str(a_left), 'BOOT_B_LEFT': '0'}
    if expected_marker is not None: expected['SBK_LAB_MARKER'] = expected_marker
    if expected_guard is not None:
        expected.update(SBK_GUARD_OP=expected_guard['operation'], SBK_GUARD_BOOT=expected_guard['origin_boot'])
    if any(values.get(key) != value for key, value in expected.items()): raise ValueError('raw persisted boot counters mismatch')
    return {'crc32': f'{zlib.crc32(data[4:]):08x}', 'order': values['BOOT_ORDER'], 'a_left': a_left, 'b_left': 0, 'sector_tail_preserved': True}


def validate_source_config(metadata, locked):
    config = Path(metadata['config'])
    lines = config.read_text().splitlines()
    if (metadata['build_variant'] != locked['build_variant']
            or metadata['local_patches'] != locked['lab_patches']
            or sha(config) != metadata['config_sha256']
            or metadata['config_changes'] != {'CONFIG_SYS_FLASH_USE_BUFFER_WRITE': ['y', 'n'], 'CONFIG_ENV_SIZE': ['0x40000', '0x4000']}
            or '# CONFIG_SYS_FLASH_USE_BUFFER_WRITE is not set' not in lines
            or 'CONFIG_ENV_SIZE=0x4000' not in lines
            or 'CONFIG_ENV_SECT_SIZE=0x40000' not in lines):
        raise ValueError('source-build LAB configuration mismatch')


def prepare(output, uboot_json, packages, host_debs, kernel_release, mtd_modules_extra=None, boot_source_probe=None, probe_sysroot=None, env_tools_json=None,
        rauc_target_json=None, boot_handler=None, rauc_launcher=None, rauc_keyring=None, guarded_env_json=None, boot_effect_lab=None,
        rauc_effect_lab=None, rauc_boot_client=None, rauc_guard_launcher=None):
    if (boot_source_probe is None) != (probe_sysroot is None) or (boot_source_probe is not None and mtd_modules_extra is None):
        raise ValueError('boot probe requires sysroot and MTD module package')
    if env_tools_json is not None and boot_source_probe is None: raise ValueError('fw_env LAB spike requires native source probe')
    if (guarded_env_json is None) != (boot_effect_lab is None) or (guarded_env_json is not None and env_tools_json is None):
        raise ValueError('guarded env LAB requires coordinator/native probe/envtools')
    effect_args = (rauc_effect_lab, rauc_boot_client, rauc_guard_launcher)
    if any(value is not None for value in effect_args) and (not all(value is not None for value in effect_args) or guarded_env_json is None or rauc_target_json is None):
        raise ValueError('RAUC effect LAB requires all helpers and guarded env/RAUC target')
    rauc_arguments = (rauc_target_json, boot_handler, rauc_launcher, rauc_keyring)
    if any(value is not None for value in rauc_arguments) and (not all(value is not None for value in rauc_arguments) or boot_source_probe is None):
        raise ValueError('RAUC readonly LAB requires target/handler/launcher/public CA and native probe')
    output = output.resolve()
    if Path('/var/tmp') not in output.parents and (REPO / 'build').resolve() not in output.parents:
        raise ValueError('fresh isolated LAB output required')
    output.mkdir(mode=0o700)
    metadata = json.loads(uboot_json.read_text())
    dependencies = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']
    version = metadata.get('format_version')
    locked = dependencies['u_boot_qemu_lab'] if version == 1 else dependencies['u_boot_source_lab']
    firmware = Path(metadata['firmware'])
    stamp = firmware.lstat()
    if metadata.get('format') != 'sbk.edge.qemu-uboot-lab' or version not in (1, 2) or metadata.get('lab_only') is not True or metadata['source'] != locked or not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or not 65536 <= stamp.st_size <= 8 * MIB:
        raise ValueError('pinned U-Boot firmware mismatch')
    expected_size = locked['firmware_bytes'] if version == 1 else metadata['firmware_bytes']
    expected_hash = locked['firmware_sha256'] if version == 1 else metadata['firmware_sha256']
    if stamp.st_size != expected_size or sha(firmware) != expected_hash: raise ValueError('prepared firmware digest')
    if version == 2:
        validate_source_config(metadata, locked)
    if '/' in kernel_release or not kernel_release or len(kernel_release) > 64: raise ValueError('kernel release')
    packages, host_debs = packages.resolve(), host_debs.resolve()
    kernel_deb = one((packages / 'debs').glob('linux-image-' + kernel_release + '_*_arm64.deb'))
    busybox_deb = one((packages / 'debs').glob('busybox-static_*_arm64.deb'))
    host_inputs = sorted(set(host_debs.glob('*.deb')) | set((packages / 'debs').glob('qemu-system-arm_*_amd64.deb')))
    if mtd_modules_extra is not None:
        host_inputs = sorted(set(host_inputs) | {one((packages / 'debs').glob('zstd_*_amd64.deb'))})
    if not host_inputs or len(host_inputs) > 128: raise ValueError('QEMU package set')
    inputs = [kernel_deb, busybox_deb, *host_inputs]
    records = [{'path': str(path.resolve()), 'bytes': path.stat().st_size, 'sha256': sha(path)} for path in inputs]
    kernel, userspace, host = (output / name for name in ['kernel', 'userspace', 'host'])
    for root in [kernel, userspace, host]: root.mkdir(mode=0o700)
    run_logged(output / 'extract-kernel.log', ['dpkg-deb', '-x', kernel_deb, kernel])
    run_logged(output / 'extract-busybox.log', ['dpkg-deb', '-x', busybox_deb, userspace])
    for number, package in enumerate(host_inputs): run_logged(output / f'extract-host-{number}.log', ['dpkg-deb', '-x', package, host])
    mtd = None
    if mtd_modules_extra is not None:
        from ota_kernel_modules import prepare_mtd
        mtd = prepare_mtd(output, mtd_modules_extra, kernel_release, host)
    packed = kernel / 'boot' / ('vmlinuz-' + kernel_release)
    with packed.open('rb') as source: magic = source.read(2)
    image = output / 'Image'
    reader = gzip.open if magic == b'\x1f\x8b' else open
    with reader(packed, 'rb') as source, image.open('xb') as target:
        count = 0
        while chunk := source.read(64 * 1024):
            count += len(chunk)
            if count > 96 * MIB: raise ValueError('uncompressed kernel image cap')
            target.write(chunk)
    with image.open('rb') as source: header = source.read(64)
    if len(header) != 64 or header[56:60] != b'ARM\x64': raise ValueError('uncompressed ARM64 Image required')
    stages = output / 'stages'; stages.mkdir(mode=0o700)
    boot_stage = stages / 'boot'; boot_stage.mkdir(mode=0o700)
    shutil.copyfile(image, boot_stage / 'Image')
    script = boot_script(); (output / 'boot.cmd').write_text(script); (boot_stage / 'boot.scr').write_bytes(uimage_script(script))
    disks = []; probe = None; env_tools = None; rauc = None; guard = None; machine_id = uuid.uuid4().hex
    for name in ['boot', 'A', 'B']:
        stage = boot_stage if name == 'boot' else stages / name
        if name != 'boot':
            stage.mkdir(mode=0o700)
            from ota_probe_package import system_directories
            system_directories(stage)
            binary = userspace / 'usr/bin/busybox'
            if not binary.exists(): binary = userspace / 'bin/busybox'
            with binary.open('rb') as source: elf = source.read(20)
            if elf[:6] != b'\x7fELF\x02\x01' or elf[18:20] != b'\xb7\x00': raise ValueError('ARM64 static busybox required')
            shutil.copyfile(binary, stage / 'bin/busybox'); (stage / 'bin/busybox').chmod(0o755)
            (stage / 'bin/sh').symlink_to('busybox')
            shutil.copyfile(REPO / 'tests/qemu/uboot-slot-init.sh', stage / 'init'); (stage / 'init').chmod(0o755)
            (stage / 'etc/sbk-slot').write_text(name + '\n')
            if mtd:
                (stage / 'modules').mkdir(mode=0o755)
                for module in mtd['modules']: shutil.copyfile(module['file'], stage / 'modules' / (module['name'] + '.ko'))
                (stage / 'etc/sbk-mtd-required').write_text('\n'.join(module['name'] for module in mtd['modules']) + '\n')
            if boot_source_probe is not None:
                from ota_probe_package import stage_probe
                packaged = stage_probe(stage, boot_source_probe, probe_sysroot)
                if probe is not None and probe != packaged: raise ValueError('probe packages differ between slots')
                probe = packaged
                if env_tools_json is not None:
                    from ota_probe_package import stage_env_tools
                    packaged_env = stage_env_tools(stage, env_tools_json, probe_sysroot, expected_hash)
                    if env_tools is not None and env_tools != packaged_env: raise ValueError('fw_env packages differ between slots')
                    env_tools = packaged_env
                if rauc_target_json is not None:
                    from ota_probe_package import stage_rauc
                    packaged_rauc = stage_rauc(stage, rauc_target_json, probe_sysroot, boot_handler, rauc_launcher, rauc_keyring, machine_id)
                    if rauc is not None and rauc != packaged_rauc: raise ValueError('RAUC packages differ between slots')
                    rauc = packaged_rauc
                if guarded_env_json is not None:
                    from ota_probe_package import stage_guard
                    packaged_guard = stage_guard(stage, guarded_env_json, probe_sysroot, boot_effect_lab, expected_hash, rauc_effect_lab, rauc_boot_client, rauc_guard_launcher)
                    if guard is not None and guard != packaged_guard: raise ValueError('guard packages differ between slots')
                    guard = packaged_guard
        target = output / (name + '.ext4'); image_file(target, (192 if name == 'boot' else 64 if boot_source_probe is not None else 16) * MIB)
        run_logged(output / ('mkfs-' + name + '.log'), ['mke2fs', '-q', '-F', '-t', 'ext4', '-m', '0', '-E',
            'lazy_itable_init=0,lazy_journal_init=0', '-d', stage, target])
        disks.append({'name': name, 'file': str(target), 'serial': 'SBKLAB-' + name, 'initial_sha256': sha(target)})
    if guard is not None:
        journal = output / 'journal.ext4'; image_file(journal, 16 * MIB)
        run_logged(output / 'mkfs-journal.log', ['mke2fs', '-q', '-F', '-t', 'ext4', '-m', '0', '-E', 'lazy_itable_init=0,lazy_journal_init=0', journal])
        disks.append({'name': 'journal', 'file': str(journal), 'serial': 'SBKLAB-journal', 'initial_sha256': sha(journal), 'readonly': False})
    environment_file = output / 'envstore.img'; create_erased_flash(environment_file)
    environment = dict(os.environ)
    environment['LD_LIBRARY_PATH'] = str(host / 'usr/lib/x86_64-linux-gnu') + ':' + str(host / 'lib/x86_64-linux-gnu')
    executable = host / 'usr/bin/qemu-system-aarch64'
    run_logged(output / 'qemu-version.log', [executable, '-version'], environment)
    return {'firmware': str(firmware), 'firmware_sha256': expected_hash, 'firmware_profile': locked.get('build_variant', 'stock-ubuntu'), 'qemu': str(executable),
        'environment': environment, 'envstore': str(environment_file), 'disks': disks, 'inputs': records,
        'memory_mib': 256, 'macs': list(MACS), 'kernel_release': kernel_release, 'kernel_image_sha256': sha(image), 'mtd': mtd, 'probe': probe, 'env_tools': env_tools, 'rauc': rauc, 'guard': guard}


def exercise(output, prepared, initialize):
    args = [prepared['qemu'], '-machine', 'virt', '-accel', 'tcg,thread=single',
        '-cpu', 'cortex-a53', '-smp', '2', '-m', '256', '-display', 'none', '-monitor', 'none', '-serial', 'stdio',
        '-bios', prepared['firmware'], '-drive', 'if=pflash,format=raw,index=1,file=' + prepared['envstore'],
        '-device', 'virtio-rng-pci,addr=0x7']
    if prepared.get('gateway_clock_model') == 'instruction':
        sleep = 'on' if prepared.get('gateway_clock_sleep', False) else 'off'
        args += ['-icount', 'shift=0,sleep='+sleep]
    for index, disk in enumerate(prepared['disks']):
        readonly = 'on' if disk.get('readonly', True) else 'off'
        address = 4 + index if index < 3 else 5 + index
        args += ['-drive', f"file={disk['file']},format=raw,if=none,id=disk{index},readonly={readonly}",
            '-device', f"virtio-blk-pci,drive=disk{index},addr={hex(address)},serial={disk['serial']}"]
    for index, mac in enumerate(MACS):
        args += ['-netdev', f'user,id=net{index},restrict=on,net=' + ('192.0.2.0/24' if index == 0 else '198.51.100.0/24'),
            '-device', f'virtio-net-device,netdev=net{index},mac={mac}']
    name = 'trial' if initialize else 'restart'
    (output / (name + '-command.json')).write_text(json.dumps(args, indent=2) + '\n')
    child = subprocess.Popen(args, env=prepared['environment'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, bufsize=0, start_new_session=True)
    selector = selectors.DefaultSelector(); selector.register(child.stdout, selectors.EVENT_READ)
    started = time.monotonic(); pending = bytearray(); total = 0; interrupted = False; command_index = 0; reports = []; selections = []
    expected = ['B', 'A'] if initialize else ['A']; mtd_reports = []; native_reports = []; env_reports = []; rauc_reports = []; guard_reports = []; effect_reports = []
    commands = [b'setenv kernel_addr_r 0x40200000', b'setenv scriptaddr 0x4b000000', b'setenv BOOT_ORDER B A',
        b'setenv BOOT_A_LEFT 3', b'setenv BOOT_B_LEFT 1',
        b"setenv bootcmd 'virtio scan; load virtio 0:0 ${scriptaddr} /boot.scr; source ${scriptaddr}'", b'run bootcmd']
    try:
        if initialize:
            # Stock firmware may have bootdelay=0. Queue an abort key before
            # the countdown instead of racing the completed prompt text.
            child.stdin.write(b' ' * 32); child.stdin.flush()
        with (output / (name + '-serial.log')).open('xb') as log:
            while True:
                if time.monotonic() - started > 150: raise TimeoutError('QEMU boot LAB deadline; inspect ' + str(log.name))
                if selector.select(0.1):
                    chunk = os.read(child.stdout.fileno(), 4096)
                    if not chunk: break
                    log.write(chunk); log.flush(); pending.extend(chunk); total += len(chunk)
                    if total > 2 * MIB: raise ValueError('bounded boot console exceeded')
                    if b'Kernel panic -' in pending: raise ValueError('guest kernel panic; inspect ' + str(log.name))
                    if b'"event":"uboot_rauc_failure"' in pending: raise ValueError('guest RAUC check failed; inspect ' + str(log.name))
                    if b'"event":"uboot_guard_failure"' in pending: raise ValueError('guest NOR guard failed; inspect ' + str(log.name))
                    if b'"event":"uboot_rauc_effect_failure"' in pending: raise ValueError('guest RAUC effect failed; inspect ' + str(log.name))
                    if (not initialize or command_index == len(commands)) and any(marker in pending for marker in (b'SBK_BOOT_FAILED', b'SBK_NO_BOOTABLE_SLOT')):
                        raise ValueError('bootloader rejected boot; inspect ' + str(log.name))
                    if initialize and not interrupted and b'Hit any key to stop autoboot' in pending:
                        child.stdin.write(b' '); child.stdin.flush(); interrupted = True
                    if initialize and interrupted and command_index < len(commands) and b'=> ' in pending:
                        pending.clear(); child.stdin.write(commands[command_index] + b'\r'); child.stdin.flush(); command_index += 1
                    while b'\n' in pending:
                        line, _, rest = pending.partition(b'\n'); pending[:] = rest
                        selection = re.fullmatch(rb'SBK_BOOT_SELECTION slot=([AB]) A=(\d+) B=(\d+)\r?', line)
                        if selection:
                            if len(selections) >= len(expected): raise ValueError('unexpected boot selection')
                            selections.append({'slot': selection[1].decode(), 'a_left': int(selection[2]), 'b_left': int(selection[3]),
                                'elapsed_seconds': time.monotonic() - started})
                        marker = line.find(b'{"event":"uboot_linux_slot"')
                        if marker >= 0:
                            if len(reports) >= len(expected) or len(selections) != len(reports) + 1:
                                raise ValueError('guest boot without unique preceding selection')
                            report = json.loads(line[marker:].decode())
                            report['selection'] = selections[-1]; report['elapsed_seconds'] = time.monotonic() - started
                            if prepared.get('mtd'):
                                if len(mtd_reports) != len(reports) + 1 or mtd_reports[-1]['slot'] != report['slot'] or not mtd_reports[-1]['devices']:
                                    raise ValueError('missing Linux MTD observation')
                                report['mtd'] = mtd_reports[-1]
                            if prepared.get('probe'):
                                if len(native_reports) != len(reports) + 1: raise ValueError('missing native boot-source observation')
                                native = native_reports[-1]
                                mapping = {slot['bootname']: slot['id'] for slot in prepared['probe']['profile']['slots']}
                                if (native['slot'] != report['slot'] or native['root_serial'] != report['serial']
                                        or native['boot'] != report['boot'].replace('-', '') or native['negative_guards'] != 4 or native['install_authority'] is not False
                                        or native.get('version') != 2 or native['canonical_slot'] != mapping[report['slot']] or native['mapping_reordered'] is not True
                                        or {entry['bootname']: entry['remaining'] for entry in native['attempts']} != {'A': selections[-1]['a_left'], 'B': selections[-1]['b_left']}):
                                    raise ValueError('native source/root/boot/counter mismatch')
                                report['native_source'] = native
                            if prepared.get('env_tools'):
                                if len(env_reports) != len(reports) + 1: raise ValueError('missing fw_env LAB observation')
                                event = env_reports[-1]
                                if (event['slot'] != report['slot'] or event['post_reader_verified'] is not True or event['counter_write'] is not False
                                        or event['install_authority'] is not False or event['wrote'] is not (report['slot'] == 'B')
                                        or (event['wrote'] and event['marker'] != report['boot'])):
                                    raise ValueError('fw_env LAB marker/context mismatch')
                                report['env_tools'] = event
                            if prepared.get('rauc'):
                                if len(rauc_reports) != len(reports) + 1: raise ValueError('missing RAUC D-Bus observation')
                                event = rauc_reports[-1]; status = event['status']
                                slots = {key: value for row in status['slots'] for key, value in row.items()}
                                if (event['slot'] != report['slot'] or status['booted'] != report['slot']
                                        or status['boot_primary'] != 'rootfs.0' or status['compatible'] != 'sbk.edge.qemu.readonly-lab'
                                        or set(slots) != {'rootfs.0', 'rootfs.1'}
                                        or any(event[key] is not True for key in ['mark_denied', 'nonroot_socket_denied', 'credentials_verified', 'environment_unchanged'])
                                        or event['install_authority'] is not False or not re.fullmatch('[0-9a-f]{64}', event['environment_sha256'])):
                                    raise ValueError('RAUC boot/context/denial mismatch')
                                for key, bootname, device in [('rootfs.0', 'A', '/dev/vdb'), ('rootfs.1', 'B', '/dev/vdc')]:
                                    value = slots[key]
                                    if (value['bootname'] != bootname or value['device'] != device or value['type'] != 'ext4'
                                            or value['state'] != ('booted' if bootname == report['slot'] else 'inactive')
                                            or value['boot_status'] != ('good' if bootname == 'A' else 'bad')):
                                        raise ValueError('RAUC slot status/mapping mismatch')
                                if not all(0 < event[key] < report['memtotal_kib'] for key in ['rauc_pss_kib', 'dbus_pss_kib', 'mem_available_kib']):
                                    raise ValueError('RAUC memory observation bounds')
                                report['rauc'] = event
                            if prepared.get('guard'):
                                if len(guard_reports) != len(reports) + 1: raise ValueError('missing NOR guard observation')
                                event = guard_reports[-1]
                                if (event['slot'] != report['slot'] or event['wrote'] is not (report['slot'] == 'B')
                                        or event['negative_cases'] != (7 if report['slot'] == 'B' else 0) or event['effect_dispatches'] != (1 if report['slot'] == 'B' else 0) or event['wire_version'] != 3
                                        or event['crash_cases'] != (2 if report['slot'] == 'B' else 0) or event['journal_version'] != 2 or event['recovery_receipt_verified'] is not True
                                        or event['install_authority'] is not False or event['production_grant_verified'] is not False
                                        or any(event[key] is not True for key in ['durable_receipt', 'readback_resolved', 'child_quiesced'])
                                        or not re.fullmatch('[0-9a-f]{32}', event['operation'])
                                        or (event['wrote'] and event['origin_boot'] != report['boot'])):
                                    raise ValueError('NOR guard effect/receipt context')
                                report['nor_guard'] = event
                                cases = event.get('commit_cases')
                                expected_cases = {f'{side}-{fault}' for side in ('before', 'after') for fault in ('deadline', 'requester', 'owner')}
                                if (event.get('commit_barrier_version') != 1 or not isinstance(cases, list)
                                        or len(cases) != (6 if report['slot'] == 'B' else 0)
                                        or (report['slot'] == 'B' and {row['scenario'] for row in cases} != expected_cases)):
                                    raise ValueError('missing/duplicate NOR commit boundary cases')
                                for case in cases:
                                    committed = case['scenario'].startswith('after-')
                                    if (any(case[key] is not True for key in ('lease_held', 'lease_reacquired', 'quiesced'))
                                            or case['grant_dispatches'] != 1 or case['stage'] != (2 if committed else 1)
                                            or (case['writer_exit'] == 0) is not committed
                                            or not case['issued_monotonic_ms'] <= case['validated_monotonic_ms'] < case['deadline_ms']
                                            or case['deadline_ms'] - case['issued_monotonic_ms'] != 5000
                                            or (case['scenario'].endswith('-deadline') and case['fault_monotonic_ms'] < case['deadline_ms'])
                                            or case['fault_monotonic_ms'] < case['validated_monotonic_ms']
                                            or case['requester_dead_at_fault'] is not case['scenario'].endswith('-requester')
                                            or case['owner_dead_at_fault'] is not case['scenario'].endswith('-owner')
                                            or abs((case['validated_boottime_ms'] - case['validated_monotonic_ms'])
                                                   - (case['issued_boottime_ms'] - case['issued_monotonic_ms'])) > 5
                                            or case['after'] != case['proposed' if committed else 'before']
                                            or any(not re.fullmatch('[0-9a-f]{64}', case[key]) for key in ('before', 'after', 'proposed'))
                                            or not re.fullmatch('[0-9a-f]{32}', case['operation'])):
                                        raise ValueError('NOR commit boundary outcome/lease/window mismatch')
                                if prepared['guard'].get('rauc_effect'):
                                    if len(effect_reports) != len(reports) + 1: raise ValueError('missing RAUC guarded effect report')
                                    effect = effect_reports[-1]; first_boot = report['slot'] == 'B'
                                    if (effect['slot'] != report['slot'] or effect['journal_version'] != 2 or effect['effect_dispatches'] != (1 if first_boot else 0)
                                            or effect['install_authority'] is not False or effect['signed_install_verified'] is not False
                                            or any(effect[key] is not True for key in ['mark_verified', 'child_quiesced', 'receipt_verified'])
                                            or any(effect[key] is not first_boot for key in ['expired_denied', 'foreign_session_denied', 'duplicate_without_write'])
                                            or (first_boot and (not 21100 <= effect['service_uid'] < 21116 or effect['origin_boot'] != report['boot']))
                                            or (not first_boot and effect['service_uid'] is not None) or not re.fullmatch('[0-9a-f]{32}', effect['operation'])):
                                        raise ValueError('RAUC effect context/method/identity mismatch')
                                    report['rauc_guard'] = effect
                            reports.append(report)
                        marker = line.find(b'{"event":"uboot_linux_mtd"')
                        if marker >= 0:
                            if len(mtd_reports) >= len(expected): raise ValueError('MTD report cardinality')
                            mtd_reports.append(json.loads(line[marker:].decode()))
                        if b'"event":"uboot_native_source"' in line:
                            if len(native_reports) >= len(expected): raise ValueError('native source report cardinality')
                            native_reports.append(json.loads(line[line.index(b'{'):].decode()))
                        marker = line.find(b'{"event":"uboot_env_tools"')
                        if marker >= 0:
                            if len(env_reports) >= len(expected): raise ValueError('fw_env report cardinality')
                            env_reports.append(json.loads(line[marker:].decode()))
                        marker = line.find(b'{"event":"uboot_rauc_readonly"')
                        if marker >= 0:
                            if len(rauc_reports) >= len(expected): raise ValueError('RAUC report cardinality')
                            rauc_reports.append(json.loads(line[marker:].decode()))
                        if b'"event":"uboot_nor_guard"' in line:
                            if len(guard_reports) >= len(expected): raise ValueError('NOR guard report cardinality')
                            guard_reports.append(json.loads(line[line.index(b'{'):].decode()))
                        if b'"event":"uboot_rauc_guard"' in line:
                            if len(effect_reports) >= len(expected): raise ValueError('RAUC effect report cardinality')
                            effect_reports.append(json.loads(line[line.index(b'{'):].decode()))
                    if len(pending) > 16 * 1024: raise ValueError('bounded console line exceeded')
            code = child.wait(timeout=3)
            if code != 0: raise ValueError('QEMU exit ' + str(code))
    finally:
        if child.poll() is None: os.killpg(child.pid, signal.SIGKILL)
        child.wait(timeout=3)
        selector.close(); child.stdin.close(); child.stdout.close()
    if [report['slot'] for report in reports] != expected: raise ValueError('actual slot sequence mismatch; inspect ' + name + '-serial.log')
    counters = [('B', 3, 0), ('A', 2, 0)] if initialize else [('A', 1, 0)]
    if [(row['slot'], row['a_left'], row['b_left']) for row in selections] != counters:
        raise ValueError('persisted boot attempt counters mismatch')
    for report in reports:
        if report['selection']['slot'] != report['slot']: raise ValueError('selected and mounted slot mismatch')
        if report['slot'] != report['cmd_slot'] or report['serial'] != 'SBKLAB-' + report['slot'] or sorted(report['macs']) != sorted(MACS): raise ValueError('actual root/NIC mismatch')
        if not 196608 <= report['memtotal_kib'] <= 262144: raise ValueError('guest memory mismatch')
    return reports
