#!/bin/sh
set -eu
b=/bin/busybox
$b mount -t proc proc /proc
$b mount -t sysfs sysfs /sys
$b mount -t devtmpfs devtmpfs /dev 2>/dev/null || [ -c /dev/console ]
exec </dev/console >/dev/console 2>&1
trap 'printf "{\"event\":\"uboot_gateway_startup_failure\"}\n"' EXIT
for list in /etc/sbk-mtd-required /etc/sbk-install-modules; do
    while IFS= read -r module; do
        case "$module" in ''|*[!A-Za-z0-9_]*) exit 2 ;; esac
        $b insmod "/modules/$module.ko"
    done < "$list"
done
$b hwclock -s -u -f /dev/rtc0
[ "$($b date +%s)" -ge 1790000000 ]
slot=$($b cat /etc/sbk-slot)
case "$slot" in A) root=/dev/vdb; other=/dev/vdc ;; B) root=/dev/vdc; other=/dev/vdb ;; *) exit 2 ;; esac
[ "$($b tr ' ' '\n' < /proc/cmdline | $b sed -n 's/^rauc.slot=//p')" = "$slot" ]
for pair in vdb:A vdc:B vdd:journal vde:payload; do
    device=${pair%:*}; expected=${pair#*:}
    serial=/sys/class/block/$device/serial
    [ -f "$serial" ] || serial=/sys/class/block/$device/device/serial
    [ "$($b cat "$serial")" = "SBKLAB-$expected" ]
done
$b blockdev --setro "$root"
$b blockdev --setrw "$other"
[ "$($b blockdev --getro "$root")" = 1 ]
[ "$($b blockdev --getro "$other")" = 0 ]
$b mount -t tmpfs -o size=8m,mode=0755 tmpfs /run
$b mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
$b mount -t ext4 -o rw /dev/vdd /state
[ -d /state/nor-guard ] || $b mkdir -m 0700 /state/nor-guard
$b mount -t ext4 -o ro,noload /dev/vde /payload
# Both jobs live on the same immutable, serial-checked payload volume. The
# policy bind avoids embedding mutually dependent rootfs hashes in A and B.
if [ -f /etc/sbk-preconfirm-lab.json ]; then
    job=$(/bin/python3 -B /lab/tests/integration/gateway_preconfirm_recovery.py --job)
elif [ -f /payload/startup-fault.json ]; then
    job=$(/bin/python3 -B /lab/tests/integration/gateway_generation_fallback.py --job)
else
    case "$slot" in A) job=1 ;; B) job=2 ;; esac
fi
$b mount --bind "/payload/job-$job" /bundle
$b mount --bind /bundle/policy.json /etc/sbk-install-policy.json
$b chmod 0600 /dev/mtd0
$b mkdir -p /dev/mapper /dev/pts
[ -c /dev/mapper/control ] || $b mknod /dev/mapper/control c 10 236
$b mount -t devpts -o newinstance,mode=0600,ptmxmode=0666 devpts /dev/pts
$b ip link set lo up
/bin/boot-source-probe /etc/sbk-boot-source.json
if [ -f /etc/sbk-preconfirm-lab.json ] || [ -f /payload/startup-fault.json ]; then
    fixture=/lab/tests/integration/gateway_generation_fallback.py
    [ ! -f /etc/sbk-preconfirm-lab.json ] || fixture=/lab/tests/integration/gateway_preconfirm_recovery.py
    fixture_status=0
    /bin/python3 -B "$fixture" --startup || fixture_status=$?
    case "$fixture_status" in
        0) ;;
        75)
            $b sync
            $b umount /etc/sbk-install-policy.json
            $b umount /bundle
            $b umount /payload
            $b umount /state
            trap - EXIT
            $b poweroff -f
            exit 1
            ;;
        *) exit "$fixture_status" ;;
    esac
fi
if [ -f /etc/sbk-preconfirm-lab.json ]; then
    /bin/python3 -B /lab/tests/integration/gateway_image_boot.py --qemu --preconfirm-recovery-lab
else
    /bin/python3 -B /lab/tests/integration/gateway_image_boot.py --qemu
fi
macs=
count=0
for path in /sys/class/net/*; do
    [ "${path##*/}" = lo ] && continue
    address=$($b cat "$path/address")
    case "$address" in 52:54:00:ab:00:01|52:54:00:ab:00:02) ;; *) exit 2 ;; esac
    [ -z "$macs" ] || macs="$macs,"
    macs="$macs\"$address\""; count=$((count + 1))
done
[ "$count" -eq 2 ]
boot=$($b cat /proc/sys/kernel/random/boot_id)
mem=$($b awk '/^MemTotal:/ { print $2 }' /proc/meminfo)
printf '{"event":"uboot_generation_boot_complete","slot":"%s","boot":"%s","memtotal_kib":%s,"macs":[%s],"production_admission":false}\n' "$slot" "$boot" "$mem" "$macs"
$b sync
$b umount /etc/sbk-install-policy.json
$b umount /bundle
$b umount /payload
$b umount /state
trap - EXIT
$b poweroff -f
