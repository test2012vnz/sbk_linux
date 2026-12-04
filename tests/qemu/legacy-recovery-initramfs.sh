#!/bin/busybox sh
set -eu
b=/bin/busybox
$b mount -t proc proc /proc
$b mount -t sysfs sysfs /sys
$b mount -t devtmpfs devtmpfs /dev 2>/dev/null || [ -c /dev/console ]
exec </dev/console >/dev/console 2>&1
slot=$($b tr ' ' '\n' </proc/cmdline | $b sed -n 's/^rauc.slot=//p')
case "$slot" in A) root=/dev/vdb ;; B) root=/dev/vdc ;; *) exit 2 ;; esac
attempt=0
while [ ! -b "$root" ]; do
    attempt=$((attempt + 1)); [ "$attempt" -le 50 ] || exit 2
    $b sleep 0.1
done
$b mount -t ext4 -o ro,noload "$root" /newroot
$b mount -t tmpfs -o size=8m,mode=0755 tmpfs /newroot/run
$b mkdir /newroot/run/legacy-probe
$b cp -a /probe/. /newroot/run/legacy-probe/
$b mount -o bind /newroot/run/legacy-probe /newroot/run/legacy-probe
$b mount -o remount,bind,ro /newroot/run/legacy-probe
for path in dev proc sys; do $b mount --move "/$path" "/newroot/$path"; done
exec $b switch_root /newroot /bin/busybox sh /run/legacy-probe/legacy-recovery-init.sh
