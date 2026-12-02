#!/bin/sh
set -eu
b=/bin/busybox
$b mount -t proc proc /proc
$b mount -t sysfs sysfs /sys
$b mount -t devtmpfs devtmpfs /dev 2>/dev/null || [ -c /dev/console ]
exec </dev/console >/dev/console 2>&1
for list in /etc/sbk-mtd-required /etc/sbk-install-modules; do
    while IFS= read -r module; do
        case "$module" in ''|*[!A-Za-z0-9_]*) exit 2 ;; esac
        $b insmod "/modules/$module.ko"
    done < "$list"
done
$b hwclock -s -u -f /dev/rtc0
[ "$($b date +%s)" -ge 1790000000 ]
slot=$($b cat /etc/sbk-slot)
case "$slot" in A|B) ;; *) exit 2 ;; esac
[ -f /etc/sbk-trial-mode ] || [ "$slot" = A ]
[ "$($b tr ' ' '\n' < /proc/cmdline | $b sed -n 's/^rauc.slot=//p')" = "$slot" ]
for pair in vdb:A vdc:B vdd:journal vde:payload; do
    device=${pair%:*}; expected=${pair#*:}
    serial=/sys/class/block/$device/serial
    [ -f "$serial" ] || serial=/sys/class/block/$device/device/serial
    [ "$($b cat "$serial")" = "SBKLAB-$expected" ]
done
[ "$($b cat /sys/class/block/vdb/ro)" = 1 ]
[ "$slot" != A ] || [ "$($b cat /sys/class/block/vdc/ro)" = 0 ]
run_mode=0700
[ ! -f /etc/sbk-trial-mode ] || run_mode=0711
run_size=2m
if [ -f /etc/sbk-gateway-boot.json ]; then run_mode=0755; run_size=8m; fi
$b mount -t tmpfs -o "size=$run_size,mode=$run_mode" tmpfs /run
$b mount -t ext4 -o rw /dev/vdd /state
[ -d /state/nor-guard ] || $b mkdir -m 0700 /state/nor-guard
$b mount -t ext4 -o ro,noload /dev/vde /bundle
$b chmod 0600 /dev/mtd0
$b mkdir -p /dev/mapper
[ -c /dev/mapper/control ] || $b mknod /dev/mapper/control c 10 236
/bin/boot-source-probe /etc/sbk-boot-source.json
if [ -f /etc/sbk-gateway-boot.json ]; then
    $b chmod 0755 /state
    $b mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
    $b mkdir -p /dev/pts
    $b mount -t devpts -o newinstance,mode=0600,ptmxmode=0666 devpts /dev/pts
    $b ip link set lo up
    if ! /bin/python3 -B /lab/tests/integration/gateway_image_boot.py --qemu > /run/trial-result.json; then
        printf '{"event":"uboot_gateway_startup_failure"}\n'
        exit 2
    fi
    $b cat /run/trial-result.json
else
if [ ! -f /state/nor-guard/signed-install-receipt.json ]; then
if ! /bin/rauc-install-lab; then
    for log in /run/rauc-gate/*/*.log; do [ ! -f "$log" ] || $b head -c 16384 "$log"; done
    printf '{"event":"uboot_signed_install_failure"}\n'
    exit 2
fi
fi
if [ -f /etc/sbk-trial-mode ]; then
    if ! /bin/rauc-trial-lab > /run/trial-result.json; then
        for log in /run/rauc-gate/*/*.log /run/guard-*.log; do [ ! -f "$log" ] || $b head -c 16384 "$log"; done
        printf '{"event":"uboot_installed_trial_failure"}\n'
        exit 2
    fi
    $b cat /run/trial-result.json
fi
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
printf '{"event":"uboot_signed_install_boot","slot":"%s","boot":"%s","memtotal_kib":%s,"utc_seconds":%s,"macs":[%s]}\n' "$slot" "$boot" "$mem" "$($b date +%s)" "$macs"
$b sync
$b umount /bundle
$b umount /state
if [ -f /run/trial-result.json ] && $b grep -Eq '"phase":"(activated|probation-failed)"' /run/trial-result.json; then
    $b reboot -f
fi
$b poweroff -f
