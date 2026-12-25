#!/bin/sh
set -eu
b=/bin/busybox
$b mount -t proc proc /proc
$b mount -t sysfs sysfs /sys
$b mount -t devtmpfs devtmpfs /dev 2>/dev/null || [ -c /dev/console ]
exec </dev/console >/dev/console 2>&1
slot=$($b cat /etc/sbk-slot)
if [ -f /etc/sbk-mtd-required ]; then
    while IFS= read -r module; do
        case "$module" in ''|*[!A-Za-z0-9_]*) exit 2 ;; esac
        $b insmod "/modules/$module.ko"
    done < /etc/sbk-mtd-required
    printf '{"event":"uboot_linux_mtd","slot":"%s","devices":[' "$slot"
    separator=
    count=0
    for path in /sys/class/mtd/mtd[0-9]*; do
        [ -d "$path" ] || continue
        entry=${path##*/}
        case "${entry#mtd}" in ''|*[!0-9]*) continue ;; esac
        name=$($b cat "$path/name")
        type=$($b cat "$path/type")
        case "$name$type" in ''|*[!A-Za-z0-9._-]*) exit 2 ;; esac
        size=$($b cat "$path/size")
        erase=$($b cat "$path/erasesize")
        dev=$($b cat "$path/dev")
        printf '%s{"name":"%s","type":"%s","size":%s,"erase_size":%s,"device":"%s","major_minor":"%s"}' "$separator" "$name" "$type" "$size" "$erase" "${path##*/}" "$dev"
        separator=,
        count=$((count + 1))
        [ "$count" -le 16 ]
    done
    printf ']}\n'
    [ "$count" -gt 0 ]
fi
if [ -f /etc/sbk-boot-source.json ]; then
    /bin/boot-source-probe /etc/sbk-boot-source.json
fi
cmd_slot=$($b tr ' ' '\n' < /proc/cmdline | $b sed -n 's/^rauc.slot=//p')
[ "$slot" = "$cmd_slot" ]
case "$slot" in A|B) ;; *) exit 2 ;; esac
root_id=$($b awk '$5 == "/" { print $3; exit }' /proc/self/mountinfo)
device=$($b readlink -f "/sys/dev/block/$root_id")
root_name=${device##*/}
if [ -f "/sys/class/block/$root_name/serial" ]; then
    serial=$($b cat "/sys/class/block/$root_name/serial")
else
    serial=$($b cat "/sys/class/block/$root_name/device/serial")
fi
[ "$serial" = "SBKLAB-$slot" ]
mem=$($b awk '/^MemTotal:/ { print $2 }' /proc/meminfo)
[ "$mem" -ge 196608 ] && [ "$mem" -le 262144 ]
boot=$($b cat /proc/sys/kernel/random/boot_id)
if [ -f /etc/sbk-env-tools-required ] || [ -f /etc/sbk-rauc-readonly ] || [ -f /etc/sbk-nor-guard-lab ]; then
    $b mount -t tmpfs -o size=2m,mode=0711 tmpfs /run
fi
if [ -f /etc/sbk-env-tools-required ]; then
    expected_order='B A'
    if [ -f /etc/sbk-nor-guard-lab ] && [ "$slot" = A ]; then expected_order='A B'; fi
    [ "$(/bin/fw_printenv -c /etc/fw_env.config -l /run -n BOOT_ORDER)" = "$expected_order" ]
    environment=$(/bin/fw_printenv -c /etc/fw_env.config -l /run)
    trial=false
    if printf '%s\n' "$environment" | $b grep -q '^SBK_TRIAL_GENERATION='; then trial=true; fi
    unset environment
    wrote=false
    if [ "$slot" = B ] && [ "$trial" = false ]; then
        printf 'SBK_LAB_MARKER %s\n' "$boot" > /run/marker.transaction
        /bin/fw_setenv -c /etc/fw_env.config -l /run -s /run/marker.transaction
        wrote=true
    fi
    marker=$(/bin/fw_printenv -c /etc/fw_env.config -l /run -n SBK_LAB_MARKER)
    [ "${#marker}" -eq 36 ]
    case "$marker" in *[!0-9a-f-]*) exit 2 ;; esac
    if [ "$wrote" = true ]; then [ "$marker" = "$boot" ]; fi
    /bin/boot-source-probe /etc/sbk-boot-source.json > /run/post-reader.json
    printf '{"event":"uboot_env_tools","slot":"%s","marker":"%s","wrote":%s,"post_reader_verified":true,"counter_write":false,"install_authority":false}\n' "$slot" "$marker" "$wrote"
fi
if [ -f /etc/sbk-rauc-readonly ]; then
    /bin/sh /bin/rauc-readonly-lab.sh
fi
if [ -f /etc/sbk-nor-guard-lab ]; then
    $b chmod 0600 /dev/mtd0
    serial_file=/sys/class/block/vdd/serial
    [ -f "$serial_file" ] || serial_file=/sys/class/block/vdd/device/serial
    [ "$(/bin/busybox cat "$serial_file")" = SBKLAB-journal ]
    $b mount -t ext4 -o rw /dev/vdd /state
    if ! /bin/boot-effect-lab; then
        for log in /run/guard-*.log; do [ ! -f "$log" ] || $b head -c 8192 "$log"; done
        printf '{"event":"uboot_guard_failure"}\n'
        exit 2
    fi
    if [ -f /etc/sbk-rauc-guard-required ]; then
        if ! /bin/rauc-effect-lab; then
            for log in /run/rauc-gate/*/*.log /run/guard-*.log; do [ ! -f "$log" ] || $b head -c 8192 "$log"; done
            printf '{"event":"uboot_rauc_effect_failure"}\n'
            exit 2
        fi
    fi
    $b sync
    $b umount /state
fi
macs=
count=0
for path in /sys/class/net/*; do
    [ "${path##*/}" = lo ] && continue
    address=$($b cat "$path/address")
    case "$address" in 52:54:00:ab:00:01|52:54:00:ab:00:02) ;; *) exit 2 ;; esac
    [ -z "$macs" ] || macs="$macs,"
    macs="$macs\"$address\""
    count=$((count + 1))
done
[ "$count" -eq 2 ]
printf '{"event":"uboot_linux_slot","slot":"%s","cmd_slot":"%s","root":"%s","serial":"%s","boot":"%s","memtotal_kib":%s,"macs":[%s]}\n' "$slot" "$cmd_slot" "$root_name" "$serial" "$boot" "$mem" "$macs"
$b sync
if [ "$slot" = B ]; then
    # LAB trial intentionally never confirms. Real bootloader must exhaust it.
    $b reboot -f
else
    $b poweroff -f
fi
