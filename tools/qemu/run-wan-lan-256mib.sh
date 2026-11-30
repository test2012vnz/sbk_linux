#!/usr/bin/env bash
set -euo pipefail

if (( $# != 4 )); then
    echo 'Usage: run-wan-lan-256mib.sh GUEST_KERNEL NET_AGENT_RELEASE_BIN LOAD_RELEASE_BIN NEW_EVIDENCE_DIR' >&2
    exit 2
fi
kernel=$(realpath -e -- "$1")
net_agent=$(realpath -e -- "$2")
load=$(realpath -e -- "$3")
evidence=$(realpath -m -- "$4")
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
cd -- "$repo"
c1=$(realpath -e -- "${SBK_C1_EVIDENCE:-build/evidence/c1-qemu-image}")
debs=$(realpath -e -- "${SBK_QEMU_DEBS:-build/vp01-qemu/debs}")
n3=$(realpath -e -- "${SBK_N3_TOOLS:-build/nt02-n3-tools}")
export LC_ALL=C

mkdir -- "$evidence"
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
stage="$scratch/stage"
host="$scratch/host"
mkdir -- "$stage" "$host"
base="$c1/c1-qemu-rootfs.ext4.gz"
read -r expected_hash _ < "$c1/rootfs.sha256"
printf '%s  %s\n' "$expected_hash" "$base" | sha256sum -c - > "$evidence/base-rootfs.log"
gzip -dc -- "$base" > "$scratch/base.ext4"
debugfs -R "rdump / $stage" "$scratch/base.ext4" > "$evidence/extract.log" 2>&1

install -m 0755 tests/qemu/wan-lan-256mib-init.sh "$stage/init"
install -D -m 0644 tests/qemu/wan-lan-256mib.py "$stage/checkpoint/wan-lan-256mib.py"
install -m 0644 tests/qemu/wan-lan-256mib.nics.json "$stage/checkpoint/nics.json"
for helper in net_agent_dhcp_netns_test.py net_agent_test.py; do
    install -D -m 0644 "tests/integration/$helper" "$stage/tests/integration/$helper"
done
for fixture in dhcp_event.py dhcp-2eth.json; do
    install -D -m 0644 "tests/fixtures/config/net-agent/$fixture" "$stage/tests/fixtures/config/net-agent/$fixture"
done
install -D -m 0755 "$net_agent" "$stage/bin/net-agent-lab"
install -D -m 0755 "$load" "$stage/bin/wan-lan-load"
strip --strip-all "$stage"/bin/{net-agent-lab,wan-lan-load}

# All executable inputs come from the same Linux host ABI as the C1 image.
copy_dependencies() {
    local listing lib
    listing=$(ldd "$1")
    if [[ $listing == *'not found'* ]]; then
        printf 'Unresolved shared library for %s\n%s\n' "$1" "$listing" >&2
        exit 1
    fi
    while IFS= read -r lib; do
        [[ $lib != "$n3/support/"* ]] || continue
        install -D -m 0755 "$lib" "$stage$lib"
    done < <(awk '{for (i=1; i<=NF; ++i) if ($i ~ /^\//) {print $i; break}}' <<< "$listing")
}
copy_dependencies "$net_agent"
copy_dependencies "$load"
for tool in ip ss unshare; do
    tool_bin=$(command -v "$tool")
    install -D -m 0755 "$tool_bin" "$stage$tool_bin"
    copy_dependencies "$tool_bin"
done
python=$(realpath -e -- /usr/bin/python3)
stdlib=$(/usr/bin/python3 -c 'import sysconfig; print(sysconfig.get_path("stdlib"))')
install -D -m 0755 "$python" "$stage$python"
ln -s "${python##*/}" "$stage/usr/bin/python3"
copy_dependencies "$python"
mkdir -p "$stage$stdlib"
cp -a "$stdlib/." "$stage$stdlib/"
while IFS= read -r -d '' module; do
    copy_dependencies "$module"
done < <(find "$stdlib/lib-dynload" -name '*.so' -type f -print0)

install -D -m 0755 "$n3/busybox/usr/bin/busybox" "$stage/n3/busybox/usr/bin/busybox"
install -D -m 0755 "$n3/dnsmasq/usr/sbin/dnsmasq" "$stage/n3/dnsmasq/usr/sbin/dnsmasq"
cp -a "$n3/support" "$stage/n3/support"
LD_LIBRARY_PATH="$n3/support/usr/lib/x86_64-linux-gnu" copy_dependencies "$n3/dnsmasq/usr/sbin/dnsmasq"
# dnsmasq resolves the fixture account even when started as UID 0.
mkdir -p "$stage/etc"
printf 'root:x:0:0:root:/:/bin/sh\n' > "$stage/etc/passwd"
printf 'root:x:0:\n' > "$stage/etc/group"

for package in "$debs"/*.deb; do dpkg-deb -x "$package" "$host"; done
qemu=(env "LD_LIBRARY_PATH=$host/usr/lib/x86_64-linux-gnu:$host/lib/x86_64-linux-gnu" "$host/usr/bin/qemu-system-x86_64")
"${qemu[@]}" -version > "$evidence/qemu-version.log"
read -r wan_mac lan_mac < <(/usr/bin/python3 -c '
import json, re, sys
with open(sys.argv[1]) as stream:
    nics = json.load(stream)
assert set(nics) == {"eth_1", "eth_2"} and len(set(nics.values())) == 2
assert all(re.fullmatch(r"52:54:00(:[0-9a-f]{2}){3}", mac) for mac in nics.values())
print(nics["eth_1"], nics["eth_2"])
' "$stage/checkpoint/nics.json")

image="$scratch/wan-lan.ext4"
store="$scratch/store.ext4"
truncate -s 192M "$image"
mke2fs -q -F -t ext4 -d "$stage" "$image"
truncate -s 64M "$store"
mke2fs -q -F -t ext4 "$store"
sha256sum "$kernel" "$base" "$image" "$store" "$stage"/bin/{busybox,hardware-validate,manager-lab,runtime-lab,net-agent-lab,wan-lan-load} \
    "$stage/n3/busybox/usr/bin/busybox" "$stage/n3/dnsmasq/usr/sbin/dnsmasq" "$debs"/*.deb \
    "$stage"/fixtures/2/*.json tools/qemu/run-wan-lan-256mib.sh tests/qemu/wan-lan-256mib* \
    tests/integration/{net_agent_dhcp_netns_test.py,net_agent_test.py} \
    tests/fixtures/config/net-agent/{dhcp-2eth.json,dhcp_event.py} > "$evidence/inputs.sha256"

qemu_args=(-machine accel=kvm:tcg -cpu max -smp 2 -m 256
    -L "$host/usr/share/qemu" -bios "$host/usr/share/seabios/bios-256k.bin"
    -display none -vga none -monitor none -serial stdio -no-reboot -snapshot
    -netdev user,id=wan,restrict=on,net=192.0.2.0/24 -device "virtio-net-pci,netdev=wan,mac=$wan_mac,romfile="
    -netdev user,id=lan,restrict=on,net=198.51.100.0/24 -device "virtio-net-pci,netdev=lan,mac=$lan_mac,romfile="
    -drive "file=$image,if=ide,format=raw,index=0" -drive "file=$store,if=ide,format=raw,index=1" -kernel "$kernel"
    -append 'console=ttyS0 root=/dev/sda rootfstype=ext4 ro rootwait init=/init panic=1 quiet')
printf '%q ' "${qemu[@]}" "${qemu_args[@]}" > "$evidence/qemu-command.txt"
printf '\n' >> "$evidence/qemu-command.txt"
log="$evidence/serial.log"
timeout --kill-after=5s 90s "${qemu[@]}" "${qemu_args[@]}" > "$log" 2>&1 || { tail -n 60 "$log"; exit 1; }
grep -qFx 'WAN_LAN_GUEST_EXIT=0' <(tr -d '\r' < "$log") || { tail -n 60 "$log"; exit 1; }
grep -q '^WAN_LAN_RESULT ' "$log"
grep '^WAN_LAN_RESULT ' "$log" | tr -d '\r' > "$evidence/result.txt"
cat "$evidence/result.txt"
