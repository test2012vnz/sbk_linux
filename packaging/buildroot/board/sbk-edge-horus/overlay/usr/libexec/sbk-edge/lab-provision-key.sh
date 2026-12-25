#!/bin/sh
set -eu
. /usr/libexec/sbk-edge/lab-common.sh
test -e "$lab_policy" || exit 0
lab_load
lab_runtime
lab_owned || exit 0
. /usr/libexec/sbk-edge/auth-state.sh
sbk_auth_validate
source="$lab_templates/authorized_key"
destination=/data/os/console-auth/lab-authorized_keys
test -f "$source" && test ! -L "$source"
if test -e "$destination" || test -L "$destination"; then
    test -f "$destination" && test ! -L "$destination"
    test "$(stat -c '%u:%g:%a' "$destination")" = 0:0:644
    cmp -s "$source" "$destination" || {
        echo 'SBK lab: existing lab authorization differs; maintenance required.' >&2
        exit 1
    }
else
    # Separate root-owned public authorization; never read/overwrite the user's
    # writable authorized_keys as root. Both files are accepted by sshd.
    temporary=$(mktemp /data/os/console-auth/.lab-key.XXXXXX)
    trap 'rm -f "$temporary"' EXIT
    cat "$source" > "$temporary"
    chmod 0644 "$temporary"
    mv -T "$temporary" "$destination"
    trap - EXIT
    sync
fi
