#!/usr/bin/env python3
"""Actual RAUC verity install to inactive QEMU disk; no host device operations."""
import argparse
import json
import os
from pathlib import Path
import re
import selectors
import shutil
import signal
import subprocess
import time
from ota_uboot_lab import REPO, MIB, MACS, ENV_BYTES, TAIL_OFFSET, TAIL_SENTINEL, prepare, sha, run_logged, image_file, one, decode_environment
from ota_install_package import prepare_install_modules
from ota_probe_package import stage_executable


def trust(root):
    root.mkdir(mode=0o700)
    for name in ['trusted', 'other']:
        run_logged(root / (name + '-ca.log'), ['openssl', 'req', '-new', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2',
            '-keyout', root / (name + '.key'), '-out', root / (name + '.pem'), '-subj', '/CN=SBK-QEMU-LAB-' + name,
            '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign'])
        run_logged(root / (name + '-key.log'), ['openssl', 'req', '-new', '-newkey', 'rsa:2048', '-nodes', '-keyout', root / (name + '-leaf.key'),
            '-out', root / (name + '.csr'), '-subj', '/CN=SBK-QEMU-LAB-image'])
        extension = root / (name + '.ext'); extension.write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n')
        run_logged(root / (name + '-cert.log'), ['openssl', 'x509', '-req', '-in', root / (name + '.csr'), '-CA', root / (name + '.pem'),
            '-CAkey', root / (name + '.key'), '-CAcreateserial', '-days', '1', '-extfile', extension, '-out', root / (name + '-leaf.pem')])
    return root / 'trusted.pem'


def rebuild(output, name, stage, size):
    if type(size) is not int or not 0 < size <= (512 if name == 'payload' else 256) * MIB:
        raise ValueError('bounded LAB image size')
    path = output / (name + '.ext4')
    # Only exact fresh regular lab files produced by prepare may be replaced.
    if path.exists():
        stamp = path.lstat()
        if path.resolve().parent != output.resolve() or not path.is_file() or path.is_symlink() or stamp.st_nlink != 1:
            raise ValueError('lab image replacement boundary')
        path.unlink()
    if name == 'payload' and 256 * MIB < size <= 512 * MIB:
        # Only the bounded multi-bundle fixture volume may exceed the slot cap.
        with path.open('xb') as stream: stream.truncate(size)
    else:
        image_file(path, size)
    run_logged(output / ('install-mkfs-' + name + '.log'), ['mke2fs', '-q', '-F', '-t', 'ext4', '-m', '0', '-E', 'lazy_itable_init=0,lazy_journal_init=0', '-d', stage, path])
    return path


