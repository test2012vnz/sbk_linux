#!/bin/sh
set -eu
slot=
trial=
for argument in $(cat /proc/cmdline); do
    case "$argument" in
        sbk.slot=A|sbk.slot=B) slot=${argument#*=} ;;
        sbk.trial=0|sbk.trial=1) trial=${argument#*=} ;;
    esac
done
test -n "$slot" && test -n "$trial" || {
    echo "Missing Horus A/B boot context" >&2
    exit 1
}
# An upgrade SD card can carry its own GPT with a misc label. Accept only the
# eMMC partition 3 that starts at the expected sector, and refuse ambiguity.
device=
for candidate in $(/usr/sbin/blkid -t PARTLABEL=misc -o device || true); do
    case "$candidate" in /dev/mmcblk[0-9]p3) ;; *) continue ;; esac
    candidate_name=${candidate#/dev/}
    test "$(cat "/sys/class/block/$candidate_name/../device/type" 2>/dev/null || true)" = MMC || continue
    test "$(cat "/sys/class/block/$candidate_name/start" 2>/dev/null || true)" = 32768 || continue
    if test -n "$device"; then
        echo "Ambiguous Horus misc partition" >&2
        exit 1
    fi
    device=$candidate
done
test -n "$device" || {
    echo "Horus misc partition not found on eMMC" >&2
    exit 1
}
name=${device#/dev/}
test "$(cat "/sys/class/block/$name/start")" = 32768
test "$(cat "/sys/class/block/$name/../device/type")" = MMC
if [ "$slot" = A ]; then root_part=5; else root_part=7; fi
root_device="${name%p3}p$root_part"
root_devno=$(cat "/sys/class/block/$root_device/dev")
awk -v device="$root_devno" '$5 == "/" && $3 == device { found=1 } END { exit !found }' /proc/self/mountinfo
exec /usr/libexec/sbk-edge/horus-boot-state "$device" "$slot" "$trial" "$@"
