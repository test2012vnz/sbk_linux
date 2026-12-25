#!/usr/bin/env python3
"""Boot two isolated copies of the compact GPT image and record the OTA phases."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time

import horus_recovery_fit as recovery_fit


REPO = Path(__file__).resolve().parents[3]
DISK_BYTES = 256_000_000
INIT = r'''#!/bin/busybox sh
set -eu
B=/bin/busybox
$B mount -t devtmpfs devtmpfs /dev
$B mount -t proc proc /proc
$B mount -t sysfs sysfs /sys
exec </dev/console >/dev/console 2>&1
root=''
for arg in $($B cat /proc/cmdline); do
    case "$arg" in root=*) root=${arg#root=} ;; esac
done
case "$root" in /dev/mmcblk[01]p[57]) ;; *) exit 2;; esac
bundle_disk=''
for attempt in 1 2 3 4 5 6 7 8 9 10; do
    if test -b /dev/vda; then bundle_disk=/dev/vda; fi
    if test -b /dev/vdb; then bundle_disk=/dev/vdb; fi
    case "$root" in
        /dev/mmcblk0p*) if test -b /dev/mmcblk1; then bundle_disk=/dev/mmcblk1; fi ;;
        /dev/mmcblk1p*) if test -b /dev/mmcblk0; then bundle_disk=/dev/mmcblk0; fi ;;
    esac
    test -b "$root" && test -n "$bundle_disk" && break
    $B sleep 1
done
$B mount -t squashfs -o ro "$root" /newroot
$B mount -t tmpfs -o mode=0755,nosuid,nodev,size=16M tmpfs /newroot/run
work=/newroot/run/horus-vmware
units=/newroot/run/systemd/system
$B mkdir -p "$work/bundles" "$units/multi-user.target.wants" "$units/sbk-horus-ota-root.service.d" "$units/sbk-horus-ota-retry.service.d"
$B cp /phase /ntp-port /guest.sh "$work/"
$B awk '/^MemTotal:/{total=$2}/^MemAvailable:/{avail=$2}/^SwapTotal:/{print total,avail,$2}' /proc/meminfo > "$work/memory.tsv"
$B cp /horus-vmware.service "$units/"
case "$($B cat /phase)" in
    confirm-trial)
        $B mkdir -p "$units/chrony.service.d"
        $B cp /late-ntp.conf "$units/chrony.service.d/"
        ;;
    rollback-trial-1|rollback-trial-2|web-*|recovery-a-*|recovery-b-stable) ;;
    *) $B cp /confirm.conf "$units/sbk-horus-ota-root.service.d/" ;;
esac
case "$($B cat /phase)" in
    web-rollback-trial-*|recovery-a-unconfirmed-*)
        $B ln -s /dev/null "$units/chrony.service"
        ;;
    web-*|recovery-a-trial|recovery-a-stable|recovery-b-stable) ;;
    *) $B cp /retry.conf "$units/sbk-horus-ota-retry.service.d/" ;;
esac
$B ln -s ../horus-vmware.service "$units/multi-user.target.wants/horus-vmware.service"
$B ln -s /dev/null "$units/sbk-console-enroll.service"
$B ln -s /dev/null "$units/serial-getty@ttyAMA0.service"
$B ln -s /dev/null "$units/getty@tty1.service"
case "$($B cat /phase)" in
    web-*)
        for attempt in 1 2 3 4 5; do
            test -f /sys/class/net/eth0/address && test -f /sys/class/net/eth1/address && break
            $B sleep 1
        done
        if test "$($B cat /sys/class/net/eth0/address)" = 52:54:00:70:00:02; then
            $B ip link set eth0 name web-lan
            $B ip link set eth1 name eth0
            $B ip link set web-lan name eth1
        fi
        test "$($B cat /sys/class/net/eth1/address)" = 52:54:00:70:00:02
        for name in sbk-horus-web sbk-horus-web-ota sbk-horus-ota-root sbk-horus-ota-retry; do
            $B mkdir -p "$units/$name.service.d"
            $B printf '[Service]\nStandardOutput=journal+console\nStandardError=journal+console\n' \
                > "$units/$name.service.d/console.conf"
        done
        ;;
esac
$B mount -t ext4 -o ro,noload,nodev,nosuid,noexec "$bundle_disk" "$work/bundles"
case "$($B cat /phase)" in
    retire-b0-signed-r29|retire-b0-signed-r29-deny|retire-b0-signed-r29-interrupt)
        $B mkdir -m 0700 "$work/b0-bootstrap"
        for name in owner.py request.json; do
            $B cp "/b0-bootstrap/$name" "$work/b0-bootstrap/$name"
            $B chmod 0400 "$work/b0-bootstrap/$name"
        done
        printf 'HORUS_B0_OWNER_FROM_FIT\n'
        ;;
esac
if test -d /recovery-authority; then
    authority=/newroot/run/horus-recovery
    $B mkdir -m 0700 "$authority"
    for name in manifest.json manifest.sig public.pem; do
        $B cp "/recovery-authority/$name" "$authority/$name"
        $B chmod 0400 "$authority/$name"
    done
    if test "$($B cat /phase)" = recovery-clean-arm; then
        $B mkdir -m 0700 "$work/denial"
        for name in wrong-profile.json wrong-profile.sig; do
            $B cp "/recovery-authority/$name" "$work/denial/$name"
            $B chmod 0400 "$work/denial/$name"
        done
    fi
    $B cp /recovery-authority/recovery-root "$authority/recovery-root"
    $B chmod 0500 "$authority/recovery-root"
    $B printf '[Service]\nExecStart=\nExecStart=/run/horus-recovery/recovery-root after-boot\n' \
        > "$units/sbk-horus-ota-root.service.d/recovery-root.conf"
    printf 'HORUS_RECOVERY_AUTHORITY_FROM_FIT\n'
    for name in sbk-horus-ota-root sbk-horus-ota-retry; do
        $B mkdir -p "$units/$name.service.d"
        $B printf '[Service]\nStandardOutput=journal+console\nStandardError=journal+console\n' \
            > "$units/$name.service.d/console.conf"
    done
fi
for name in dev sys proc; do $B mount --move "/$name" "/newroot/$name"; done
exec $B switch_root /newroot /sbin/init
'''

UNIT = '''[Unit]
Description=Horus compact VMware fixture
After=sbk-horus-ota-supervisor.service NetworkManager.service
Wants=sbk-horus-ota-supervisor.service NetworkManager.service
[Service]
Type=oneshot
TimeoutStartSec=420s
StandardOutput=journal+console
StandardError=journal+console
ExecStart=/bin/sh /run/horus-vmware/guest.sh
'''

PHASES = {
    'rollback': [('rollback-install', 'A 0 1 0'), ('rollback-trial-1', 'B 1 1 1'),
                 ('rollback-trial-2', 'B 1 1 0'), ('rollback-fallback', 'A 0 1 0')],
    'b8': [('confirm-install', 'A 0 1 0'), ('confirm-trial', 'B 1 1 1'),
           ('b8-close', 'B 0 2 0'), ('b8-replay', 'B 0 2 0')],
    'b8-post-web': [('b8-close', 'B 0 2 0'), ('b8-replay', 'B 0 2 0')],
}
ALT_PROBE_PHASES = {'rollback-trial-1', 'rollback-fallback', 'confirm-trial', 'b8-replay', 'recovery-a-trial'}
B0_BOOTSTRAP_PHASE = 'retire-b0-signed-r29'
B0_BOOTSTRAP_PHASES = {B0_BOOTSTRAP_PHASE, B0_BOOTSTRAP_PHASE + '-deny', B0_BOOTSTRAP_PHASE + '-interrupt'}


@contextmanager
def ntp_fixture(port=0):
    """A loopback-only NTP clock for the guest chrony process via QEMU slirp."""
    stopped = threading.Event()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as server:
        server.bind(('127.0.0.1', port))
        server.settimeout(0.25)

        def timestamp(value):
            whole = int(value)
            return struct.pack('!II', whole + 2208988800, int((value - whole) * (1 << 32)))

        def serve():
            while not stopped.is_set():
                try:
                    message, address = server.recvfrom(128)
                except TimeoutError:
                    continue
                if len(message) != 48 or message[0] & 7 != 3:
                    continue
                now = time.time()
                prefix = struct.pack('!BBBbII4s', 0x24, 2, 4, -20, 0, 16, b'LAB\0')
                server.sendto(prefix + timestamp(now - 1) + message[40:48] + timestamp(now) + timestamp(time.time()), address)

        work = threading.Thread(target=serve)
        work.start()
        try:
            yield server.getsockname()[1]
        finally:
            stopped.set()
            work.join()


def initramfs(args, port, phase, request=None):
    root = args.output / 'initramfs'
    if not root.exists():
        root.mkdir()
        for leaf in ('dev', 'proc', 'sys', 'newroot', 'bin'):
            (root / leaf).mkdir()
        shutil.copyfile(args.busybox, root / 'bin/busybox')
        (root / 'bin/busybox').chmod(0o755)
        (root / 'init').write_text(INIT)
        (root / 'init').chmod(0o755)
        (root / 'horus-vmware.service').write_text(UNIT)
        (root / 'confirm.conf').write_text('[Unit]\nConditionPathExists=/run/horus-vmware/enable-confirm\n')
        (root / 'late-ntp.conf').write_text('[Service]\nTimeoutStartSec=55s\nExecStartPre=/bin/sleep 35\n')
        (root / 'retry.conf').write_text('[Unit]\nConditionPathExists=/run/horus-vmware/allow-unmanaged-reboot\n')
        shutil.copyfile(REPO / 'tests/integration/horus_compact_guest.sh', root / 'guest.sh')
    (root / 'phase').write_text(phase + '\n')
    (root / 'ntp-port').write_text(str(port) + '\n')
    authority = root / 'recovery-authority'
    if phase.startswith('recovery-'):
        if not authority.exists():
            shutil.copytree(args.recovery_authority, authority)
    elif authority.exists():
        raise ValueError('Recovery authority must not be present in a normal OTA boot')
    image = args.output / 'bootstrap.cpio'
    bootstrap = root / 'b0-bootstrap'
    if request is not None:
        bootstrap.mkdir(mode=0o700)
    try:
        if request is not None:
            shutil.copyfile(args.retirement_owner, bootstrap / 'owner.py')
            (bootstrap / 'request.json').write_bytes(request)
        names = ['.'] + [str(path.relative_to(root)) for path in sorted(root.rglob('*'))]
        with image.open('wb') as stream:
            subprocess.run(['cpio', '--quiet', '--null', '--owner=0:0', '-o', '-H', 'newc'], cwd=root,
                           input=('\0'.join(names) + '\0').encode(), stdout=stream, check=True, timeout=10)
    finally:
        if request is not None:
            shutil.rmtree(bootstrap)
    return image


def observed_recovery_retry(serial):
    required = ('HORUS_RECOVERY_A_AWAIT_REFUSAL', 'Retry an unconfirmed Horus OTA bench boot', 'reboot: Restarting system')
    return (all(marker in serial for marker in required) and
            re.search(r'"reason":"recovery_(startup|health)_deadline"', serial) is not None and
            'horus_ota_recovery_a_confirmed' not in serial and 'HORUS_PHASE_RESULT' not in serial)


def boot(args, port, disk, phase, expected, request=None):
    b0_bootstrap = phase in B0_BOOTSTRAP_PHASES
    if b0_bootstrap != (request is not None):
        raise ValueError('Only a signed B0 bootstrap boot can carry an owner request')
    signed = b0_bootstrap or phase.startswith('recovery-')
    selection = subprocess.check_output([args.selector, disk], text=True, timeout=10).strip()
    if selection != expected:
        raise RuntimeError(f'{phase} expected {expected}, obtained {selection}')
    slot, trial, _, _ = selection.split()
    probe_order = getattr(args, 'probe_order', False)
    alternate = int(probe_order and phase in ALT_PROBE_PHASES)
    root = f'/dev/mmcblk{alternate}p{5 if slot == "A" else 7}'
    order = f' virtio_blk.horus_alt_probe={alternate}' if probe_order else ''
    bundle_device = 'virtio-blk-device,drive=bundles'
    if probe_order:
        bundle_device += ',serial=SBK-HORUS-SD'
    log = args.output / (phase + '.serial.log')
    base = [args.qemu, '-cpu', 'cortex-a57', '-m', '256', '-smp', '4', '-nodefaults', '-nographic',
            '-monitor', 'none', '-serial', 'stdio', '-no-reboot']
    devices = ['-drive', f'if=none,id=flash,format=raw,file={disk}',
               '-device', 'virtio-blk-device,drive=flash,serial=SBK-HORUS-LAB',
               '-drive', f'if=none,id=bundles,format=raw,readonly=on,file={args.bundles}',
               '-device', bundle_device,
               '-netdev', 'user,id=lan', '-device', 'virtio-net-device,netdev=lan']
    bootargs = f'console=ttyAMA0 root={root} rootfstype=squashfs ro rdinit=/init sbk.slot={slot} sbk.trial={trial}{order}'
    if signed:
        bootargs += ' earlycon'
    ramdisk = initramfs(args, port, phase, request)
    machine = [*base, '-machine', 'virt,gic-version=3']
    if signed:
        with tempfile.TemporaryDirectory(prefix='signed-fit-', dir=args.output) as tmp:
            work = Path(tmp) / phase
            fit, control, source = recovery_fit.prepare(args, base, devices, ramdisk, bootargs, work)
            if phase in ('recovery-clean-arm', B0_BOOTSTRAP_PHASE + '-interrupt'):
                unsigned = work / 'unsigned.itb'
                recovery_fit.invoke([args.recovery_mkimage, '-f', source, unsigned])
                reject_log = args.output / (phase + '-unsigned-fit.serial.log' if b0_bootstrap
                                            else 'recovery-unsigned-fit.serial.log')
                recovery_fit.boot(recovery_fit.firmware_command(args, base, unsigned, control), reject_log, reject=True)
                wrong = work / 'wrong-key.itb'
                recovery_fit.invoke([args.recovery_mkimage, '-f', source, '-k', args.recovery_untrusted_keys, wrong])
                reject_log = args.output / (phase + '-wrong-signer.serial.log' if b0_bootstrap
                                            else 'recovery-wrong-signer.serial.log')
                recovery_fit.boot(recovery_fit.firmware_command(args, base, wrong, control), reject_log, reject=True)
            recovery_fit.boot([*recovery_fit.firmware_command(args, base, fit, control), *devices], log)
    else:
        with log.open('xb') as output:
            command = [*machine, '-kernel', args.kernel, '-initrd', ramdisk, '-append', bootargs, *devices]
            subprocess.run(command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT, check=True, timeout=460)
    serial = log.read_text(errors='replace')
    if phase.startswith('recovery-a-unconfirmed-'):
        if not observed_recovery_retry(serial):
            raise RuntimeError(f'{phase} did not exercise automatic refusal and retry, see {log}')
    elif not re.search(rf'HORUS_PHASE_RESULT {phase} 0\b', serial):
        raise RuntimeError(f'{phase} failed, see {log}')
    if phase.startswith('recovery-') and ('HORUS_RECOVERY_AUTHORITY_FROM_FIT' not in serial or
                                        'sha256,rsa2048:recovery+' not in serial):
        raise RuntimeError(f'{phase} did not boot from a verified recovery FIT, see {log}')
    if b0_bootstrap and ('HORUS_B0_OWNER_FROM_FIT' not in serial or 'sha256,rsa2048:recovery+' not in serial):
        raise RuntimeError(f'{phase} did not boot the B0 owner from a verified FIT, see {log}')
    if probe_order:
        archive = re.search(rf'HORUS_ARCHIVE_MEDIA mmcblk{alternate}p10 (\d+):(\d+) mmcblk{1 - alternate} SD\b', serial)
        if not archive or (int(archive[2]) >= 32768) != bool(alternate):
            raise RuntimeError(f'{phase} did not exercise the requested probe order, see {log}')
    print(f'{phase}: selected {selection} and passed', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ('qemu', 'kernel', 'selector', 'busybox', 'disk', 'bundles', 'output'):
        parser.add_argument('--' + field, required=True, type=Path)
    parser.add_argument('--scenario', choices=tuple(PHASES), action='append')
    parser.add_argument('--probe-order', action='store_true', help='Alternate the fixture eMMC and data SD device identities')
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.disk = args.disk.resolve(strict=True)
    args.bundles = args.bundles.resolve(strict=True)
    if not args.disk.is_file() or args.disk.stat().st_size != DISK_BYTES or not args.bundles.is_file():
        raise ValueError('Expected regular VMware fixture images and an exact 256 MB GPT model')
    args.output.mkdir(mode=0o700)
    with ntp_fixture() as port:
        for scenario in args.scenario or ('rollback', 'b8'):
            disk = args.output / (scenario + '.img')
            with args.disk.open('rb') as source, disk.open('xb') as target:
                shutil.copyfileobj(source, target)
            os.chmod(disk, 0o600)
            for phase, expected in PHASES[scenario]:
                boot(args, port, disk, phase, expected)


if __name__ == '__main__':
    main()
