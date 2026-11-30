#!/usr/bin/env bash
set -euo pipefail
umask 077
export LC_ALL=C

mode=${1:-smoke}
auth_case=${2:-}
if (( $# > 2 )) || [[ $mode != smoke && $mode != packet && $mode != vici && $mode != davici && $mode != backend && $mode != recovery && $mode != dhcp && $mode != reboot && $mode != auth && $mode != credentials ]] ||
    [[ $mode == auth && $auth_case != wrong-ca && $auth_case != expired && $auth_case != offline ]] ||
    [[ $mode != auth && $# -gt 1 ]]; then
    printf 'Usage: %s [smoke|packet|vici|davici|backend|recovery|dhcp|reboot|credentials|auth {wrong-ca|expired|offline}]\n' "$0" >&2
    exit 2
fi
repo=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
cache="$repo/build/vp01-qemu"
evidence="$repo/build/evidence/vp01-$mode/$(date -u +%Y%m%dT%H%M%SZ)-$$"
image_name=ubuntu-24.04-server-cloudimg-amd64.img
image="$cache/$image_name"
fixture="$repo/tests/integration/ipsec_vp01_$mode.sh"
fixtures=("$fixture")
has_manager=0
has_backend=0
has_davici=0
has_pcap=0
case $mode in recovery|dhcp|reboot|auth) has_manager=1 ;; esac
if [[ $mode == backend || $has_manager == 1 ]]; then has_backend=1; fi
if [[ $mode == davici || $mode == credentials || $has_backend == 1 ]]; then has_davici=1; fi
if [[ $mode == packet || $has_manager == 1 ]]; then has_pcap=1; fi
if [[ $mode == vici ]]; then
    evidence="$repo/build/evidence/vp02-vici/$(date -u +%Y%m%dT%H%M%SZ)-$$"
    fixtures=("$repo/tests/integration/ipsec_vp01_smoke.sh" "$repo/tests/integration/ipsec_vp02_vici.sh")
fi
if (( has_davici )); then
    evidence="$repo/build/evidence/vp02-3b2/$mode-$(date -u +%Y%m%dT%H%M%SZ)-$$"
    if [[ $mode == recovery ]]; then evidence="$repo/build/evidence/vp02-4/$(date -u +%Y%m%dT%H%M%SZ)-$$"; fi
    if [[ $mode == dhcp ]]; then evidence="$repo/build/evidence/vp02-dhcp/$(date -u +%Y%m%dT%H%M%SZ)-$$"; fi
    if [[ $mode == reboot ]]; then evidence="$repo/build/evidence/vp02-reboot/$(date -u +%Y%m%dT%H%M%SZ)-$$"; fi
    if [[ $mode == auth ]]; then evidence="$repo/build/evidence/vp02-auth/$auth_case-$(date -u +%Y%m%dT%H%M%SZ)-$$"; fi
    fixtures=("$repo/tests/integration/ipsec_vp01_smoke.sh")
    vp02_build=${SBK_VICI_BUILD:-"$repo/build/linux-debug"}
    davici_build="$vp02_build/platform/linux"
    davici_binary="$davici_build/sbk-edge-vici-version"
    davici_library="$davici_build/libdavici.so.0"
    if [[ $mode == credentials ]]; then
        evidence="$repo/build/evidence/vp03.3b2/guest-$(date -u +%Y%m%dT%H%M%SZ)-$$"
        fixtures+=("$repo/tests/integration/ipsec_vp03_credentials.sh")
        vp03_probe="$vp02_build/tests/sbk-edge-vp03-vici-credential-probe"
        [[ -x $vp03_probe && -f $davici_library ]] || { printf '%s\n' 'Build sbk-edge-vp03-vici-credential-probe first' >&2; exit 1; }
    else
        [[ -x $davici_binary && -f $davici_library ]] || { printf '%s\n' 'Build sbk-edge-vici-version first' >&2; exit 1; }
    fi
fi
if (( has_backend )); then
    fixtures+=("$repo/tests/integration/ipsec_vp02_guest_links.sh")
    if [[ $mode == dhcp || $mode == reboot || $mode == auth ]]; then fixtures+=("$repo/tests/integration/ipsec_vp02_recovery.sh"); fi
    fixtures+=("$repo/tests/integration/ipsec_vp02_$mode.sh")
    ipsec_bin="$vp02_build/tests/sbk-edge-ipsec-vp02-lab"
    ipsec_hardware="$repo/tests/fixtures/config/site/lab-2eth.hardware.json"
    [[ -x $ipsec_bin ]] || { printf '%s\n' 'Build sbk-edge-ipsec-vp02-lab first' >&2; exit 1; }
fi
if (( has_manager )); then
    manager_bin="$vp02_build/tests/sbk-edge-manager-config-lab"
    site_fixtures="$repo/tests/fixtures/config/site"
    [[ -x $manager_bin ]] || { printf '%s\n' 'Build sbk-edge-manager-config-lab first' >&2; exit 1; }
fi
if [[ $mode == dhcp ]]; then
    busybox="$repo/build/nt02-n3-tools/busybox/usr/bin/busybox"
    dhcp_hook="$repo/tests/fixtures/config/net-agent/dhcp_event.py"
    [[ -x $busybox && -f $dhcp_hook ]] || { printf '%s\n' 'Prepare the NT02 DHCP tools first' >&2; exit 1; }
fi
scratch=$(mktemp -d /tmp/sbk-vp01-host.XXXXXXXX)
trap 'rm -rf -- "$scratch"' EXIT

mkdir -p "$evidence" "$scratch/packages"
shopt -s nullglob
packages=("$cache"/debs/*.deb)
if (("${#packages[@]}" == 0)) || [[ ! -f $image || ! -f $cache/SHA256SUMS || ! -f $cache/SHA256SUMS.gpg ]]; then
    printf 'VP01 requires Ubuntu cloud image, signed checksums and QEMU packages in %s\n' "$cache" >&2
    exit 1
fi
for package in "${packages[@]}"; do
    dpkg-deb -x "$package" "$scratch/packages"
done

keyring=/usr/share/keyrings/ubuntu-cloudimage-keyring.gpg
if [[ -f $scratch/packages$keyring ]]; then keyring="$scratch/packages$keyring"; fi
gpgv --keyring "$keyring" "$cache/SHA256SUMS.gpg" "$cache/SHA256SUMS" 2>&1 | tee "$evidence/signature.log"
expected=$(awk -v name="$image_name" '$2 == name || $2 == "*" name { print $1 }' "$cache/SHA256SUMS")
[[ $expected =~ ^[[:xdigit:]]{64}$ ]]
base_image=$image
guest_cpus=2
if [[ $mode == auth || $mode == dhcp || $mode == recovery || $mode == credentials ]]; then
    # Keep guest image I/O on the Linux filesystem for the timed IPsec fixtures.
    base_image="$scratch/base.qcow2"
    cp --sparse=always -- "$image" "$base_image"
    guest_cpus=4
fi
printf '%s  %s\n' "$expected" "$base_image" | sha256sum --check | tee "$evidence/image-check.log"
sha256sum "$image" "${fixtures[@]}" "$0" "${packages[@]}" >"$evidence/inputs.sha256"

payload="$scratch/packages"
library_path="$payload/usr/lib/x86_64-linux-gnu:$payload/lib/x86_64-linux-gnu"
qemu=(env "LD_LIBRARY_PATH=$library_path" "$payload/usr/bin/qemu-system-x86_64")
qemu_img=(env "LD_LIBRARY_PATH=$library_path" "$payload/usr/bin/qemu-img")
iso=(env "LD_LIBRARY_PATH=$library_path" "$payload/usr/bin/genisoimage")
"${qemu[@]}" -version >"$evidence/qemu-version.log"
"${qemu_img[@]}" create -f qcow2 -F qcow2 -b "$base_image" "$scratch/guest.qcow2"

printf 'instance-id: vp01-%s-%s\nlocal-hostname: vp01-%s\n' "$mode" "$$" "$mode" >"$scratch/meta-data"
printf '#!/bin/bash\nmode=%s\nhas_backend=%d\nhas_davici=%d\nhas_pcap=%d\nauth_case=%s\n' "$mode" "$has_backend" "$has_davici" "$has_pcap" "$auth_case" >"$scratch/bootstrap.sh"
cat >>"$scratch/bootstrap.sh" <<'BOOTSTRAP'
set -euo pipefail
finish() {
    local status=$?
    trap - EXIT
    printf 'VP01_GUEST_EXIT=%d\n' "$status"
    sync
    systemctl --no-block poweroff
    exit "$status"
}
trap finish EXIT
printf '%s\n' 'VP01 guest bootstrap started'
exec > >(tee /dev/ttyS1) 2>&1
export DEBIAN_FRONTEND=noninteractive
if [[ $mode != reboot || ${1:-} != resume ]]; then
    apt_settings=(-q -o Dpkg::Use-Pty=0 -o Acquire::ForceIPv4=true -o Acquire::http::Timeout=15 -o Acquire::Retries=2 -o DPkg::Lock::Timeout=60)
    if (( has_davici )); then apt_settings+=(-o Acquire::Languages=none); fi
    packages=(strongswan-charon strongswan-swanctl libstrongswan-standard-plugins nftables iputils-ping openssl)
    if (( has_pcap )) || [[ $mode == credentials ]]; then packages+=(tcpdump); fi
    if [[ $mode == dhcp ]]; then packages+=(dnsmasq-base); fi
    printf '#!/bin/sh\nexit 101\n' >/usr/sbin/policy-rc.d
    chmod 755 /usr/sbin/policy-rc.d
    apt-get "${apt_settings[@]}" update
    apt-get "${apt_settings[@]}" install -y --no-install-recommends "${packages[@]}"
    if ! modprobe xfrm_interface; then
        apt-get "${apt_settings[@]}" install -y --no-install-recommends "linux-modules-extra-$(uname -r)"
    fi
fi
modprobe xfrm_interface
if (( has_backend )); then export SBK_VP02_BACKEND=1; fi
if [[ $mode == reboot ]]; then
    export SBK_VP02_REBOOT=1 SBK_VP02_REBOOT_PHASE=${1:-first}
    export SBK_VP02_CONFIG_ROOT=/var/lib/sbk-vp02-reboot/config SBK_VP02_REPORT=/var/lib/sbk-vp02-reboot/report
    mkdir -p -m 0700 "$SBK_VP02_CONFIG_ROOT" "$SBK_VP02_REPORT"
fi
if [[ $mode == dhcp ]]; then
    export SBK_VP02_DHCP=1 SBK_VP02_PEER_REMOTE=192.0.2.20,192.0.2.30 SBK_VP02_PEER_UNIQUE=replace
    dpkg-query -W dnsmasq-base tcpdump
fi
if [[ $mode == auth ]]; then export SBK_VP02_AUTH=1 SBK_VP02_AUTH_CASE="$auth_case"; fi
if [[ $mode == credentials ]]; then
    ulimit -c 0
    export SBK_VP03_CREDENTIAL_LAB=1 SBK_VP02_AUTH=1
fi
bash -s <<'VP01_FIXTURE'
BOOTSTRAP
for fixture in "${fixtures[@]}"; do
    sed 's/\r$//' "$fixture" >>"$scratch/bootstrap.sh"
    printf '\n' >>"$scratch/bootstrap.sh"
done
if (( has_davici )); then
    if [[ $mode == credentials ]]; then
        strip -o "$scratch/vp03-probe" "$vp03_probe"
        sha256sum "$vp03_probe" "$davici_library" "$repo/dependencies.lock.json" >>"$evidence/inputs.sha256"
        sha256sum "$scratch/vp03-probe" | awk '{ print $1 "  vp03-probe" }' >"$evidence/guest-probe.sha256"
    else
        sha256sum "$davici_binary" "$davici_library" "$repo/dependencies.lock.json" >>"$evidence/inputs.sha256"
    fi
fi
if [[ $mode == davici ]]; then
    cat >>"$scratch/bootstrap.sh" <<'DAVICI'
timeout 5s ip netns exec "$site" unshare --mount --propagation private bash -e -c '
    mount --bind "$1" /run
    exec env LD_LIBRARY_PATH=/var/tmp/sbk-vp02 /var/tmp/sbk-vp02/version
' davici "$work/site/run" | tee "$work/davici-version.log"
grep -E 'daemon = charon|daemon=charon' "$work/davici-version.log"
printf '%s\n' 'VP02 davici version verified'
DAVICI
fi
printf '\nVP01_FIXTURE\n' >>"$scratch/bootstrap.sh"
bash -n "$scratch/bootstrap.sh"
cat >"$scratch/user-data" <<EOF
#cloud-config
write_files:
  - path: /var/tmp/vp01-bootstrap.sh
    permissions: '0700'
    encoding: b64
    content: $(base64 -w0 "$scratch/bootstrap.sh")
EOF
if [[ $mode == davici ]]; then
    cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/version
    permissions: '0700'
    encoding: gz+b64
    content: $(gzip -cn "$davici_binary" | base64 -w0)
EOF
fi
if [[ $mode == credentials ]]; then
    cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/vp03-probe
    permissions: '0700'
    encoding: gz+b64
    content: $(gzip -cn "$scratch/vp03-probe" | base64 -w0)
EOF
fi
if (( has_davici )); then
    cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/libdavici.so.0
    permissions: '0600'
    encoding: gz+b64
    content: $(gzip -cn "$davici_library" | base64 -w0)
EOF
fi
if (( has_backend )); then
    sha256sum "$ipsec_bin" "$ipsec_hardware" >>"$evidence/inputs.sha256"
    strip -o "$scratch/ipsec-backend" "$ipsec_bin"
    sha256sum "$scratch/ipsec-backend" >>"$evidence/inputs.sha256"
    cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/backend
    permissions: '0700'
    encoding: gz+b64
    content: $(gzip -cn "$scratch/ipsec-backend" | base64 -w0)
  - path: /var/tmp/sbk-vp02/hardware.json
    permissions: '0600'
    encoding: b64
    content: $(base64 -w0 "$ipsec_hardware")
EOF
fi
if (( has_manager )); then
    strip -o "$scratch/ipsec-manager" "$manager_bin"
    sha256sum "$manager_bin" "$scratch/ipsec-manager" "$site_fixtures"/{site,network-2eth,network-vp02-recovery}.json >>"$evidence/inputs.sha256"
    cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/manager
    permissions: '0700'
    encoding: gz+b64
    content: $(gzip -cn "$scratch/ipsec-manager" | base64 -w0)
EOF
    for asset in site network-2eth network-enabled lab-2eth.hardware; do
        source_name=$asset
        if [[ $asset == network-enabled ]]; then source_name=network-vp02-recovery; fi
        cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/$asset.json
    permissions: '0600'
    encoding: b64
    content: $(base64 -w0 "$site_fixtures/$source_name.json")
EOF
    done
fi
if [[ $mode == dhcp ]]; then
    sha256sum "$busybox" "$dhcp_hook" >>"$evidence/inputs.sha256"
    cat >>"$scratch/user-data" <<EOF
  - path: /var/tmp/sbk-vp02/busybox
    permissions: '0700'
    encoding: gz+b64
    content: $(gzip -cn "$busybox" | base64 -w0)
  - path: /var/tmp/sbk-vp02/dhcp_event.py
    permissions: '0700'
    encoding: b64
    content: $(base64 -w0 "$dhcp_hook")
EOF
fi
cat >>"$scratch/user-data" <<EOF
runcmd:
  - [bash, /var/tmp/vp01-bootstrap.sh]
EOF
"${iso[@]}" -quiet -volid cidata -joliet -rock -output "$scratch/seed.iso" "$scratch/user-data" "$scratch/meta-data"

printf 'VP01 evidence directory %s\n' "$evidence"
serial=(-serial "file:$evidence/serial.log" -serial "file:$evidence/fixture-serial.log")
if (( has_pcap )); then serial+=(-serial "file:$evidence/packet-serial.log"); fi
boot_flags=(-no-reboot)
if [[ $mode == reboot ]]; then boot_flags=(); fi
qemu_status=0
timeout --kill-after=10s 480s "${qemu[@]}" \
    -machine accel=kvm:tcg -cpu max -smp "$guest_cpus" -m 2048 -boot order=c "${boot_flags[@]}" \
    -L "$payload/usr/share/qemu" -bios "$payload/usr/share/seabios/bios-256k.bin" \
    -display none -vga none -monitor none "${serial[@]}" \
    -drive "file=$scratch/guest.qcow2,if=virtio,format=qcow2" \
    -drive "file=$scratch/seed.iso,media=cdrom,readonly=on,format=raw" \
    -netdev user,id=provision -device virtio-net-pci,netdev=provision,romfile= 2>&1 | tee "$evidence/qemu.log" || qemu_status=$?

if [[ -f $evidence/fixture-serial.log ]]; then
    tr -d '\r' <"$evidence/fixture-serial.log" >"$evidence/guest.log"
fi

extract_packet_evidence() {
    local archive="$evidence/packet.tar.gz" output="$evidence/packet" member
    local -a files=()
    [[ -s $evidence/packet-serial.log ]] || return 1
    (( $(stat -c %s "$evidence/packet-serial.log") <= 1048576 )) || return 1
    tr -d '\r' <"$evidence/packet-serial.log" | base64 -d >"$archive" || return 1
    mkdir -p "$output" || return 1
    tar -tzf "$archive" >"$evidence/packet-files.txt" || return 1
    while IFS= read -r member; do
        [[ $member =~ ^[a-z0-9][a-z0-9._-]*$ && ! -e $output/$member ]] || return 1
        tar -xOzf "$archive" -- "$member" >"$output/$member" || return 1
        if [[ $member != checksums.sha256 ]]; then files+=("$member"); fi
    done <"$evidence/packet-files.txt"
    (cd -- "$output" && sha256sum -- "${files[@]}" | cmp -s - checksums.sha256)
}

packet_status=0
if (( has_pcap )); then extract_packet_evidence || packet_status=$?; fi
(( qemu_status == 0 )) || exit "$qemu_status"
grep -Fx 'VP01_GUEST_EXIT=0' "$evidence/guest.log"
if (( has_pcap )); then
    (( packet_status == 0 )) || { printf '%s\n' 'Packet evidence export failed' >&2; exit 1; }
    if [[ $mode == packet ]]; then grep -Fx 'VP01 packet matrix verified' "$evidence/guest.log"
    elif [[ $mode == dhcp ]]; then grep -Fx 'VP02 DHCP packet checkpoint verified' "$evidence/guest.log"
    elif [[ $mode == reboot ]]; then grep -Fx 'VP02 reboot checkpoint verified' "$evidence/guest.log"
    elif [[ $mode == auth ]]; then grep -Fx 'VP02 IKE certificate checkpoint verified' "$evidence/guest.log"
    else grep -Fx 'VP02 recovery packet checkpoint verified' "$evidence/guest.log"; fi
    cat "$evidence/packet/summary.tsv"
elif [[ $mode == backend ]]; then
    grep -Fx 'VP02 Linux backend verified' "$evidence/guest.log"
else
    grep -Fx 'VP01 two peers one CHILD SA bidirectional traffic verified' "$evidence/guest.log"
fi
if [[ $mode == vici ]]; then
    grep -Fx 'VP02 VICI spike verified' "$evidence/guest.log"
fi
if [[ $mode == davici ]]; then
    grep -Fx 'VP02 davici version verified' "$evidence/guest.log"
fi
if [[ $mode == credentials ]]; then
    if ! awk '
        {
            marker = $0
            sub(/^<[0-9]+>[A-Za-z]+ +[0-9]+ [0-9:]+ cloud-init: /, "", marker)
            sub(/\r$/, "", marker)
            if (marker ~ /^-----BEGIN SSH HOST KEY (FINGERPRINTS|KEYS)-----$/) { next }
        }
        /-----BEGIN |-----END .*PRIVATE KEY|[Cc]ore dumped/ { unsafe = 1 }
        END { exit unsafe }
    ' "$evidence/guest.log" "$evidence/serial.log"; then
        printf '%s\n' 'VP03 guest log failed redaction check' >&2
        exit 1
    fi
    grep -F 'VP03 strict case=' "$evidence/guest.log" >"$evidence/crl-summary.log"
    [[ $(wc -l <"$evidence/crl-summary.log") == 4 ]]
    grep -Fx 'VP03 credential and strict CRL checkpoint verified' "$evidence/guest.log"
fi
grep -Fx 'VP01 guest supervisor network unchanged' "$evidence/guest.log"
