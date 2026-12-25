#!/bin/sh
set -eu
board=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
target=$(realpath -e -- "$1")
test "$target" != /
for directory in usr usr/sbin usr/libexec usr/share etc etc/systemd var var/lib; do
    test ! -L "$target/$directory"
done
test ! -L "$target/etc/sbk-edge"
install -d "$target/etc/sbk-edge"
test ! -L "$target/etc/sbk-edge/image-release.json"
release=$(printenv SBK_IMAGE_RELEASE)
test -n "$release"
printf '%s\n' "$release" > "$target/etc/sbk-edge/image-release.json"
chmod 0644 "$target/etc/sbk-edge/image-release.json"
# HGFS/NTFS modes are not Unix policy. Normalize only files owned by this
# overlay; preserve package executables, setuid helpers and private files.
find "$board/overlay" -type f | while IFS= read -r source; do
    relative=${source#"$board/overlay/"}
    destination="$target/$relative"
    parent=$(realpath -e -- "$(dirname -- "$destination")")
    case "$parent/" in "$target/"*) ;; *) exit 1 ;; esac
    test -f "$destination" && test ! -L "$destination"
    mode=0644
    case "$relative" in usr/libexec/sbk-edge/*.sh|etc/NetworkManager/dispatcher.d/90-sbk-lab-ssh) mode=0755 ;; esac
    chmod "$mode" "$destination"
done
test -d "$target/usr/lib/systemd"
install -d "$target/data" "$target/usr/libexec/sbk-edge"
state="$target/var/lib/NetworkManager"
if test -d "$state" && ! test -L "$state"; then rmdir "$state"; fi
ln -snf /data/os/network-manager "$state"
connection_dir="$target/etc/NetworkManager/system-connections"
if test -d "$connection_dir" && ! test -L "$connection_dir"; then rmdir "$connection_dir"; fi
ln -snf /data/os/network-manager/system-connections "$connection_dir"
ln -snf /run/NetworkManager/resolv.conf "$target/etc/resolv.conf"
rm -f "$target/etc/machine-id" "$target/var/lib/dbus/machine-id"
ln -s /data/os/machine-id "$target/etc/machine-id"
install -d "$target/var/lib/dbus"
ln -s /etc/machine-id "$target/var/lib/dbus/machine-id"
for file in "$target"/usr/libexec/sbk-edge/*.sh; do chmod 0755 "$file"; done
test ! -L "$target/usr"
rm -f "$target/usr/sbin/init"
ln -s /usr/libexec/sbk-edge/pre-init.sh "$target/usr/sbin/init"
install -d "$target/etc/systemd/system/multi-user.target.wants"
for unit in sbk-data.service nftables.service; do
    ln -snf "../$unit" "$target/etc/systemd/system/multi-user.target.wants/$unit"
done
for unit in NetworkManager.service chrony.service sshd.service; do
    ln -snf "/usr/lib/systemd/system/$unit" "$target/etc/systemd/system/multi-user.target.wants/$unit"
done
for unit in systemd-networkd.service systemd-resolved.service systemd-timesyncd.service ipsec.service strongswan.service rauc.service; do
    ln -snf /dev/null "$target/etc/systemd/system/$unit"
done
# Writable, bounded /var is seeded from immutable package defaults on each boot.
test ! -L "$target/var"
install -d "$target/usr/share/sbk-edge/var-template"
test ! -L "$target/var/empty"
install -d -m 0755 "$target/var/empty"
cp -a "$target/var/." "$target/usr/share/sbk-edge/var-template/"
# The vendor rootfs wrapper reads this receipt after Buildroot returns.
# Its common overlay/post-rootfs hooks are intentionally replaced by this recipe.
log_dir=$(printenv RK_LOG_DIR || true)
if test -n "$log_dir"; then
    printf '%s\n' 'SBK post-build: project overlay and read-only state mapping' > "$log_dir/post-rootfs.log"
fi