def payload_size(total, reader_gate):
    if type(total) is not int or total <= 0: raise ValueError('payload file bytes')
    size = 512 * MIB if reader_gate else max(128 * MIB, ((total + 32 * MIB + MIB - 1) // MIB) * MIB)
    if size > (512 if reader_gate else 256) * MIB or (reader_gate and total + 64 * MIB > size):
        raise ValueError('bounded payload volume including filesystem headroom')
    return size


def bundle(output, source_image, tool_json, private, compatible='sbk.edge.qemu.signed-install-lab', extras=None):
    metadata = json.loads(tool_json.read_text()); lock = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    if metadata['source'] != lock or sha(Path(metadata['tool'])) != metadata['tool_sha256']: raise ValueError('pinned RAUC host tool')
    environment = dict(os.environ); environment.update(metadata['environment']); environment['LC_ALL'] = 'C'
    content = output / 'bundle-content'; content.mkdir(mode=0o700); shutil.copyfile(source_image, content / 'rootfs.ext4')
    (content / 'manifest.raucm').write_text('[update]\ncompatible=' + compatible + '\nversion=lab-u3d5a\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.ext4\n')
    config = output / 'bundle-host.conf'; config.write_text('[system]\ncompatible=' + compatible + '\nbootloader=noop\nbundle-formats=verity\n')
    payload = output / 'payload-stage'; payload.mkdir(mode=0o700)
    for name, signer in [('valid', 'trusted'), ('badca', 'other')]:
        run_logged(output / ('bundle-' + name + '.log'), [metadata['tool'], '--conf=' + str(config), 'bundle',
            '--cert=' + str(private / (signer + '-leaf.pem')), '--key=' + str(private / (signer + '-leaf.key')), '--mksquashfs-args=-processors 2', content, payload / (name + '.raucb')], environment, 90)
    shutil.copyfile(payload / 'valid.raucb', payload / 'tampered.raucb')
    with (payload / 'tampered.raucb').open('r+b') as target:
        value = target.read(1); target.seek(0); target.write(bytes([value[0] ^ 1]))
    for name, image in (extras or {}).items():
        if name not in ('missing', 'binding', 'unsupported', 'legacy'): raise ValueError('fixed reader fixture selector')
        shutil.copyfile(image, content / 'rootfs.ext4')
        run_logged(output / ('bundle-' + name + '.log'), [metadata['tool'], '--conf=' + str(config), 'bundle',
            '--cert=' + str(private / 'trusted-leaf.pem'), '--key=' + str(private / 'trusted-leaf.key'), '--mksquashfs-args=-processors 2', content, payload / (name + '.raucb')], environment, 90)
    return payload


def boot_prefix(cold, cold_index, generation):
    prefix = 'cold' if cold else 'install'
    if cold_index is not None:
        if not cold or type(cold_index) is not int or not 2 <= cold_index <= (10 if generation else 4):
            raise ValueError('bounded recovery cold index')
        prefix += '-' + str(cold_index)
    return prefix


def exercise(output, prepared, trial=None, cold=False, cold_index=None, *, generation=False, job5_install=False):
    if job5_install and not (generation and cold and trial is None and cold_index is None):
        raise ValueError('B5 host watchdog requires a single cold generation install boot')
    generation_budget = 1500 if job5_install else 900
    prefix = boot_prefix(cold, cold_index, generation)
    fault = None
    ingress_reset = prepared.get('rl10_ingress_reset')
    marker = prepared.get('rl10_ingress_factory_marker')
    reporting = prepared.get('reporting_lab')
    cloud = prepared.get('rl10_cloud_lab')
    mode = prepared.get('reporting_mode')
    report_boot = reporting is not None and (mode != 'fallback' or cold_index == 5)
    if reporting is not None:
        if not (cold and generation and trial is None and not job5_install) or prepared.get('rl10_wan_fault'):
            raise ValueError('reporting requires its own isolated cold generation boot')
        if report_boot:
            from rl10_ota_fault import ReportingFault
            fault = ReportingFault(output, prefix, prepared['disks'], 'outage' if mode == 'fallback' else mode)
    if cloud is not None:
        if not (cold and generation and trial is None and cold_index is None and not job5_install) or \
                reporting is not None or ingress_reset is not None or prepared.get('rl10_wan_fault'):
            raise ValueError('RL10 Cloud fault requires its own isolated B1 trial')
        from rl10_ota_fault import CloudFault
        fault = CloudFault(output, prefix, cloud)
    if prepared.get('rl10_wan_fault'):
        if not generation or trial is not None or job5_install:
            raise ValueError('RL10 WAN cut requires the isolated signed B1 generation lab')
        from rl10_ota_fault import WanFault
        fault = WanFault(output, prefix, prepared['rl10_wan_fault'], prepared['disks'], cold_index)
    if ingress_reset is not None:
        if fault or reporting is not None or not (generation and trial is None and cold_index is None):
            raise ValueError('T04 reset requires an isolated signed source boot')
        if (not cold and (not isinstance(marker, str) or not re.fullmatch(r'[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}', marker))) or (cold and marker is not None):
            raise ValueError('T04 factory boot requires an explicit LAB-only marker')
        from rl10_ota_fault import IngressReset
        fault = IngressReset(output, prefix, prepared['disks'], ingress_reset)
    web_ingress = ingress_reset == 'web' or prepared.get('rl10_staged_apply_route') == 'web'
    acceleration = 'tcg,thread=multi' if web_ingress and prepared.get('gateway_clock_model') == 'wall' else 'tcg,thread=single'
    args = [prepared['qemu'], '-machine', 'virt', '-accel', acceleration, '-cpu', 'cortex-a53', '-smp', '2', '-m', '256', '-display', 'none', '-monitor', 'none', '-serial', 'stdio',
        '-bios', prepared['firmware'], '-drive', 'if=pflash,format=raw,index=1,file=' + prepared['envstore'], '-device', 'virtio-rng-pci,addr=0x7']
    if prepared.get('gateway_clock_model') == 'instruction':
        sleep = 'on' if prepared.get('gateway_clock_sleep', False) else 'off'
        args += ['-icount', 'shift=0,sleep='+sleep]
    if prepared.get('legacy_recovery'): args += ['-rtc', 'base=' + prepared['legacy_rtc']]
    for index, disk in enumerate(prepared['disks']):
        readonly = 'on' if disk.get('readonly', True) else 'off'; address = 4 + index if index < 3 else 5 + index
        args += ['-drive', f"file={disk['file']},format=raw,if=none,id=disk{index},readonly={readonly}", '-device', f"virtio-blk-pci,drive=disk{index},addr={hex(address)},serial={disk['serial']}"]
    for index, mac in enumerate(MACS):
        nic = f'virtio-net-device,netdev=net{index},mac={mac}'
        network = ('192.0.2.0/24' if index == 0 else '198.51.100.0/24')
        endpoint = reporting if report_boot else cloud
        forwarding = endpoint.netdev_option() if endpoint is not None and index == 0 else ''
        args += ['-netdev', f'user,id=net{index},restrict=on,net=' + network + forwarding,
                 '-device', nic + (',id=rl10-wan' if fault and index == 0 else '')]
    if fault and cloud is None:
        args += ['-qmp', f'unix:{fault.path},server=on,wait=off']
    (output / (prefix + '-command.json')).write_text(json.dumps(args, indent=2) + '\n')
    commands = [b'setenv kernel_addr_r 0x40200000', b'setenv scriptaddr 0x4b000000', b'setenv BOOT_ORDER A B', b'setenv BOOT_A_LEFT 3', b'setenv BOOT_B_LEFT 0',
        b"setenv bootcmd 'virtio scan; load virtio 0:0 ${scriptaddr} /boot.scr; source ${scriptaddr}'", b'run bootcmd']
    if marker is not None:
        if (cold or not generation or not isinstance(marker, str) or
                not re.fullmatch(r'[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}', marker)):
            raise ValueError('explicit LAB marker requires an isolated factory generation boot')
        commands.insert(-1, ('setenv SBK_LAB_MARKER ' + marker).encode('ascii'))
    if prepared.get('legacy_recovery'): commands.insert(2, b'setenv ramdisk_addr_r 0x48000000')
    child = subprocess.Popen(args, env=prepared['environment'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0, start_new_session=True)
    selector = selectors.DefaultSelector(); selector.register(child.stdout, selectors.EVENT_READ); started = time.monotonic(); pending = bytearray(); total = 0; interrupted = False; index = 0; events = []; selections = []; kernels = []
    boot_started = started; native_boots = set()
    max_boots = 1 if cold or not trial else 2 if trial == 'confirm' else 3
    if ingress_reset is not None:
        max_boots = 2
    try:
        if not cold: child.stdin.write(b' ' * 32); child.stdin.flush()
        with (output / (prefix + '-serial.log')).open('xb') as log:
            while True:
                if fault:
                    fault.poll()
                budget = generation_budget if generation or (prepared.get('candidate_reader_gate') and not cold and len(native_boots) <= 1) else 300 if prepared.get('gateway_boot') else 180
                if time.monotonic() - (boot_started if prepared.get('gateway_boot') else started) > budget: raise TimeoutError('signed install guest deadline')
                if not selector.select(0.1): continue
                chunk = os.read(child.stdout.fileno(), 4096)
                if not chunk: break
                log.write(chunk); log.flush(); pending.extend(chunk); total += len(chunk)
                if total > 4 * MIB: raise ValueError('bounded signed install console')
                if b'Kernel panic -' in pending: raise ValueError('guest kernel panic; inspect serial log')
                if b'"event":"uboot_signed_install_failure"' in pending: raise ValueError('guest signed install failed; inspect install-serial.log')
                if b'"event":"uboot_rauc_failure"' in pending: raise ValueError('guest COW/RAUC check failed; inspect serial log')
                if b'"event":"uboot_installed_trial_failure"' in pending: raise ValueError('guest installed trial failed; inspect serial log')
                if b'"event":"uboot_gateway_startup_failure"' in pending: raise ValueError('guest gateway startup failed; inspect serial log')
                if not cold and not interrupted and b'Hit any key to stop autoboot' in pending:
                    child.stdin.write(b' '); child.stdin.flush(); interrupted = True
                if interrupted and index < len(commands) and b'=> ' in pending:
                    pending.clear(); child.stdin.write(commands[index] + b'\r'); child.stdin.flush(); index += 1
                while b'\n' in pending:
                    line, _, rest = pending.partition(b'\n'); pending[:] = rest
                    if line.startswith(b'SBK_BOOT_SELECTION '): selections.append(line.strip().decode())
                    if line.startswith(b'SBK_BOOT_KERNEL '): kernels.append(line.strip().decode())
                    if line.startswith(b'{'):
                        item = json.loads(line.decode()); events.append(item)
                        if fault:
                            fault.event(item)
                        if prepared.get('gateway_boot') and item.get('event') == 'uboot_native_source':
                            boot = item.get('boot', '')
                            if not isinstance(boot, str) or len(boot) != 32 or any(c not in '0123456789abcdef' for c in boot) or boot in native_boots or len(native_boots) >= max_boots or len(selections) != len(native_boots) + 1:
                                raise ValueError('bounded gateway boot watchdog identity/count')
                            native_boots.add(boot); boot_started = time.monotonic()
                if len(pending) > 32768: raise ValueError('console line limit')
        if child.wait(timeout=3): raise ValueError('QEMU install exit')
        if fault:
            fault.require_result()
    finally:
        if child.poll() is None: os.killpg(child.pid, signal.SIGKILL)
        child.wait(timeout=3); selector.close(); child.stdin.close(); child.stdout.close()
        if fault:
            fault.close()
    if generation:
        expected_boots = 2 if ingress_reset is not None else 1
        if len(selections) != expected_boots or len(kernels) != expected_boots:
            raise ValueError('unexpected number of actual generation boots')
        return {'events': events, 'selections': selections, 'kernels': kernels}
    if trial:
        expected = (['SBK_BOOT_SELECTION slot=B A=3 B=2'] if cold and trial == 'confirm' else
            ['SBK_BOOT_SELECTION slot=A A=2 B=0'] if cold else
            ['SBK_BOOT_SELECTION slot=A A=2 B=0', 'SBK_BOOT_SELECTION slot=B A=3 B=0'] + ([] if trial == 'confirm' else ['SBK_BOOT_SELECTION slot=A A=2 B=0'])) if prepared.get('health_owner') else (
            ['SBK_BOOT_SELECTION slot=B A=2 B=2'] if cold and trial == 'confirm' else
            ['SBK_BOOT_SELECTION slot=A A=0 B=0'] if cold else
            ['SBK_BOOT_SELECTION slot=A A=2 B=0', 'SBK_BOOT_SELECTION slot=B A=2 B=0'] + ([] if trial == 'confirm' else ['SBK_BOOT_SELECTION slot=A A=1 B=0']))
        if selections != expected: raise ValueError('actual installed trial selection/counters: ' + repr(selections))
        return {'events': events, 'selections': selections, 'kernels': kernels}
    if selections != ['SBK_BOOT_SELECTION slot=A A=2 B=0']: raise ValueError('actual stable A boot selection')
    result = {name: [item for item in events if item['event'] == name] for name in ['uboot_native_source', 'uboot_signed_install', 'uboot_signed_install_boot']}
    if any(len(items) != 1 for items in result.values()): raise ValueError('install evidence cardinality')
    return {name: items[0] for name, items in result.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ['output', 'uboot-json', 'mtd-modules-extra', 'boot-source-probe', 'probe-sysroot', 'env-tools-json', 'rauc-target-json', 'boot-handler', 'rauc-launcher', 'guarded-env-json', 'boot-effect-lab', 'rauc-boot-client', 'install-lab', 'host-tool-json']:
        parser.add_argument('--' + name, required=True, type=Path)
    parser.add_argument('--packages', type=Path, default=REPO / 'build/qemu-arm64'); parser.add_argument('--host-debs', type=Path, default=REPO / 'build/vp01-qemu/debs'); parser.add_argument('--kernel-release', default='6.8.0-151-generic')
    parser.add_argument('--trial', choices=['confirm', 'fallback'])
    parser.add_argument('--trial-lab', type=Path)
    parser.add_argument('--guard-launcher', type=Path)
    parser.add_argument('--gateway-package-json', type=Path, help='Enable256MiB paired-kernel layout with four measured ARM service files')
    parser.add_argument('--gateway-clock-model', choices=['wall', 'instruction'], default='wall', help='Explicit functional icount mode; never timing/throughput evidence')
    parser.add_argument('--health-owner', type=Path, help='Opt-in actual native Root health owner/main channel')
    parser.add_argument('--limited-reader', type=Path, help='Controlled ARM64 GC1-only reader fixture; required with native owner')
    parser.add_argument('--legacy-reader', type=Path, help='Pinned historical ARM64 helper without a reader note')
    parser.add_argument('--health-recovery', action='store_true', help='Explicit LAB owner crash/reply-loss plus four cold boots')
    parser.add_argument('--health-no-effect', action='store_true', help='Explicit LAB precommit expiry, two no-regrant resumes, metadata denial and fallback')
    parser.add_argument('--generation-lab', action='store_true', help='Private versioned A0 -> B1 -> A2 real boot/health LAB')
    parser.add_argument('--generation-fallback', action='store_true', help='Eleven-boot post-confirm fallback fixture with three real failed startups')
    parser.add_argument('--generation-preconfirm', action='store_true', help='Five-boot pre-confirm source recovery and next signed install')
    parser.add_argument('--generation-health-capacity', action='store_true', help='Require preinstalled original-inode health resources in the five-boot generation LAB')
    parser.add_argument('--prepare-only', action='store_true', help='Build generation LAB images without starting QEMU')
    args = parser.parse_args(); os.umask(0o077); output = args.output.resolve()
    if args.generation_health_capacity and (not args.generation_lab or args.generation_fallback or args.generation_preconfirm):
        parser.error('generation-health-capacity requires the standard five-boot generation LAB')
    if args.prepare_only and not args.generation_lab: parser.error('prepare-only requires generation LAB')
    if args.generation_fallback and not args.generation_lab: parser.error('generation-fallback requires generation LAB')
    if args.generation_preconfirm and (not args.generation_lab or args.generation_fallback):
        parser.error('generation-preconfirm requires generation LAB without another startup fault scenario')
    if args.generation_lab:
        if not all((args.gateway_package_json, args.health_owner, args.trial_lab, args.guard_launcher)) or args.health_recovery or args.health_no_effect or args.limited_reader or args.legacy_reader or args.trial:
            parser.error('generation LAB requires gateway/native helpers, without legacy trial/fault/reader fixtures')
        if args.generation_preconfirm:
            from ota_preconfirm_recovery import run
        else:
            from ota_generation_lab import run
        run(args, trust=trust, rebuild=rebuild, exercise=exercise)
        return
    if bool(args.trial) != bool(args.trial_lab) or bool(args.trial) != bool(args.guard_launcher): parser.error('trial mode requires both trial helpers')
    if args.gateway_package_json and not args.trial: parser.error('paired gateway mode requires trial')
    if args.gateway_clock_model != 'wall' and not args.gateway_package_json: parser.error('instruction clock requires explicit gateway package')
    if args.health_owner and not args.gateway_package_json: parser.error('health owner requires paired running gateway package')
    if bool(args.limited_reader) != bool(args.health_owner) or bool(args.legacy_reader) != bool(args.health_owner): parser.error('native owner requires both limited and historical candidate reader fixtures')
    if args.health_recovery and (not args.health_owner or args.trial != 'confirm'): parser.error('health recovery requires native owner and confirm trial')
    if args.health_no_effect and (not args.health_owner or args.trial != 'fallback' or args.health_recovery): parser.error('health no-effect requires native owner, fallback trial and no other recovery fault')
    if Path('/var/tmp') not in output.parents or output.exists(): raise ValueError('fresh private output under /var/tmp required')
    private = output.with_name(output.name + '-keys'); public = trust(private)
    prepared = prepare(output, args.uboot_json, args.packages, args.host_debs, args.kernel_release, args.mtd_modules_extra, args.boot_source_probe, args.probe_sysroot, args.env_tools_json,
        args.rauc_target_json, args.boot_handler, args.rauc_launcher, public, args.guarded_env_json, args.boot_effect_lab)
    modules = prepare_install_modules(output, [one((args.packages / 'debs').glob('linux-modules-' + args.kernel_release + '_*_arm64.deb')), args.mtd_modules_extra], args.kernel_release, Path(prepared['qemu']).parents[2])
    candidate = None; install_files = []; gateway = None; integrity = None
    slot_bytes = (256 if args.gateway_package_json else 64) * MIB
    if args.gateway_package_json:
        from ota_gateway_image import package, stage as stage_gateway, paired_boot
        gateway = package(args.gateway_package_json, args.probe_sysroot)
        prepared['gateway_boot'] = gateway['version'] == 2
        if args.health_owner and not prepared['gateway_boot']: raise ValueError('native health owner requires running gateway')
        prepared['health_owner'] = bool(args.health_owner)
        prepared['health_recovery'] = args.health_recovery
        prepared['health_no_effect'] = args.health_no_effect
        if args.gateway_clock_model != 'wall' and not prepared['gateway_boot']: raise ValueError('instruction clock requires running gateway mode')
        prepared['gateway_clock_model'] = args.gateway_clock_model
        if prepared['gateway_boot']:
            # Real config stores require16MiB free-space headroom. The old16MiB
            # journal-only volume cannot also host persistent gateway stores.
            state_stage = output / 'gateway-state-stage'; state_stage.mkdir(mode=0o755); state_stage.chmod(0o755)
            state_disk = rebuild(output, 'journal', state_stage, 64 * MIB)
            disk = next(row for row in prepared['disks'] if row['name'] == 'journal')
            disk.update(file=str(state_disk), initial_sha256=sha(state_disk))
        paired_boot(output / 'stages/boot')
        boot_disk = rebuild(output, 'paired-boot', output / 'stages/boot', 16 * MIB)
        disk = next(row for row in prepared['disks'] if row['name'] == 'boot'); disk.update(file=str(boot_disk), initial_sha256=sha(boot_disk))
    for name in ['A', 'B']:
        stage = output / 'stages' / name
        shutil.copyfile(REPO / 'tests/qemu/signed-install-init.sh', stage / 'init'); (stage / 'init').chmod(0o755)
        for module in modules['modules']: shutil.copyfile(module['file'], stage / 'modules' / (module['name'] + '.ko'))
        (stage / 'etc/sbk-install-modules').write_text('\n'.join(module['name'] for module in modules['modules']) + '\n')
        for executable, target in [(args.install_lab, 'rauc-install-lab'), (args.rauc_boot_client, 'rauc-boot-client-lab')]:
            record = stage_executable(stage, executable, args.probe_sysroot, target)
            if name == 'A': install_files.extend(record['files'])
        if args.trial:
            for executable, target in [(args.trial_lab, 'rauc-trial-lab'), (args.guard_launcher, 'rauc-guard-process-lab')]:
                record = stage_executable(stage, executable, args.probe_sysroot, target)
                if name == 'A': install_files.extend(record['files'])
            (stage / 'etc/sbk-trial-mode').write_text(args.trial + '\n')
            if args.health_owner:
                extra = {path.name: path for path in (Path(gateway['stage']) / 'lib').iterdir() if path.is_file()}
                record = stage_executable(stage, args.health_owner, args.probe_sysroot, 'rauc-health-owner-lab', extra)
                if name == 'A': install_files.extend(record['files'])
                from ota_root_readers import measure
                reader_metadata = stage / 'etc/sbk-root-reader.json'
                measured_reader = measure(stage / 'bin/rauc-health-owner-lab')
                prepared.setdefault('root_readers', {})[name] = measured_reader
                reader_metadata.write_text(json.dumps(measured_reader, indent=2) + '\n')
                reader_metadata.chmod(0o444)
                (stage / 'etc/sbk-health-owner').write_text('native-health-owner-v1\n'); (stage / 'etc/sbk-health-owner').chmod(0o444)
                if args.health_recovery:
                    (stage / 'etc/sbk-health-recovery').write_text('native-health-recovery-v1\n'); (stage / 'etc/sbk-health-recovery').chmod(0o444)
                if args.health_no_effect:
                    (stage / 'etc/sbk-health-no-effect').write_text('native-health-no-effect-v1\n'); (stage / 'etc/sbk-health-no-effect').chmod(0o444)
            shutil.copyfile(public, stage / 'etc/rauc-guard-lab-ca.pem'); (stage / 'etc/rauc-guard-lab-ca.pem').chmod(0o444)
            with (stage / 'etc/passwd').open('a') as accounts, (stage / 'etc/group').open('a') as groups:
                for uid in range(21100, 21116):
                    accounts.write(f'rauc{uid}:x:{uid}:{uid}:locked:/:/bin/false\n'); groups.write(f'rauc{uid}:x:{uid}:\n')
        (stage / 'bundle').mkdir(mode=0o700)
        if gateway: integrity = stage_gateway(stage, gateway, output / 'Image', args.kernel_release)
        (stage / 'etc/sbk-release').write_text('candidate-u3d5a\n' if name == 'B' else 'fallback-u3d5a\n')
        if name == 'B':
            candidate = rebuild(output, 'candidate', stage, slot_bytes)
            (stage / 'etc/sbk-release').write_text('old-inactive-B\n')
        path = rebuild(output, name, stage, slot_bytes)
        disk = next(disk for disk in prepared['disks'] if disk['name'] == name); disk['initial_sha256'] = sha(path)
        if name == 'B': disk['readonly'] = False
    policy = {'format': 'sbk.edge.qemu.signed-install-policy', 'version': 1, 'compatible': 'sbk.edge.qemu.signed-install-lab', 'image_bytes': candidate.stat().st_size, 'image_sha256': sha(candidate), 'production_admission': False}
    if gateway: policy.update(version=2, compatible='sbk.edge.qemu.paired-gateway-lab', layout=integrity['layout'], kernel_sha256=integrity['kernel']['sha256'], kernel_release=integrity['kernel']['release'])
    negative_images = {}
    if args.health_owner:
        from ota_candidate_package import reader_fixtures
        negative_images, declarations = reader_fixtures(output, output / 'stages/B', args.limited_reader, args.legacy_reader, rebuild, slot_bytes)
        policy.update(version=3, reader_gate=True, reader_denials={name: sha(image) for name, image in negative_images.items()})
        prepared.update(candidate_reader_gate=True, candidate_reader_fixtures=declarations)
    payload_stage = bundle(output, candidate, args.host_tool_json, private, policy['compatible'], negative_images)
    if args.health_owner:
        policy['reader_bundles'] = {path.stem: sha(path) for path in sorted(payload_stage.glob('*.raucb'))}
        prepared['candidate_reader_bundles'] = {path.stem: {'bytes': path.stat().st_size, 'sha256': sha(path)} for path in sorted(payload_stage.glob('*.raucb'))}
    stage = output / 'stages/A'; (stage / 'etc/sbk-install-policy.json').write_text(json.dumps(policy) + '\n'); (stage / 'etc/sbk-install-policy.json').chmod(0o400)
    prepared['install_policy_sha256'] = sha(stage / 'etc/sbk-install-policy.json')
    active = rebuild(output, 'A-policy', stage, slot_bytes); disk = next(disk for disk in prepared['disks'] if disk['name'] == 'A'); disk.update(file=str(active), initial_sha256=sha(active))
    payload_bytes = sum(path.stat().st_size for path in payload_stage.glob('*.raucb'))
    payload_disk_bytes = payload_size(payload_bytes, bool(args.health_owner))
    payload = rebuild(output, 'payload', payload_stage, payload_disk_bytes)
    prepared['disks'].append({'name': 'payload', 'file': str(payload), 'serial': 'SBKLAB-payload', 'initial_sha256': sha(payload)})
    (output / 'inputs.json').write_text(json.dumps({**{key: value for key, value in prepared.items() if key != 'environment'}, 'install_modules': modules, 'install_files': install_files, 'gateway_package': gateway, 'image_integrity': integrity, 'policy': policy}, indent=2) + '\n')
    if args.trial:
        from ota_installed_trial import verify_trial
        first = exercise(output, prepared, args.trial)
        cold = exercise(output, prepared, args.trial, cold=True)
        if args.health_recovery:
            for index in range(2, 5):
                later = exercise(output, prepared, args.trial, cold=True, cold_index=index)
                for key in ('events', 'selections', 'kernels'): cold[key].extend(later[key])
        if args.health_no_effect:
            (output / 'no-effect-events.json').write_text(json.dumps({'first': first, 'cold': cold}, indent=2) + '\n')
        report = verify_trial(prepared, policy, first, cold, args.trial, gateway)
        if args.health_owner:
            from ota_candidate_reader_gate import verify
            report.update(verify(prepared, policy, first['events'] + cold['events']))
        (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n'); print(json.dumps(report), flush=True); return
    events = exercise(output, prepared); receipt = events['uboot_signed_install']; boot = events['uboot_signed_install_boot']; native = events['uboot_native_source']
    if receipt['candidate_sha256'] != policy['image_sha256'] or receipt['active_sha256'] != sha(active) or receipt['boot'] != boot['boot'] or native['boot'] != boot['boot'].replace('-', '') or native['slot'] != 'A': raise ValueError('install source/payload/boot binding')
    if any(receipt[key] is not True for key in ['wrong_ca_denied', 'tamper_denied', 'inactive_written', 'readback_verified', 'child_quiesced']) or receipt['boot_activation'] is not False or receipt['production_admission'] is not False or receipt['readback_mode'] != 'direct': raise ValueError('install result gates')
    if not 196608 <= boot['memtotal_kib'] <= 262144 or sorted(boot['macs']) != sorted(MACS) or boot['utc_seconds'] < 1790000000: raise ValueError('RAM/NIC/RTC evidence')
    for disk in prepared['disks']:
        observed = sha(Path(disk['file']))
        if disk['name'] == 'B':
            if observed != policy['image_sha256'] or observed == disk['initial_sha256']: raise ValueError('independent B image readback')
        elif disk.get('readonly', True) and observed != disk['initial_sha256']: raise ValueError('readonly disk changed')
    with Path(prepared['envstore']).open('rb') as source:
        state = decode_environment(source.read(ENV_BYTES)); source.seek(TAIL_OFFSET)
        if source.read(len(TAIL_SENTINEL)) != TAIL_SENTINEL: raise ValueError('NOR tail changed')
    if any(state[key] != value for key, value in {'BOOT_ORDER': 'A B', 'BOOT_A_LEFT': '2', 'BOOT_B_LEFT': '0'}.items()): raise ValueError('install activated unconfirmed target')
    report = {'signed_inactive_install_verified': True, 'memory_mib': 256, 'ethernet_count': 2, 'events': events, 'independent_B_sha256': policy['image_sha256'], 'readonly_disks_unchanged': True, 'NOR_unchanged_by_install': True,
        'boot_activation_verified': False, 'full_app_health_verified': False, 'production_admission': False, 'board_verified': False}
    (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n'); print(json.dumps(report), flush=True)


if __name__ == '__main__': main()
