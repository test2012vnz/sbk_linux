#!/bin/busybox sh
set -eu
export PATH=/bin
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t ext4 /dev/vda /data
mkdir -p /run/history
chmod 0700 /run/history
(
    while true; do
        awk '/^(MemTotal|MemAvailable|SwapTotal):/ { printf "%s%s ", $1, $2 } END { print "" }' /proc/meminfo
        sleep 1
    done
) &
/bin/storage-test media
sync
echo 'CP2 GUEST PASS'
poweroff -f
