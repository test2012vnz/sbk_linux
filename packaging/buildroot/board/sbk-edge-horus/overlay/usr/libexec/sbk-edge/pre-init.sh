#!/bin/sh
set -eu
# Target PID 1 only. Never format, fsck, resize or erase storage.
fail() {
    printf 'SBK pre-init failed: %s\n' "$*" >&2
    printf '%s\n' 'Normal boot is blocked. Retrying by reboot in 300 s; userdata is not reset.' >&2
    # PID 1 stays alive. The vendor sulogin wrapper resumes default.target even
    # when authentication fails, so it cannot be used as this failure path.
    # A transient cause (late eMMC, removed SD card) heals on the next boot; a
    # permanent one reboots every 300 s with the reason on the console instead
    # of hanging an unattended site forever.
    trap - EXIT
    while :; do /bin/busybox sleep 300; /bin/busybox reboot -f; done
}
trap 'fail "unexpected init termination"' EXIT
for utility in stat install mktemp cp tr grep chmod mv rm sync sleep mountpoint mount awk cmp cat; do
    command -v "$utility" >/dev/null 2>&1 || fail "missing required utility: $utility"
done
if test "${1-}" = --check-utilities; then
    trap - EXIT
    exit 0
fi
mountpoint -q /proc || mount -t proc proc /proc || fail 'proc mount'
mountpoint -q /sys || mount -t sysfs sysfs /sys || fail 'sysfs mount'
mountpoint -q /dev || mount -t devtmpfs devtmpfs /dev || fail 'devtmpfs mount'
mount -o remount,ro / || fail 'root read-only remount'
partitions=''
attempt=0
while test "$attempt" -lt 10; do
    # Only an on-board eMMC partition counts. A Rockchip upgrade SD card carries
    # its own GPT with a userdata label and must not make the choice ambiguous.
    partitions=''
    for candidate in $(/usr/sbin/blkid -t PARTLABEL=userdata -o device || true); do
        kind=$(cat "/sys/class/block/${candidate#/dev/}/../device/type" 2>/dev/null || true)
        if test "$kind" = MMC; then partitions="$partitions $candidate"; fi
    done
    test -n "$partitions" && break
    sleep 1
    attempt=$((attempt + 1))
done
set -- $partitions
test "$#" = 1 || fail 'userdata partition absent or ambiguous'
mount -t ext4 -o rw,nosuid,nodev,noexec,noatime,errors=remount-ro "$1" /data || fail 'userdata mount'
test ! -L /data/os || fail 'OS state directory is a symlink'
if test ! -e /data/os; then install -d -m 0755 /data/os; fi
test -d /data/os && test "$(stat -c '%u:%g:%a' /data/os)" = '0:0:755' || fail 'OS state permissions'
. /usr/libexec/sbk-edge/auth-state.sh
sbk_auth_prepare || fail 'console account state'
test ! -L /data/os/machine-id || fail 'machine-id is a symlink'
if test -e /data/os/machine-id; then
    test -f /data/os/machine-id || fail 'machine-id is not a regular file'
    test "$(stat -c '%s' /data/os/machine-id)" = 33 || fail 'machine-id size'
    test "$(stat -c '%u:%g:%a' /data/os/machine-id)" = '0:0:644' || fail 'machine-id permissions'
    grep -Eq '^[0-9a-f]{32}$' /data/os/machine-id || fail 'invalid machine-id'
else
    temporary=$(mktemp /data/os/.machine-id.XXXXXX) || fail 'machine-id temporary file'
    tr -d '-' < /proc/sys/kernel/random/uuid > "$temporary" || fail 'machine-id randomness'
    grep -Eq '^[0-9a-f]{32}$' "$temporary" || fail 'machine-id generation'
    chmod 0644 "$temporary"
    mv "$temporary" /data/os/machine-id
    sync
fi
mount -t tmpfs -o nosuid,nodev,noexec,mode=0755,size=32M tmpfs /var || fail 'volatile var mount'
cp -a /usr/share/sbk-edge/var-template/. /var/ || fail 'volatile var initialization'
test ! -L /data/os/systemd || fail 'systemd state directory is a symlink'
if test ! -e /data/os/systemd; then
    install -d -m 0755 /data/os/systemd
    cp -a /var/lib/systemd/. /data/os/systemd/
fi
test -d /data/os/systemd && test "$(stat -c '%u:%g:%a' /data/os/systemd)" = '0:0:755' || fail 'systemd state permissions'
mount --bind /data/os/systemd /var/lib/systemd || fail 'persistent systemd state'
exec /usr/lib/systemd/systemd
