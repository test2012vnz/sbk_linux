#!/bin/sh
set -eu
. /usr/libexec/sbk-edge/lab-common.sh
test -e "$lab_policy" || exit 0
lab_load
lab_runtime
exec 9>"$lab_run/listen.lock"
attempt=0
until flock -n 9; do
    attempt=$((attempt + 1))
    test "$attempt" -lt 10 || exit 1
    sleep 1
done
temporary=$(mktemp "$lab_run/.listen.XXXXXX")
trap 'rm -f "$temporary" "$temporary.addresses" "$temporary.raw"' EXIT
printf '%s\n' '# Generated lab bindings; loopback stays in the main config.' > "$temporary"
if lab_owned; then
    low=$(awk -F'|' '$1=="MANAGEMENT" {print $3}' "$lab_policy")
    high=$(awk -F'|' '$1=="MANAGEMENT" {print $4}' "$lab_policy")
    : > "$temporary.addresses"
    valid=1
    lab_ports | while IFS='|' read -r tag id interface identity metric filename; do
        active=$(timeout 3 nmcli -g GENERAL.CON-UUID device show "$interface") || exit 1
        test "$active" = "$identity" || continue
        timeout 3 nmcli -g IP4.ADDRESS device show "$interface" > "$temporary.raw" || exit 1
        awk -v low="$low" -v high="$high" '
            NF {
                if (++count>8 || split($0, cidr, "/")!=2 || cidr[2]!~/^[0-9]+$/ || cidr[2]>32) exit 1
                if (split(cidr[1], p, ".")!=4) exit 1
                n=0
                for (i=1;i<=4;i++) { if(p[i]!~/^[0-9]+$/ || p[i]>255) exit 1; n=n*256+p[i] }
                if(n<low || n>high) exit 1
                printf "ListenAddress %d.%d.%d.%d\n",p[1],p[2],p[3],p[4]
            }' "$temporary.raw" >> "$temporary.addresses" || exit 1
    done || valid=0
    if test "$valid" = 1; then
        sort -u "$temporary.addresses" >> "$temporary"
    else
        echo 'SBK lab: IP query/allowlist failed; only loopback SSH retained.' >&2
    fi
fi
chmod 0644 "$temporary"
changed=1
if test -f "$lab_run/sshd-listen.conf" && cmp -s "$temporary" "$lab_run/sshd-listen.conf"; then
    changed=0
else
    mv -T "$temporary" "$lab_run/sshd-listen.conf"
fi
if test "${1-}" = --event && test "$changed" = 1; then
    # The dispatcher must not wait for a job that can itself depend on NM.
    systemctl --no-block reload-or-restart sshd.service
    if test -c /dev/ttyFIQ0; then
        printf 'SBK LAB SSH bindings:\n' > /dev/ttyFIQ0
        grep '^ListenAddress ' "$lab_run/sshd-listen.conf" > /dev/ttyFIQ0 || true
    fi
fi
