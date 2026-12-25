#!/usr/bin/env bash
# Run the opt-in OP02 quota process fixture in a private mount namespace.
set -euo pipefail

if (( $# != 4 || EUID != 0 )); then
    echo 'usage: sudo unshare --mount --propagation private bash quota_loop_host.sh LAB FIXTURES USER PYTHON_TEST' >&2
    exit 2
fi

lab=$(readlink -f -- "$1")
fixtures=$(readlink -f -- "$2")
test_script=$(readlink -f -- "$4")
test_user=$3
[[ -f "$lab" && -d "$fixtures" && -f "$test_script" ]] || exit 2
id -u "$test_user" >/dev/null

scratch=$(mktemp -d /var/tmp/sbk-op02-quota.XXXXXXXX)
mount_dir=$scratch/mount
backing=$scratch/journal.img
mounted=0
cleanup() {
    local status=$?
    trap - EXIT
    if (( mounted )); then
        umount -- "$mount_dir" || { echo "quota-cleanup: umount failed: $mount_dir" >&2; exit 3; }
    fi
    if mountpoint -q -- "$mount_dir" || [[ -n $(losetup -j "$backing") ]]; then
        echo "quota-cleanup: mount or loop still active: $backing" >&2
        exit 3
    fi
    case "$scratch" in /var/tmp/sbk-op02-quota.*) ;; *) exit 3 ;; esac
    [[ $(readlink -f -- "$scratch") == "$scratch" ]] || exit 3
    rm -rf -- "$scratch"
    echo 'quota-cleanup-ok'
    exit "$status"
}
trap cleanup EXIT

chmod 0711 "$scratch"
mkdir -- "$mount_dir"
truncate -s 16M -- "$backing"
[[ -f "$backing" && ! -L "$backing" && $(readlink -f -- "$backing") == "$backing" ]] || exit 3
mountpoint -q -- "$mount_dir" && exit 3
[[ -z $(losetup -j "$backing") ]] || exit 3
mkfs.ext4 -q -F -- "$backing"
mount -t ext4 -o loop,nosuid,nodev,noexec -- "$backing" "$mount_dir"
mounted=1
loop_device=$(findmnt -n -o SOURCE --target "$mount_dir")
[[ $loop_device == /dev/loop* ]] || exit 3
[[ $(losetup -n -O BACK-FILE -- "$loop_device") == "$backing" ]] || exit 3
[[ $(findmnt -n -o TARGET --target "$mount_dir") == "$mount_dir" ]] || exit 3

install -d -m 0700 -o "$test_user" -g "$test_user" -- "$mount_dir/events"
echo "quota-image=$backing"
echo "quota-loop=$loop_device"
findmnt -n -o TARGET,SOURCE,FSTYPE,OPTIONS --target "$mount_dir"
df -B1 --output=size,used,avail "$mount_dir"
runuser -u "$test_user" -- python3 "$test_script" "$lab" "$fixtures" "$mount_dir/events"
df -B1 --output=size,used,avail "$mount_dir"
