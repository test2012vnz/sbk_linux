#!/bin/sh
set -eu
b=/bin/busybox
exec </dev/console >/dev/console 2>&1
trap 'printf "{\"event\":\"uboot_gateway_startup_failure\",\"scope\":\"legacy-recovery\"}\n"' EXIT
for list in /etc/sbk-mtd-required /etc/sbk-install-modules; do
    while IFS= read -r module; do
        case "$module" in ''|*[!A-Za-z0-9_]*) exit 2 ;; esac
        $b insmod "/modules/$module.ko"
    done < "$list"
done
$b hwclock -s -u -f /dev/rtc0
slot=$($b cat /etc/sbk-slot)
case "$slot" in A) root=/dev/vdb; other=/dev/vdc ;; B) root=/dev/vdc; other=/dev/vdb ;; *) exit 2 ;; esac
$b blockdev --setro "$root"
$b blockdev --setrw "$other"
[ "$($b blockdev --getro "$root")" = 1 ]
[ "$($b blockdev --getro "$other")" = 0 ]
for pair in vdb:A vdc:B vdd:journal vde:payload; do
    device=${pair%:*}; expected=${pair#*:}
    serial=/sys/class/block/$device/serial
    [ -f "$serial" ] || serial=/sys/class/block/$device/device/serial
    [ "$($b cat "$serial")" = "SBKLAB-$expected" ]
done
$b mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
$b mount -t ext4 -o rw /dev/vdd /state
[ -d /state/nor-guard ] || $b mkdir -m 0700 /state/nor-guard
$b mount -t ext4 -o ro,noload /dev/vde /payload
case "$slot" in A) job=1 ;; B) job=2 ;; esac
$b mount --bind "/payload/job-$job" /bundle
$b mount --bind /bundle/policy.json /etc/sbk-install-policy.json
$b chmod 0600 /dev/mtd0
$b mkdir -p /dev/mapper /dev/pts
[ -c /dev/mapper/control ] || $b mknod /dev/mapper/control c 10 236
$b mount -t devpts -o newinstance,mode=0600,ptmxmode=0666 devpts /dev/pts
$b ip link set lo up
for path in configs packaging tests/fixtures; do
    $b mount --bind "/lab/$path" "/run/legacy-probe/$path"
    $b mount -o remount,bind,ro "/run/legacy-probe/$path"
done
export PYTHONPATH=/run/legacy-probe/tests/integration:/run/legacy-probe/tests/qemu
/bin/boot-source-probe /etc/sbk-boot-source.json
status=0
/bin/python3 -B /run/legacy-probe/tests/integration/gateway_legacy_recovery.py --startup || status=$?
case "$status" in
    0) /bin/python3 -B /run/legacy-probe/tests/integration/gateway_legacy_recovery.py --gateway ;;
    75) ;;
    *) exit "$status" ;;
esac
$b sync
for path in configs packaging tests/fixtures; do $b umount "/run/legacy-probe/$path"; done
$b umount /etc/sbk-install-policy.json
$b umount /bundle
$b umount /payload
$b umount /state
trap - EXIT
$b poweroff -f
