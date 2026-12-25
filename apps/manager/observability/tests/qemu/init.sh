#!/bin/sh
set -eu
export PATH=/usr/bin:/bin LC_ALL=C TZ=UTC
umask 077
finish() {
    code=$?
    trap - EXIT
    busybox sync
    busybox umount /quota 2>/dev/null || code=1
    busybox umount /data 2>/dev/null || code=1
    echo "OP02_GUEST_EXIT=$code"
    busybox poweroff -f
}
trap finish EXIT
busybox mount -t proc proc /proc
busybox mount -t sysfs sysfs /sys
busybox mount -t devtmpfs devtmpfs /dev 2>/dev/null || test -c /dev/console
exec </dev/console >/dev/console 2>&1
busybox mount -t tmpfs -o size=8m,mode=0755 tmpfs /run
busybox mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
busybox mount -t ext4 -o nodev,nosuid /dev/vdb /data
busybox mount -t ext4 -o nodev,nosuid,noexec /dev/vdc /quota
busybox mkdir -p /data/work /data/reports /quota/events
busybox chown 21001:21001 /data/work /quota/events
busybox chmod 0700 /data/work /quota/events
python3 -B /opt/sbk-op02/collector.py
busybox dmesg > /data/reports/kernel.log
if busybox grep -iE 'oom-kill|out of memory|killed process' /data/reports/kernel.log; then exit 1; fi
