#!/bin/sh
set -eu
export PATH=/usr/sbin:/usr/bin:/bin LC_ALL=C
umask 077

finish() {
    echo "WAN_LAN_GUEST_EXIT=$?"
    busybox poweroff -f
}
trap finish EXIT

busybox mount -t proc proc /proc
busybox mount -t sysfs sysfs /sys
busybox mount -t devtmpfs devtmpfs /dev 2>/dev/null || [ -c /dev/console ]
exec </dev/console >/dev/console 2>&1
busybox mount -t tmpfs -o size=8m,mode=0755 tmpfs /run
busybox mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
store=/dev/sdb
if [ -f /checkpoint/arm64 ]; then
    [ "$(busybox uname -m)" = aarch64 ]
    store=/dev/vdb
    while IFS= read -r module; do busybox insmod "/modules/$module"; done < /modules/load-order
fi
busybox mount -t ext4 "$store" /store
if [ -f /checkpoint/iec104-archive ]; then
    busybox mount -t ext4 -o nodev,nosuid,noexec /dev/vdc /archive
fi
busybox uname -a

busybox ln -s /fixtures/2 /run/ram-fixtures
hardware=/run/ram-fixtures/lab-2eth.hardware.json
hardware-validate --validate-hardware --hardware-config "$hardware" --profile-256-mib
if [ -f /checkpoint/pty-probe.py ] || [ -x /bin/dv01-rtu-lab ]; then
    busybox mkdir -p /dev/pts
    busybox mount -t devpts -o newinstance,mode=0600,ptmxmode=0666 devpts /dev/pts
fi
if [ -f /checkpoint/pty-probe.py ]; then
    python3 -B /checkpoint/pty-probe.py "$hardware"
fi
if [ -x /bin/dv01-rtu-lab ]; then
    /bin/dv01-rtu-lab check "$hardware"
fi
python3 -B /checkpoint/wan-lan-256mib.py
if [ -f /checkpoint/manager-polling ]; then
    busybox sync
    busybox umount /store
fi
busybox dmesg > /run/kernel.log
if busybox grep -iE 'oom-kill|out of memory|killed process' /run/kernel.log; then
    exit 1
fi
