#!/bin/sh
set -eu
target="$1"
test -L "$target/etc/machine-id"
test "$(readlink "$target/etc/machine-id")" = /data/os/machine-id
test -z "$(find "$target/etc/ssh" -name 'ssh_host_*_key' -print)"
# mkusers has finished in this filesystem copy. Templates contain only locked
# credentials, never a password/hash provisioned on a board.
for name in passwd shadow; do
    test -f "$target/etc/$name" && test ! -L "$target/etc/$name"
    template="$target/usr/share/sbk-edge/$name-template"
    test ! -L "$template"
    cp "$target/etc/$name" "$template"
    mode=0644
    test "$name" != shadow || mode=0600
    chmod "$mode" "$template"
    rm "$target/etc/$name"
    ln -s "/data/os/console-auth/$name" "$target/etc/$name"
done
awk -F: '$2!="*" && $2!="!" && $2!="!*" { bad=1 } END { exit bad }' "$target/usr/share/sbk-edge/shadow-template"
