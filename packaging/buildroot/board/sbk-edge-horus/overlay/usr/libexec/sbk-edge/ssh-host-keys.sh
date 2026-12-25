#!/bin/sh
set -eu
mountpoint -q /data
umask 077
for kind in ed25519 rsa; do
    key="/data/os/ssh/ssh_host_$kind"
    key="$key""_key"
    test ! -L "$key"
    if test ! -e "$key"; then
        ssh-keygen -q -t "$kind" -N '' -f "$key"
    fi
    test -s "$key"
done
if test -f /etc/sbk-edge/lab-network.policy; then
    . /usr/libexec/sbk-edge/lab-common.sh
    lab_load
    lab_runtime
    public="$lab_run/ssh_host_ed25519_key.pub"
    temporary=$(mktemp "$lab_run/.host-public.XXXXXX")
    trap 'rm -f "$temporary"' EXIT
    ssh-keygen -y -P '' -f /data/os/ssh/ssh_host_ed25519_key > "$temporary"
    chmod 0644 "$temporary"
    mv -T "$temporary" "$public"
    trap - EXIT
    if test -c /dev/ttyFIQ0; then
        printf 'SBK LAB SSH HOSTKEY ' > /dev/ttyFIQ0
        ssh-keygen -lf "$public" > /dev/ttyFIQ0
    fi
fi
