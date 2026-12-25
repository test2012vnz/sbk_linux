#!/bin/sh
set -eu
umask 077
. /usr/libexec/sbk-edge/lab-common.sh
lab_load
lab_runtime
mountpoint -q /data
connections=/data/os/network-manager/system-connections
test -d "$connections" && test ! -L "$connections"
test "$(stat -c '%u:%g:%a' "$connections")" = 0:0:700
rm -f "$lab_run/network-ready"
marker="$connections/.sbk-lab-policy"
if test -e "$marker" || test -L "$marker"; then
    test -f "$marker" && test ! -L "$marker"
    if test "$(stat -c '%u:%g:%a' "$marker")" != 0:0:600 ||
       test "$(cat "$marker")" != "$lab_hash"; then
        echo 'SBK lab: existing policy differs; preserved, maintenance required.' >&2
        exit 0
    fi
    # NM may save a connection timestamp; other changes are user configuration.
    lab_ports | while IFS='|' read -r tag id interface identity metric filename; do
        file="$connections/$filename"
        test -f "$file" && test ! -L "$file"
        test "$(stat -c '%u:%g:%a' "$file")" = 0:0:600
        sed '/^timestamp=[0-9][0-9]*$/d' "$file" > "$lab_run/check-profile"
        cmp -s "$lab_run/check-profile" "$lab_templates/$filename" || exit 1
    done || {
        rm -f "$lab_run/check-profile"
        echo 'SBK lab: connection was changed; preserved, maintenance required.' >&2
        exit 0
    }
    rm -f "$lab_run/check-profile"
    expected=$(lab_ports | wc -l)
    actual=$(find "$connections" -mindepth 1 -maxdepth 1 | wc -l)
    if test "$actual" -ne "$((expected + 1))"; then
        echo 'SBK lab: other connections exist; preserved, lab access not applied.' >&2
        exit 0
    fi
else
    if test -n "$(find "$connections" -mindepth 1 -maxdepth 1 -print -quit)"; then
        echo 'SBK lab: existing connections preserved; lab defaults not applied.' >&2
        exit 0
    fi
    stage=$(mktemp -d /data/os/network-manager/.sbk-lab-connections.XXXXXX)
    cleanup() {
        case "$stage" in /data/os/network-manager/.sbk-lab-connections.*)
            test ! -L "$stage" && rm -rf -- "$stage" ;; esac
    }
    trap cleanup EXIT
    chmod 0700 "$stage"
    lab_ports | while IFS='|' read -r tag id interface identity metric filename; do
        test -f "$lab_templates/$filename" && test ! -L "$lab_templates/$filename"
        install -m 0600 "$lab_templates/$filename" "$stage/$filename"
    done
    printf '%s\n' "$lab_hash" > "$stage/.sbk-lab-policy"
    chmod 0600 "$stage/.sbk-lab-policy"
    # rename() replaces only the empty directory; a nonempty destination fails.
    mv -T "$stage" "$connections"
    trap - EXIT
    sync
fi
temporary=$(mktemp "$lab_run/.network-ready.XXXXXX")
printf '%s\n' "$lab_hash" > "$temporary"
chmod 0644 "$temporary"
mv -T "$temporary" "$lab_run/network-ready"
echo 'SBK lab: network defaults ready; NetworkManager owns DHCP.'
