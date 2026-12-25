#!/bin/sh
set -eu
case " $(cat /proc/cmdline) " in
    *" sbk.trial=1 "*) ;;
    *) exit 0 ;;
esac
# The unit reboots on failure so U-Boot can select the next attempt.
# journald is volatile, so the reason goes to the console (the unit sends stderr
# there) and to a small record on /data that survives the reboot.
record=/data/os/boot-health.last
fail() {
    printf 'horus-boot-health: %s\n' "$*" >&2
    if /usr/bin/mountpoint -q /data; then
        read -r uptime _ < /proc/uptime || uptime=unknown
        { printf 'reason=%s\nuptime=%s\n' "$*" "$uptime" > "$record.tmp" &&
            mv "$record.tmp" "$record" && sync; } 2>/dev/null || true
    fi
    exit 1
}
/usr/bin/mountpoint -q /data || fail 'data is not mounted'
test ! -e /data/os/horus-lab-reject-trial ||
    fail 'LAB reject marker /data/os/horus-lab-reject-trial is present'
awk '$2 == "/" && $3 == "squashfs" && $4 ~ /(^|,)ro(,|$)/ { found=1 } END { exit !found }' /proc/mounts ||
    fail 'root is not a read-only squashfs'
/usr/bin/systemctl is-active --quiet sbk-data.service || fail 'sbk-data.service is not active'
/usr/bin/systemctl is-active --quiet NetworkManager.service || fail 'NetworkManager.service is not active'
/usr/sbin/horus-bootctl confirm || fail 'horus-bootctl confirm failed'
rm -f "$record" "$record.tmp"
