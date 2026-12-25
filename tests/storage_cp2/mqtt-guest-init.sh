#!/bin/busybox sh
set -eu
export PATH=/bin
export LD_LIBRARY_PATH=/lib
/bin/busybox ln -s busybox /bin/sh
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
partuuid=
for arg in $(/bin/busybox cat /proc/cmdline); do
    case "$arg" in
        sbk.fixture_utc=*) /bin/busybox date -u -s "@${arg#*=}" ;;
        sbk.sd_partuuid=*) partuuid=${arg#*=} ;;
    esac
done
mount -t ext4 /dev/vda /data
mkdir -m 0700 -p /run/history
ip addr add 10.0.2.15/24 dev eth0
ip link set eth0 up
(
    while true; do
        awk '/^(MemTotal|MemAvailable|SwapTotal):/ { printf "%s%s ", $1, $2 } END { print "" }' /proc/meminfo
        sleep 1
    done
) &
if test -n "$partuuid"; then
    mkdir -p /dev/disk/by-partuuid
    expected=/dev/disk/by-partuuid/$partuuid
    (
        for attempt in $(/bin/busybox seq 1 20); do
            for partition in /dev/vd[b-z]1; do
                test -b "$partition" || continue
                actual=$(/bin/blkid -s PARTUUID -o value "$partition") || continue
                if test "$actual" = "$partuuid"; then
                    test "$(/bin/blkid -s TYPE -o value "$partition")" = ext4 || exit 1
                    /bin/busybox ln -s "$partition" "$expected"
                    printf 'CP2 SD PARTUUID %s ext4\n' "$actual"
                    exit 0
                fi
                if test ! -e /run/wrong-sd-seen; then
                    : > /run/wrong-sd-seen
                    printf 'CP2 WRONG_SD DENIED %s\n' "$actual"
                fi
            done
            sleep 1
        done
        exit 1
    ) &
    matcher=$!
    /bin/mqtt-delivery-test 18883 "$expected"
    wait "$matcher"
else
    /bin/mqtt-delivery-test 18883
fi
sync
echo 'CP2 GUEST PASS'
poweroff -f
