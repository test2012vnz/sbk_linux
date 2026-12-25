#!/bin/sh
set -eu
# Never format storage, replace an identity, or create application config stores.
mountpoint -q /data || { echo 'SBK: userdata is not mounted' >&2; exit 1; }
ensure_dir() {
    test ! -L "$1"
    if test ! -e "$1"; then
        install -d -m "$2" -o "$3" -g "$4" "$1"
    fi
    test -d "$1"
    test "$(stat -c '%u:%g:%a' "$1")" = "$3:$4:$2"
}
ensure_dir /data/os 755 0 0
for name in network-manager chrony ssh; do
    ensure_dir "/data/os/$name" 700 0 0
done
# On factory boot /etc/passwd is published later by console enrollment.
chrony_owner=$(awk -F: '$1 == "chrony" && $3 ~ /^[1-9][0-9]*$/ && $4 ~ /^[1-9][0-9]*$/ { print $3 ":" $4 }' \
    /usr/share/sbk-edge/passwd-template)
case "$chrony_owner" in
    *:*) ensure_dir /data/os/chrony-state 700 "${chrony_owner%:*}" "${chrony_owner#*:}" ;;
    *) exit 1 ;;
esac
ensure_dir /data/os/network-manager/system-connections 700 0 0
ensure_dir /data/identity 700 0 0
ensure_dir /data/maintenance 700 1104 1104
