#!/usr/bin/env bash
set -euo pipefail

direct=0
wall_clock=0
carrier_probe=0
pty_probe=0
rtu_probe=0
dv01=0
dv01_manager_fleet=0
mx02=0
dv02=0
dv03=0
dv04=0
sg33cx=0
dv05=0
dv06=0
ct01=0
ct02=0
ct03=0
ct04=0
nb03=0
nb03_control=0
nb03_solarbk=0
nb03_iec104=0
nb03_iec104_control=0
nb03_iec104_archive=0
nb03_iec104_connector=0
runtime_polling=0
manager_polling=0
startup_reset=0
service_permissions=0
service_health=0
time_service=0
ota_confirmation=0
archive_crash=0
while (( $# )); do
    case "$1" in
        --direct-virtio) direct=1 ;;
        --wall-clock) wall_clock=1 ;;
        --carrier-probe) carrier_probe=1 ;;
        --archive-crash) archive_crash=1 ;;
        --pty-probe) pty_probe=1 ;;
        --rtu-probe) pty_probe=1; rtu_probe=1 ;;
        --dv01) dv01=1 ;;
        --dv01-manager-fleet) dv01=1; dv01_manager_fleet=1; wall_clock=1 ;;
        --mx02-profile-package) dv01=1; mx02=1; wall_clock=1 ;;
        --dv02) dv01=1; dv02=1 ;;
        --dv03) dv01=1; dv02=1; dv03=1 ;;
        --dv04) dv01=1; dv02=1; dv03=1; dv04=1 ;;
        --dv04-sg33cx) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1 ;;
        --dv05) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1 ;;
        --dv06) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; dv06=1 ;;
        --ct01) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1 ;;
        --ct02) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1; ct02=1 ;;
        --ct03) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1; ct02=1; ct03=1 ;;
        --ct04) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1; ct02=1; ct03=1; ct04=1 ;;
        --nb03) dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1; ct02=1; ct03=1; ct04=1; nb03=1 ;;
        --nb03-iec104|--nb03-iec104-control|--nb03-iec104-archive|--nb03-iec104-connector|--nb03-runtime-polling|--manager-runtime-polling|--startup-polling-reset|--service-permissions|--service-health|--time-service|--ota-confirmation)
            dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1; ct02=1; ct03=1; ct04=1; nb03=1; nb03_iec104=1
            if [[ "$1" == --nb03-iec104-control ]]; then nb03_iec104_control=1; fi
            if [[ "$1" == --nb03-iec104-archive ]]; then nb03_iec104_archive=1; fi
            if [[ "$1" == --nb03-iec104-connector ]]; then nb03_iec104_archive=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --nb03-runtime-polling ]]; then runtime_polling=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --manager-runtime-polling ]]; then manager_polling=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --startup-polling-reset ]]; then startup_reset=1; manager_polling=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --service-permissions ]]; then service_permissions=1; startup_reset=1; manager_polling=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --service-health ]]; then service_health=1; service_permissions=1; startup_reset=1; manager_polling=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --time-service ]]; then time_service=1; service_health=1; service_permissions=1; startup_reset=1; manager_polling=1; nb03_iec104_connector=1; fi
            if [[ "$1" == --ota-confirmation ]]; then ota_confirmation=1; time_service=1; service_health=1; service_permissions=1; startup_reset=1; manager_polling=1; nb03_iec104_connector=1; fi
            ;;
        --nb03-control|--nb03-solarbk)
            dv01=1; dv02=1; dv03=1; dv04=1; sg33cx=1; dv05=1; ct01=1; ct02=1; ct03=1; ct04=1; nb03=1; nb03_control=1
            if [[ "$1" == --nb03-solarbk ]]; then nb03_solarbk=1; fi
            ;;
        *) break ;;
    esac
    shift
done
if (( $# != 3 )); then
    echo 'Runtime-owned device polling is selected with --direct-virtio --nb03-runtime-polling.' >&2
    echo 'Usage: run-arm64-wan-lan-256mib.sh [--direct-virtio] [--wall-clock] [--carrier-probe] [--archive-crash] [--pty-probe|--rtu-probe] [--dv01|--dv02|--dv03|--dv04|--dv04-sg33cx|--dv05|--dv06|--ct01|--ct02|--ct03|--ct04|--nb03|--nb03-control|--nb03-solarbk|--nb03-iec104|--nb03-iec104-control|--nb03-iec104-archive|--nb03-iec104-connector] BUILD_DIR KERNEL_RELEASE NEW_EVIDENCE_DIR' >&2
    exit 2
fi
if (( (carrier_probe || nb03) && ! direct )); then
    echo 'Carrier and northbound probes require --direct-virtio' >&2
    exit 2
fi
if (( nb03_iec104_archive && (carrier_probe || nb03_iec104_control) )); then
    echo 'Select the IEC104 archive fixture separately from carrier and control fixtures' >&2
    exit 2
fi
if (( archive_crash && ! nb03_iec104_archive )); then
    echo 'The crash probe requires --nb03-iec104-archive' >&2
    exit 2
fi
if (( (dv01_manager_fleet || mx02) && (direct || carrier_probe || pty_probe || rtu_probe || dv02 || nb03) ||
      (dv01_manager_fleet && mx02) )); then
    echo 'Select the DV01 Manager fleet or MX02 checkpoint separately from other probes' >&2
    exit 2
fi
build=$(realpath -e -- "$1")
kver=$2
evidence=$(realpath -m -- "$3")
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
cd -- "$repo"
packages=$(realpath -e -- "${SBK_ARM64_PACKAGES:-build/qemu-arm64}")
host_debs=$(realpath -e -- "${SBK_QEMU_DEBS:-build/vp01-qemu/debs}")
export LC_ALL=C

mkdir -- "$evidence"
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
stage="$scratch/stage"
host="$scratch/host"
kernel="$scratch/kernel"
mkdir -- "$stage" "$host" "$kernel"

kernel_debs=("$packages"/debs/{linux-image,linux-modules}-"$kver"_*.deb)
qemu_debs=("$host_debs"/*.deb "$packages"/debs/{qemu-system-arm,zstd}_*.deb)
user_debs=("$packages"/userspace-debs/*.deb "$packages"/debs/busybox-static_*_arm64.deb)
arm_runtime_override=
if (( dv01_manager_fleet )); then arm_runtime_override=${SBK_DV01_ARM_RUNTIME:-}; fi
if (( mx02 )); then arm_runtime_override=${SBK_MX02_ARM_RUNTIME:-}; fi
if [[ -n $arm_runtime_override ]]; then
    arm_runtime=$(realpath -e -- "$arm_runtime_override")
    cp -a -- "$arm_runtime/lib" "$arm_runtime/usr" "$stage/"
    runtime_manifest=dv01-runtime-files.sha256
    if (( mx02 )); then runtime_manifest=mx02-runtime-files.sha256; fi
    (cd -- "$arm_runtime" && find lib usr -type f -print0 | sort -z | xargs -0 sha256sum) > "$evidence/$runtime_manifest"
    user_debs=("$packages"/debs/busybox-static_*_arm64.deb)
fi
for deb in "${qemu_debs[@]}"; do dpkg-deb -x "$deb" "$host"; done
for deb in "${kernel_debs[@]}"; do dpkg-deb -x "$deb" "$kernel"; done
for deb in "${user_debs[@]}"; do
    [[ ${deb##*/} == libssl-dev_* ]] || dpkg-deb -x "$deb" "$stage"
done
mkdir -p "$stage"/{bin,dev,proc,sys,run,tmp,store,modules,fixtures/2,checkpoint}
chmod 1777 "$stage/tmp"
if [[ ! -e $stage/lib ]]; then ln -s usr/lib "$stage/lib"; fi
test -e "$stage/lib/ld-linux-aarch64.so.1"
ln -s /usr/bin/busybox "$stage/bin/busybox"
ln -s busybox "$stage/bin/sh"
ln -s python3.12 "$stage/usr/bin/python3"

install -m 0755 tests/qemu/wan-lan-256mib-init.sh "$stage/init"
install -m 0644 tests/qemu/wan-lan-256mib.py "$stage/checkpoint/wan-lan-256mib.py"
if (( pty_probe )); then
    install -m 0644 tests/qemu/wan-lan-256mib-pty.py "$stage/checkpoint/pty-probe.py"
fi
install -m 0644 tests/qemu/wan-lan-256mib.nics.json "$stage/checkpoint/nics.json"
touch "$stage/checkpoint/arm64"
install -m 0644 configs/lab/lab-2rs485-2eth.hardware.json "$stage/fixtures/2/lab-2eth.hardware.json"
if (( direct )); then
    touch "$stage/checkpoint/direct-virtio"
    if (( wall_clock )); then touch "$stage/checkpoint/dhcp-trace"; fi
    if (( carrier_probe )); then touch "$stage/checkpoint/carrier-probe"; fi
    python3 - "$stage/fixtures/2/lab-2eth.hardware.json" "$stage/checkpoint/nics.json" <<'PY'
import json
from pathlib import Path
import sys

hardware_path, nics_path = map(Path, sys.argv[1:])
hardware = json.loads(hardware_path.read_text())
nics = json.loads(nics_path.read_text())
assert {port["id"] for port in hardware["ethernet_ports"]} == set(nics)
for port in hardware["ethernet_ports"]:
    port["match"] = {"mac_address": nics[port["id"]]}
hardware_path.write_text(json.dumps(hardware) + "\n")
PY
fi
install -m 0644 tests/fixtures/config/site/site.json "$stage/fixtures/2/site.json"
install -m 0644 tests/qemu/wan-lan-256mib.network.json "$stage/fixtures/2/network-2eth.json"
for helper in net_agent_dhcp_netns_test.py net_agent_test.py; do
    install -D -m 0644 "tests/integration/$helper" "$stage/tests/integration/$helper"
done
for fixture in dhcp_event.py dhcp-2eth.json; do
    install -D -m 0644 "tests/fixtures/config/net-agent/$fixture" "$stage/tests/fixtures/config/net-agent/$fixture"
done
if (( ! dv01_manager_fleet && ! mx02 )); then
    install -D -m 0755 "$stage/usr/bin/busybox" "$stage/n3/busybox/usr/bin/busybox"
    install -D -m 0755 "$stage/usr/sbin/dnsmasq" "$stage/n3/dnsmasq/usr/sbin/dnsmasq"
fi
mkdir -p "$stage/etc"
printf 'root:x:0:0:root:/:/bin/sh\n' > "$stage/etc/passwd"
printf 'root:x:0:\n' > "$stage/etc/group"

install -m 0755 "$build/apps/runtime/sbk-edge-runtime" "$stage/bin/hardware-validate"
apps=("$stage/bin/hardware-validate")
if (( ! mx02 )); then
    install -m 0755 "$build/apps/runtime/sbk-edge-ipc-lab" "$stage/bin/runtime-lab"
    install -m 0755 "$build/tests/sbk-edge-manager-config-lab" "$stage/bin/manager-lab"
    apps+=("$stage"/bin/{runtime-lab,manager-lab})
fi
if (( ! dv01_manager_fleet && ! mx02 )); then
    install -m 0755 "$build/tests/sbk-edge-net-agent-lab" "$stage/bin/net-agent-lab"
    install -m 0755 "$build/tests/sbk-edge-qemu-wan-lan-load" "$stage/bin/wan-lan-load"
    apps+=("$stage"/bin/{net-agent-lab,wan-lan-load})
fi
cross="$build/toolchain"
rtu_debs=()
if (( rtu_probe || dv01 )) || readelf -d "$build/apps/runtime/sbk-edge-ipc-lab" | grep -Fq 'Shared library: [libmodbus.so.5]'; then
    rtu_debs=("$packages"/rtu-debs/libmodbus5_3.1.10-1ubuntu1_arm64.deb
              "$packages"/rtu-debs/libmodbus-dev_3.1.10-1ubuntu1_arm64.deb)
    (cd "$packages/rtu-debs" && sha256sum -c ../rtu-debs.sha256)
    dpkg-deb -x "${rtu_debs[0]}" "$stage"
fi
if (( rtu_probe )); then
    rtu="$scratch/rtu"
    mkdir -- "$rtu"
    for deb in "${rtu_debs[@]}"; do dpkg-deb -x "$deb" "$rtu"; done
    env "LD_LIBRARY_PATH=$cross/usr/lib/x86_64-linux-gnu" "$cross/usr/bin/aarch64-linux-gnu-g++" \
        --sysroot="$cross" -std=c++20 -O2 -Wall -Wextra -Wpedantic -Wconversion -Werror -pthread \
        -I"$rtu/usr/include/modbus" tests/qemu/wan-lan-256mib-rtu.cpp -L"$rtu/usr/lib/aarch64-linux-gnu" -lmodbus \
        -o "$stage/checkpoint/rtu-probe"
    apps+=("$stage/checkpoint/rtu-probe")
fi
if (( dv01 )); then
    install -m 0755 "$build/libs/protocols/modbus/sbk-edge-dv01-rtu-lab" "$stage/bin/dv01-rtu-lab"
    apps+=("$stage/bin/dv01-rtu-lab")
fi
if (( dv01_manager_fleet )); then
    baseline=$(realpath -e -- "${SBK_DV01_V1_BIN:?Set SBK_DV01_V1_BIN to the pinned ARM64 v1 binaries}")
    install -m 0755 "$build/sbk-edge-runtime-service" "$stage/bin/sbk-edge-runtime-service"
    for app in sbk-edge-manager-config-lab sbk-edge-runtime-service; do
        install -D -m 0755 "$baseline/$app" "$stage/baseline/$app"
    done
    apps+=("$stage/bin/sbk-edge-runtime-service" "$stage/baseline/"*)
    install -m 0644 tests/integration/dv01_manager_fleet_test.py "$stage/checkpoint/dv01_manager_fleet_test.py"
    install -m 0644 configs/device-profiles/sungrow-sg33cx-v1.json "$stage/checkpoint/sg33cx.json"
    sha256sum "$baseline/"{sbk-edge-manager-config-lab,sbk-edge-runtime-service} \
        "$build/tests/sbk-edge-manager-config-lab" "$build/sbk-edge-runtime-service" \
        tests/integration/dv01_manager_fleet_test.py configs/device-profiles/sungrow-sg33cx-v1.json \
        schemas/polling-{v1,v2}.schema.json > "$evidence/dv01-fleet-inputs.sha256"
fi
if (( mx02 )); then
    for app in sbk-edge-mx02-profile-package-lab sbk-edge-modbus-profile-package-tests; do
        install -m 0755 "$build/tests/$app" "$stage/bin/$app"
        apps+=("$stage/bin/$app")
    done
    install -m 0644 tests/integration/mx02_profile_package_test.py "$stage/checkpoint/mx02_profile_package_test.py"
    mx02_inputs=(configs/device-profiles/{schneider-pm5300-v1,sungrow-sg33cx-v1,eh12-emu-v1}.json
        configs/lab/lab-1rs485-1eth.hardware.json tests/fixtures/profiles/sg33cx-mx02-rev2.json)
    for input in "${mx02_inputs[@]}"; do install -D -m 0644 "$input" "$stage/checkpoint/mx02/$input"; done
    sha256sum "${mx02_inputs[@]}" schemas/device-modbus-{read-v1,read-v2,read-v3,profile-package-v1}.schema.json \
        tests/integration/mx02_profile_package_test.py tests/qemu/mx02-profile-package-lab.cpp \
        tests/fixtures/profiles/{pm5300,sg33cx,eh12,mx02}_golden.hpp tests/unit/profiles/modbus_profile_package_test.cpp \
        libs/profiles/src/modbus_profile_package.cpp > "$evidence/mx02-inputs.sha256"
fi
if (( dv02 )); then
    install -m 0755 "$build/libs/protocols/modbus/sbk-edge-dv02-tcp-lab" "$stage/bin/dv02-tcp-lab"
    install -m 0755 "$build/libs/transport/sbk-edge-transaction-scheduler-tests" "$stage/bin/transaction-scheduler-tests"
    apps+=("$stage/bin/dv02-tcp-lab" "$stage/bin/transaction-scheduler-tests")
fi
if (( dv03 )); then touch "$stage/checkpoint/dv03"; fi
meter_config=configs/device-profiles/schneider-pm5300-v1.json
if (( dv04 )); then install -m 0644 "$meter_config" "$stage/checkpoint/pm5300.json"; fi
inverter_config=configs/device-profiles/sungrow-sg33cx-v1.json
if (( sg33cx )); then install -m 0644 "$inverter_config" "$stage/checkpoint/sg33cx.json"; fi
pcs_config=configs/device-profiles/eh12-emu-v1.json
if (( dv05 )); then install -m 0644 "$pcs_config" "$stage/checkpoint/eh12.json"; fi
if (( dv06 )); then
    install -m 0644 tests/qemu/dv06-fleet.json "$stage/checkpoint/fleet.json"
    install -m 0755 "$build/libs/protocols/modbus/sbk-edge-dv06-fleet-lab" "$stage/bin/dv06-fleet-lab"
    apps+=("$stage/bin/dv06-fleet-lab")
fi
if (( ct01 )); then
    install -m 0644 tests/qemu/ct01-site-power.json "$stage/checkpoint/site-power.json"
    install -m 0755 "$build/tests/sbk-edge-ct01-site-power-lab" "$stage/bin/ct01-site-power-lab"
    apps+=("$stage/bin/ct01-site-power-lab")
fi
if (( ct02 )); then touch "$stage/checkpoint/ct02"; fi
if (( ct04 )); then touch "$stage/checkpoint/ct04"; fi
if (( nb03 )); then
    nb03_config=tests/qemu/nb03-evn-read.json
    if (( nb03_control )); then nb03_config=tests/qemu/nb03-evn-control.json; fi
    if (( nb03_solarbk )); then nb03_config=tests/qemu/nb03-solarbk.json; fi
    if (( nb03_iec104 )); then nb03_config=tests/qemu/nb03-iec104.json; fi
    if (( nb03_iec104_control )); then nb03_config=tests/qemu/nb03-iec104-control.json; fi
    if (( nb03_iec104_archive )); then
        nb03_config=tests/qemu/nb03-iec104-archive.json
        mkdir -m 0700 "$stage/archive"
        touch "$stage/checkpoint/iec104-archive"
    fi
    install -m 0644 "$nb03_config" "$stage/checkpoint/nb03-evn-read.json"
fi
if (( nb03_iec104_connector )); then
    install -m 0644 tests/qemu/nb03_iec104_master.py "$stage/checkpoint/nb03_iec104_master.py"
    connector_stage="$scratch/connector-package"
    env "LD_LIBRARY_PATH=$cross/usr/lib/x86_64-linux-gnu" cmake --install "$build" --prefix "$connector_stage" \
        --strip --component Connector > "$evidence/connector-install.log"
    tar -C "$connector_stage" -czf "$evidence/connector-arm64.tar.gz" \
        bin/sbk-edge-connector share/sbk-edge/examples/connector.example.json
    (cd "$evidence" && sha256sum connector-arm64.tar.gz > connector-arm64.tar.gz.sha256)
    install -m 0755 "$connector_stage/bin/sbk-edge-connector" "$stage/bin/sbk-edge-connector"
    apps+=("$stage/bin/sbk-edge-connector")
    touch "$stage/checkpoint/iec104-connector"
    if (( runtime_polling )); then
        touch "$stage/checkpoint/runtime-polling"
        install -m 0644 tests/integration/runtime_polling_test.py "$stage/tests/integration/runtime_polling_test.py"
    fi
    if (( manager_polling )); then
        touch "$stage/checkpoint/manager-polling"
        if (( startup_reset )); then touch "$stage/checkpoint/startup-reset"; fi
        if (( service_permissions )); then touch "$stage/checkpoint/service-permissions"; fi
        if (( service_health )); then touch "$stage/checkpoint/service-health"; fi
        if (( time_service )); then touch "$stage/checkpoint/time-service"; fi
        if (( ota_confirmation )); then touch "$stage/checkpoint/ota-confirmation"; fi
        service_stage="$scratch/service-package"
        for component in RuntimeService GatewayDevelopment; do
            env "LD_LIBRARY_PATH=$cross/usr/lib/x86_64-linux-gnu" cmake --install "$build" --prefix "$service_stage" \
                --strip --component "$component" >> "$evidence/service-install.log"
        done
        if (( ota_confirmation )); then
            env "LD_LIBRARY_PATH=$cross/usr/lib/x86_64-linux-gnu" cmake --install "$build" --prefix "$service_stage" \
                --strip --component UpdateDevelopment >> "$evidence/service-install.log"
            install -m 0755 "$service_stage/bin/sbk-edge-update-lab" "$stage/bin/sbk-edge-update-lab"
            apps+=("$stage/bin/sbk-edge-update-lab")
        fi
        tar -C "$service_stage" -czf "$evidence/gateway-development-arm64.tar.gz" bin libexec share
        (cd "$evidence" && sha256sum gateway-development-arm64.tar.gz > gateway-development-arm64.tar.gz.sha256)
        install -m 0755 "$service_stage/bin/sbk-edge-runtime-service" "$stage/bin/sbk-edge-runtime-service"
        install -m 0755 "$service_stage/bin/sbk-edge-manager-config-lab" "$stage/bin/manager-lab"
        apps+=("$stage/bin/sbk-edge-runtime-service")
        install -m 0644 "$service_stage/libexec/sbk-edge/sbk-edge-supervisor.py" "$stage/checkpoint/sbk-edge-supervisor.py"
        install -m 0644 "$service_stage/libexec/sbk-edge/sbk-edge-provision.py" "$stage/checkpoint/sbk-edge-provision.py"
        for helper in runtime_polling_test.py manager_polling_test.py gateway_boot_test.py gateway_permissions.py gateway_health.py gateway_time.py; do
            install -m 0644 "tests/integration/$helper" "$stage/tests/integration/$helper"
        done
        if (( ota_confirmation )); then
            install -m 0644 tests/integration/gateway_update.py "$stage/tests/integration/gateway_update.py"
            install -m 0644 tests/integration/gateway_catalog.py "$stage/tests/integration/gateway_catalog.py"
            install -m 0644 tests/integration/gateway_ota_health.py "$stage/tests/integration/gateway_ota_health.py"
            python3 -B - "$stage/tests/integration" > "$evidence/ota-helper-import.log" <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, sys.argv[1])
import gateway_update
import gateway_catalog
import gateway_ota_health
for module in (gateway_update, gateway_catalog, gateway_ota_health):
    assert Path(module.__file__).resolve().parent == Path(sys.argv[1]).resolve()
assert callable(gateway_update.config_context_values)
print('OTA_HELPER_IMPORT_OK')
PY
        fi
    fi
fi
if (( ct03 )); then
    install -m 0644 tests/qemu/ct03-site-power.json "$stage/checkpoint/site-power.json"
    python3 - "$stage/fixtures/2/lab-2eth.hardware.json" "$stage/checkpoint/ct03-rtu.json" <<'PY'
import json
from pathlib import Path
import sys

base, output = map(Path, sys.argv[1:])
hardware = json.loads(base.read_text())
inventory = json.loads(Path("configs/lab/lab-3rs485-4eth.hardware.json").read_text())
[branch] = [port for port in inventory["rs485_ports"] if port["id"] == "rs485_3"]
hardware["rs485_ports"].append(branch)
hardware["profile_id"] = "lab-ct03-rtu-3rs485-2eth"
output.write_text(json.dumps(hardware) + "\n")
PY
fi
strip_apps=()
for app in "${apps[@]}"; do
    readelf -h "$app" | grep -Eq 'Machine:[[:space:]]*AArch64'
    readelf -l "$app" | grep -Fq '/lib/ld-linux-aarch64.so.1'
    readelf -h -l -d "$app" >> "$evidence/elf-abi.log"
    if (( ! dv01_manager_fleet && ! mx02 )) && [[ "${app##*/}" != sbk-edge-connector ]]; then strip_apps+=("$app"); fi
done
if (( ${#strip_apps[@]} )); then
    env "LD_LIBRARY_PATH=$cross/usr/lib/x86_64-linux-gnu" \
        "$cross/usr/bin/aarch64-linux-gnu-strip" --strip-all "${strip_apps[@]}"
fi
if (( nb03_iec104_connector )); then
    cmp -- "$connector_stage/bin/sbk-edge-connector" "$stage/bin/sbk-edge-connector"
fi
env "LD_LIBRARY_PATH=$cross/usr/lib/x86_64-linux-gnu" \
    "$cross/usr/bin/qemu-aarch64" -L "$stage" "$stage/bin/hardware-validate" \
    --validate-hardware --hardware-config "$stage/fixtures/2/lab-2eth.hardware.json" --profile-256-mib \
    > "$evidence/abi-smoke.log" 2>&1 || { cat "$evidence/abi-smoke.log"; exit 1; }

if (( dv01_manager_fleet || mx02 )); then
    : > "$evidence/modules.txt"
else
    depmod -b "$kernel" "$kver" 2> "$evidence/depmod.log"
    for name in veth udp_diag; do
        modprobe -d "$kernel" -S "$kver" --show-depends "$name"
    done > "$evidence/modules.txt"
fi
: > "$stage/modules/load-order"
while read -r action module _; do
    [[ $action == insmod ]] || continue
    filename=${module##*/}
    name=${filename%.zst}
    [[ ! -e "$stage/modules/$name" ]] || continue
    if [[ $filename == *.zst ]]; then
        "$host/usr/bin/zstd" -q -d "$module" -o "$stage/modules/$name"
    else
        cp -- "$module" "$stage/modules/$name"
    fi
    printf '%s\n' "$name" >> "$stage/modules/load-order"
done < "$evidence/modules.txt"

read -r wan_mac lan_mac < <(python3 -c '
import json, re, sys
with open(sys.argv[1]) as stream:
    nics = json.load(stream)
assert set(nics) == {"eth_1", "eth_2"} and len(set(nics.values())) == 2
assert all(re.fullmatch(r"52:54:00(:[0-9a-f]{2}){3}", mac) for mac in nics.values())
print(nics["eth_1"], nics["eth_2"])
' "$stage/checkpoint/nics.json")

root_disk="$scratch/root.ext4"
store_disk="$scratch/store.ext4"
truncate -s 192M "$root_disk"
mke2fs -q -F -t ext4 -d "$stage" "$root_disk"
truncate -s 64M "$store_disk"
mke2fs -q -F -t ext4 "$store_disk"
vmlinuz="$kernel/boot/vmlinuz-$kver"
sha256sum "${qemu_debs[@]}" "${kernel_debs[@]}" "${user_debs[@]}" "${rtu_debs[@]}" "$vmlinuz" \
    "$root_disk" "$store_disk" "${apps[@]}" "$stage/fixtures/2/"*.json dependencies.lock.json \
    tools/qemu/{build-arm64-wan-lan.sh,run-arm64-wan-lan-256mib.sh} cmake/{toolchains/qemu-arm64.cmake,ZeroMqDependencies.cmake} \
    tests/qemu/wan-lan-256mib* tests/integration/{net_agent_dhcp_netns_test.py,net_agent_test.py} \
    tests/fixtures/config/net-agent/{dhcp-2eth.json,dhcp_event.py} > "$evidence/inputs.sha256"
if (( dv01 )); then
    sha256sum CMakeLists.txt tests/qemu/dv01-rtu-lab.cpp tests/fixtures/profiles/{pm5300_golden.hpp,sg33cx_golden.hpp} \
        libs/protocols/modbus/{CMakeLists.txt,src/pty_rtu_pool.cpp} \
        libs/protocols/modbus/include/sbk_edge/modbus/{pty_rtu_pool.hpp,read_status.hpp} \
        libs/profiles/{CMakeLists.txt,modbus_read_schema.hpp.in,src/modbus_read_profile.cpp,include/sbk_edge/profiles/modbus_read_profile.hpp} \
        schemas/device-modbus-read-v{1,2,3}.schema.json \
        >> "$evidence/inputs.sha256"
fi
if (( dv02 )); then
    sha256sum tests/qemu/dv02-tcp-lab.cpp tests/fixtures/profiles/eh12_golden.hpp tests/unit/transport/transaction_scheduler_test.cpp \
        libs/protocols/modbus/{src/tcp_pool.cpp,include/sbk_edge/modbus/tcp_pool.hpp} \
        libs/profiles/{src/eh12_health.cpp,include/sbk_edge/profiles/eh12_health.hpp} \
        libs/domain/{src/storage_feedback.cpp,src/storage_command_trace.cpp,include/sbk_edge/domain/storage_feedback.hpp,include/sbk_edge/domain/storage_command_trace.hpp} \
        libs/transport/{CMakeLists.txt,src/transaction_scheduler.cpp,include/sbk_edge/transport/transaction_scheduler.hpp} \
        libs/control/CMakeLists.txt libs/control/src/{command_arbitration,bess_dispatch,tou_schedule}.cpp \
        libs/control/include/sbk_edge/control/{command_arbitration,bess_dispatch,tou_schedule}.hpp \
        >> "$evidence/inputs.sha256"
fi
if (( dv01 || dv02 )); then
    sha256sum tests/qemu/{device-snapshot-lab.hpp,site-power-projection-lab.hpp} \
        libs/domain/{CMakeLists.txt,src/device_snapshot.cpp,src/device_snapshot_slot.cpp} \
        libs/domain/include/sbk_edge/domain/{device_snapshot.hpp,device_snapshot_slot.hpp,point_catalog.def} \
        >> "$evidence/inputs.sha256"
fi
if (( dv04 )); then sha256sum "$meter_config" >> "$evidence/inputs.sha256"; fi
if (( sg33cx )); then sha256sum "$inverter_config" >> "$evidence/inputs.sha256"; fi
if (( dv05 )); then sha256sum "$pcs_config" >> "$evidence/inputs.sha256"; fi
if (( dv06 )); then
    sha256sum tests/qemu/dv06-fleet.json tests/qemu/dv06-fleet-lab.cpp \
        libs/transport/{src/transaction_scheduler.cpp,include/sbk_edge/transport/transaction_scheduler.hpp} >> "$evidence/inputs.sha256"
fi
if (( ct01 )); then
    sha256sum tests/CMakeLists.txt tests/qemu/{ct01-site-power.json,ct01-site-power-lab.cpp,evn-read-lab.hpp,evn-control-lab.hpp} \
        libs/control/src/{site_power,anti_export,solar_ceiling}.cpp \
        libs/control/include/sbk_edge/control/{site_power,anti_export,solar_ceiling}.hpp >> "$evidence/inputs.sha256"
fi
if (( nb03 )); then
    sha256sum tests/qemu/nb03-lan-master.py "$nb03_config" libs/protocols/northbound/CMakeLists.txt \
        libs/protocols/northbound/src/{evn_telemetry,grid_limit}.cpp \
        libs/protocols/northbound/include/sbk_edge/northbound/{evn_telemetry,grid_limit}.hpp \
        libs/protocols/modbus/{src/evn_registers.cpp,src/evn_read_tcp.cpp,include/sbk_edge/modbus/evn_registers.hpp,include/sbk_edge/modbus/evn_read_tcp.hpp} \
        libs/control/{src/grid_limit_owner.cpp,include/sbk_edge/control/grid_limit_owner.hpp} \
        >> "$evidence/inputs.sha256"
fi
if (( nb03_solarbk )); then
    sha256sum libs/protocols/modbus/src/{solarbk_registers,solarbk_control}.cpp \
        libs/protocols/modbus/include/sbk_edge/modbus/{solarbk_registers,solarbk_control}.hpp \
        libs/control/{src/site_policy_owner.cpp,include/sbk_edge/control/site_policy_owner.hpp} >> "$evidence/inputs.sha256"
fi
if (( nb03_iec104 )); then
    sha256sum tests/qemu/{iec104-read-lab.hpp,nb03_iec104_master.py} \
        libs/protocols/iec104/{CMakeLists.txt,src/evn_monitoring.cpp,src/evn_control.cpp,include/sbk_edge/iec104/evn_monitoring.hpp,include/sbk_edge/iec104/evn_control.hpp} \
        libs/protocols/iec104/include/sbk_edge/iec104/{evn_listener,evn_listener_ports}.hpp \
        >> "$evidence/inputs.sha256"
fi
if (( nb03_iec104_archive )); then
    archive_disk="$scratch/iec104-archive.ext4"
    truncate -s 16M "$archive_disk"
    mke2fs -q -F -t ext4 -m 0 "$archive_disk"
    sha256sum "$archive_disk" "$nb03_config" libs/protocols/iec104/include/sbk_edge/iec104/evn_archive_worker.hpp \
        libs/protocols/iec104/{src/evn_archive_store.cpp,include/sbk_edge/iec104/evn_archive.hpp,include/sbk_edge/iec104/evn_archive_store.hpp} \
        cmake/SqliteArchiveDependency.cmake >> "$evidence/inputs.sha256"
fi
if (( nb03_iec104_connector )); then
    sha256sum apps/connector/{CMakeLists.txt,main.cpp} packaging/connector/connector.example.json \
        apps/runtime/{ipc_lab.cpp,include/sbk_edge/runtime/evn_telemetry_slot.hpp} \
        schemas/ipc/runtime_read/v1/runtime_read.proto >> "$evidence/inputs.sha256"
fi
if (( ct03 )); then
    sha256sum tests/qemu/ct03-site-power.json configs/lab/lab-3rs485-4eth.hardware.json \
        "$stage/checkpoint/ct03-rtu.json" "$stage/checkpoint/site-power.json" >> "$evidence/inputs.sha256"
fi
cp -- "$build/package-inputs.sha256" "$evidence/build-packages.sha256"

qemu=(env "LD_LIBRARY_PATH=$host/usr/lib/x86_64-linux-gnu:$host/lib/x86_64-linux-gnu" "$host/usr/bin/qemu-system-aarch64")
qemu_binary=("${qemu[@]}")
"${qemu[@]}" -version > "$evidence/qemu-version.log"
boot_args='console=ttyAMA0 root=/dev/vda rootfstype=ext4 ro rootwait init=/init panic=1 quiet'
if (( archive_crash )); then boot_args+=' sbk_archive_crash=1'; fi
wan_net='user,id=wan,restrict=on,net=192.0.2.0/24'
lan_net='user,id=lan,restrict=on,net=198.51.100.0/24'
if (( direct )); then
    n3=$(realpath -e -- "${SBK_N3_TOOLS:-build/nt02-n3-tools}")
    supervisor=$(stat -Lc '%d:%i' /proc/self/ns/net)
    sha256sum tools/qemu/direct-virtio-peer.sh "$n3/dnsmasq/usr/sbin/dnsmasq" >> "$evidence/inputs.sha256"
    qemu=(unshare --net -- bash "$repo/tools/qemu/direct-virtio-peer.sh" "$supervisor" "$n3" "$evidence" "${qemu[@]}")
    if (( nb03 )); then
        qemu=(env "SBK_NB03_CONFIG=$repo/$nb03_config" "SBK_NB03_SERIAL=$scratch/evn-serial.log" \
            "SBK_NB03_CONTROL=$((nb03_control || nb03_iec104_control || nb03_iec104_archive))" \
            SBK_NB03_ARCHIVE_BOOT=1 "SBK_RUNTIME_POLLING=$runtime_polling" "SBK_MANAGER_POLLING=$manager_polling" "SBK_STARTUP_RESET=$startup_reset" "SBK_SERVICE_HEALTH=$service_health" "SBK_TIME_SERVICE=$time_service" "${qemu[@]}")
    fi
    wan_net='tap,id=wan,ifname=qemu_wan,script=no,downscript=no'
    lan_net='tap,id=lan,ifname=qemu_lan,script=no,downscript=no'
    boot_args+=' sbk_direct_virtio=1'
fi
if (( runtime_polling )); then
    sha256sum apps/runtime/device_polling.cpp apps/runtime/include/sbk_edge/runtime/device_polling.hpp \
        apps/runtime/ipc_lab.cpp apps/runtime/include/sbk_edge/runtime/evn_telemetry_slot.hpp \
        tests/integration/runtime_polling_test.py tests/qemu/runtime-polling-master.py \
        tests/qemu/dv01-rtu-lab.cpp tests/qemu/dv02-tcp-lab.cpp >> "$evidence/inputs.sha256"
fi
if (( manager_polling )); then
    sha256sum apps/manager/polling_owner.cpp apps/runtime/{device_polling,polling_apply,managed_main}.cpp \
        libs/config/src/polling_config.cpp schemas/ipc/manager_config/v1/manager_config.proto \
        packaging/service/sbk-edge-supervisor.py tests/integration/{manager_polling_test,gateway_boot_test}.py \
        tests/qemu/manager-polling-master.py >> "$evidence/inputs.sha256"
    sha256sum "$evidence/gateway-development-arm64.tar.gz" packaging/service/*.json schemas/polling-v1.schema.json \
        >> "$evidence/inputs.sha256"
    sha256sum apps/manager/development_reset.hpp apps/manager/config_ipc_lab.cpp >> "$evidence/inputs.sha256"
    sha256sum packaging/service/sbk-edge-provision.py tests/integration/gateway_permissions.py \
        platform/linux/src/ipc_host.cpp platform/linux/include/sbk_edge/platform/linux/ipc_host.hpp >> "$evidence/inputs.sha256"
    sha256sum platform/linux/src/netlink_ipv4.cpp platform/linux/include/sbk_edge/platform/linux/netlink_ipv4.hpp \
        tests/unit/net_agent/net_agent_lab.cpp tests/integration/gateway_health.py \
        libs/protocols/northbound/include/sbk_edge/northbound/telemetry_health.hpp \
        libs/ipc/include/sbk_edge/ipc/development/health_report.hpp apps/runtime/polling_apply.cpp apps/runtime/managed_main.cpp >> "$evidence/inputs.sha256"
fi
if (( time_service )); then
    sha256sum libs/time/{src/time_service.cpp,include/sbk_edge/time/time_service.hpp,CMakeLists.txt} \
        platform/linux/{src/time_source.cpp,include/sbk_edge/platform/linux/time_source.hpp} \
        apps/{manager/time_owner.hpp,connector/time_client.hpp} tests/integration/gateway_time.py >> "$evidence/inputs.sha256"
fi
if (( ota_confirmation )); then
    sha256sum libs/update/{CMakeLists.txt,src/*.cpp,src/*.hpp,include/sbk_edge/update/*.hpp,include/sbk_edge/update/development/*.hpp} \
        apps/update-agent/{CMakeLists.txt,lab_main.cpp} tests/integration/gateway_update.py \
        tests/integration/gateway_boot_test.py tests/integration/gateway_ota_health.py CMakeLists.txt >> "$evidence/inputs.sha256"
    sha256sum apps/update-agent/{manager_catalog.cpp,catalog_main.cpp,catalog_main.hpp,include/sbk_edge/update/development/manager_catalog.hpp} \
        apps/manager/{config_catalog.cpp,config_catalog_ipc.cpp,config_owner.cpp,polling_owner.cpp,CMakeLists.txt} \
        libs/storage/{src/config_catalog.cpp,include/sbk_edge/storage/config_catalog.hpp} \
        schemas/ipc/manager_config/v1/manager_config.proto tests/integration/gateway_catalog.py \
        apps/connector/archive_publisher.hpp apps/manager/{archive_catalog_ipc.cpp,include/sbk_edge/manager/archive_catalog_ipc.hpp} \
        libs/protocols/iec104/{src/evn_archive_catalog.cpp,include/sbk_edge/iec104/evn_archive_catalog.hpp} >> "$evidence/inputs.sha256"
fi
timing=(-accel tcg,thread=single)
if (( ! wall_clock )); then timing+=(-icount shift=0,sleep=off); fi
qmp_args=()
store_snapshot=on
if (( manager_polling || dv01_manager_fleet || mx02 )); then store_snapshot=off; fi
if (( carrier_probe )); then qmp_args=(-qmp "unix:$scratch/carrier.qmp,server=on,wait=off"); fi
qemu_args=(-machine virt "${timing[@]}" -cpu cortex-a53 -smp 2 -m 256
    -L "$host/usr/share/qemu" -display none -monitor none -serial stdio -no-reboot
    "${qmp_args[@]}" -netdev "$wan_net" -device "virtio-net-device,id=wan_nic,netdev=wan,mac=$wan_mac"
    -netdev "$lan_net" -device "virtio-net-device,netdev=lan,mac=$lan_mac"
    -drive "file=$root_disk,format=raw,if=none,id=root,snapshot=on" -device virtio-blk-pci,drive=root,addr=0x4
    -drive "file=$store_disk,format=raw,if=none,id=store,snapshot=$store_snapshot" -device virtio-blk-pci,drive=store,addr=0x5)
if (( nb03_iec104_archive )); then
    qemu_args+=(-drive "file=$archive_disk,format=raw,if=none,id=archive" -device virtio-blk-pci,drive=archive,addr=0x6)
fi
qemu_args+=(-kernel "$vmlinuz" -append "$boot_args")
printf '%q ' "${qemu[@]}" "${qemu_args[@]}" > "$evidence/qemu-command.txt"
printf '\n' >> "$evidence/qemu-command.txt"
log="$evidence/serial.log"
host_timeout=120s
if (( nb03_iec104_control || nb03_iec104_archive || runtime_polling )); then host_timeout=180s; fi
if (( manager_polling )); then host_timeout=300s; fi
if (( time_service )); then host_timeout=360s; fi
# OTA adds live catalog faults and confirmation after the time-service phases.
# Keep this outer host budget below the peer's 600s DHCP lease; guest deadlines
# and original catalog validity remain unchanged.
if (( ota_confirmation )); then host_timeout=540s; fi
if (( dv01_manager_fleet || mx02 )); then
    phases=(apply reopen rollback)
    marker=DV01_CP2
    phase_key=sbk_dv01_phase
    if (( mx02 )); then
        phases=(apply rollback reopen)
        marker=MX02_CP2
        phase_key=sbk_mx02_phase
    fi
    for phase in "${phases[@]}"; do
        qemu_args[-1]="$boot_args $phase_key=$phase"
        printf '%q ' "${qemu[@]}" "${qemu_args[@]}" > "$evidence/$phase.qemu-command.txt"
        printf '\n' >> "$evidence/$phase.qemu-command.txt"
        serial="$evidence/$phase.serial.log"
        status=0
        timeout --kill-after=5s 300s "${qemu[@]}" "${qemu_args[@]}" < /dev/null > "$serial" 2>&1 || status=$?
        printf '%s\n' "$status" > "$evidence/$phase.qemu-exit"
        sha256sum "$store_disk" > "$evidence/$phase.store.sha256"
        if (( status )) || ! grep -q '^WAN_LAN_GUEST_EXIT=0' "$serial"; then
            tail -n 35 "$serial"
            exit 1
        fi
        grep "^${marker}_RAM " "$serial" | tr -d '\r' > "$evidence/$phase.memory.log"
        grep "^${marker}_RESULT " "$serial" | cut -d ' ' -f 2- | tr -d '\r' > "$evidence/$phase.json"
        python3 - "$evidence/$phase.json" "$phase" "$marker" <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as report:
    result = json.load(report)
    expected = {sys.argv[2]}
    if sys.argv[3] == "MX02_CP2":
        expected.add("memory_checks")
        assert result["memory_checks"]
    assert set(result) == expected
PY
    done
    exit 0
fi
if (( carrier_probe )); then
    # The observer tails a live file. Keep concurrent reads/writes on Linux fs.
    carrier_serial="$scratch/carrier-serial.log"
    if (( nb03 )); then carrier_serial="$scratch/evn-serial.log"; fi
    touch "$carrier_serial"
    probe_status=0
    timeout --kill-after=5s "$host_timeout" python3 tests/qemu/wan-lan-256mib-carrier.py "$scratch/carrier.qmp" "$carrier_serial" \
        "$evidence/carrier-actions.log" "${qemu[@]}" "${qemu_args[@]}" || probe_status=$?
    cp -- "$carrier_serial" "$log"
    if (( probe_status )); then tail -n 60 "$log"; exit "$probe_status"; fi
else
    vmm_log="$log"
    if (( nb03 )); then vmm_log="$scratch/evn-serial.log"; fi
    vmm_status=0
    timeout --kill-after=5s "$host_timeout" "${qemu[@]}" "${qemu_args[@]}" > "$vmm_log" 2>&1 || vmm_status=$?
    if [[ "$vmm_log" != "$log" ]]; then cp -- "$vmm_log" "$log"; fi
    if (( vmm_status )); then tail -n 60 "$log"; exit "$vmm_status"; fi
fi
grep -qFx 'WAN_LAN_GUEST_EXIT=0' <(tr -d '\r' < "$log") || { tail -n 60 "$log"; exit 1; }
if (( nb03 )); then test -s "$evidence/evn-lan-master.json"; fi
if (( pty_probe )); then
    grep '^PTY_PROBE_RESULT ' "$log" | tr -d '\r' > "$evidence/pty-result.txt"
    cat "$evidence/pty-result.txt"
fi
if (( dv01 )); then
    grep '^{"buses":.*"event":"rtu_check"' "$log" | tr -d '\r' > "$evidence/dv01-check.json"
    cat "$evidence/dv01-check.json"
fi
if (( dv02 )); then
    grep -qFx 'TRANSACTION_SCHEDULER_RESULT ok' <(tr -d '\r' < "$log")
    grep '^{"event":"tcp_check"' "$log" | tr -d '\r' > "$evidence/dv02-check.json"
    cat "$evidence/dv02-check.json"
fi
grep '^WAN_LAN_RESULT ' "$log" | tr -d '\r' > "$evidence/result.txt"
if (( nb03_iec104_archive )); then
    sha256sum "$archive_disk" > "$evidence/archive-after-first-boot.sha256"
    reboot_evidence="$evidence/reboot"
    mkdir -- "$reboot_evidence"
    reboot_live="$scratch/evn-serial-reboot.log"
    reboot=(env "SBK_NB03_CONFIG=$repo/$nb03_config" "SBK_NB03_SERIAL=$reboot_live" SBK_NB03_CONTROL=1 SBK_NB03_ARCHIVE_BOOT=2
        unshare --net -- bash "$repo/tools/qemu/direct-virtio-peer.sh" "$supervisor" "$n3" "$reboot_evidence" "${qemu_binary[@]}")
    qemu_args[-1]+=' sbk_archive_boot=2'
    printf '%q ' "${reboot[@]}" "${qemu_args[@]}" > "$reboot_evidence/qemu-command.txt"
    printf '\n' >> "$reboot_evidence/qemu-command.txt"
    reboot_status=0
    timeout --kill-after=5s "$host_timeout" "${reboot[@]}" "${qemu_args[@]}" > "$reboot_live" 2>&1 || reboot_status=$?
    cp -- "$reboot_live" "$reboot_evidence/serial.log"
    if (( reboot_status )); then tail -n 45 "$reboot_live"; exit "$reboot_status"; fi
    grep -qFx 'WAN_LAN_GUEST_EXIT=0' <(tr -d '\r' < "$reboot_live")
    grep '^WAN_LAN_RESULT ' "$reboot_live" | tr -d '\r' > "$reboot_evidence/result.txt"
    test -s "$reboot_evidence/evn-lan-master.json"
    sha256sum "$archive_disk" > "$evidence/archive-after-second-boot.sha256"
    python3 - "$evidence" "$archive_crash" <<'PY'
import json
from pathlib import Path
import sys

evidence = Path(sys.argv[1])
def outcome(root):
    return json.loads((root / 'result.txt').read_text().split(' ', 1)[1])['evn_northbound']['iec104']['archive']

first, reboot = outcome(evidence), outcome(evidence / 'reboot')
assert first['boot_id'] != reboot['boot_id']
assert first['checkpoint']['cursor'] == reboot['initial']['cursor'] == 3
assert reboot['checkpoint']['cursor'] == 7
if sys.argv[2] == '1':
    stopped = first['process_exit']
    assert stopped['mode'] == 'sigkill'
    assert stopped['main_db_cursor'] < first['checkpoint']['cursor']
    assert stopped['wal_bytes'] > 32
    assert reboot['process_exit']['mode'] == 'clean'
PY
fi
if (( manager_polling )); then
    sha256sum "$store_disk" > "$evidence/store-after-first-boot.sha256"
    reboot_evidence="$evidence/reboot"
    mkdir -- "$reboot_evidence"
    reboot_live="$scratch/evn-serial-reboot.log"
    reboot=(env "SBK_NB03_CONFIG=$repo/$nb03_config" "SBK_NB03_SERIAL=$reboot_live" SBK_MANAGER_POLLING=1 SBK_MANAGER_BOOT=2 "SBK_STARTUP_RESET=$startup_reset" "SBK_SERVICE_HEALTH=$service_health" "SBK_TIME_SERVICE=$time_service"
        unshare --net -- bash "$repo/tools/qemu/direct-virtio-peer.sh" "$supervisor" "$n3" "$reboot_evidence" "${qemu_binary[@]}")
    qemu_args[-1]+=' sbk_manager_boot=2'
    printf '%q ' "${reboot[@]}" "${qemu_args[@]}" > "$reboot_evidence/qemu-command.txt"
    reboot_status=0
    timeout --kill-after=5s "$host_timeout" "${reboot[@]}" "${qemu_args[@]}" > "$reboot_live" 2>&1 || reboot_status=$?
    cp -- "$reboot_live" "$reboot_evidence/serial.log"
    if (( reboot_status )); then tail -n 55 "$reboot_live"; exit "$reboot_status"; fi
    grep -qFx 'WAN_LAN_GUEST_EXIT=0' <(tr -d '\r' < "$reboot_live")
    grep '^WAN_LAN_RESULT ' "$reboot_live" | tr -d '\r' > "$reboot_evidence/result.txt"
    test -s "$reboot_evidence/evn-lan-master.json"
    sha256sum "$store_disk" > "$evidence/store-after-second-boot.sha256"
    python3 - "$evidence" "$startup_reset" "$service_permissions" "$service_health" <<'PY'
import json
from pathlib import Path
import sys

evidence = Path(sys.argv[1])
def outcome(root):
    return json.loads((root / 'result.txt').read_text().split(' ', 1)[1])['manager_polling']

first, second = outcome(evidence), outcome(evidence / 'reboot')
assert first['boot_id'] != second['boot_id']
assert first['archive_lineage']['lineage'] == second['archive_lineage']['lineage']
assert first['archive_lineage']['observations']['final']['last_sequence'] <= second['archive_lineage']['observations']['boot_live']['last_sequence']
assert first['revision'] == second['initial_revision'] == second['revision'] == (1 if sys.argv[2] == '1' else 4)
if sys.argv[2] == '1':
    assert first['factory_reset']['outcome'] == 'completed'
    assert first['epoch'] == second['initial_epoch'] == second['epoch']
    assert first['epoch'] != first['initial_epoch']
    assert first['services']['connector']['restarts'] == first['injected_connector_restarts'] == 1
    assert second['services']['connector']['restarts'] == second['injected_connector_restarts'] == 0
    assert first['lan_gate_closed'] and second['lan_gate_closed']
if sys.argv[3] == '1':
    for report in (first, second):
        assert report['provisioning']['idempotent'] and report['provisioning']['denied_operations'] == 4
        assert report['provisioning']['uids'] == {'manager': 21001, 'runtime': 21002, 'connector': 21003}
        assert report['network_identity_verified']
    assert first['provisioning']['identity_sha256'] == second['provisioning']['identity_sha256']
if sys.argv[4] == '1':
    assert all(first['health_faults'].values())
    for report in (first, second):
        for phase, health in report['health_observations'].items():
            if phase.startswith('rollback'):
                assert health['state'] == 'degraded' and not health['trial_candidate']
            else:
                assert health['state'] == 'healthy' and health['trial_candidate']
if first.get('ota_confirmation'):
    for report in (first, second):
        catalog = report['ota_confirmation']['manager_catalog']
        assert not catalog['config_owners_only'] and not catalog['install_authority']
        assert catalog['uid'] == 21005 and catalog['denied_operations'] == 7
        assert catalog['requires_time_policy'] and catalog['time_policy_verified']
        assert catalog['time_policy']['version']['binding'] == 'time-policy-v1'
        assert catalog['time_policy']['generation_metadata_format'] == 2
        assert catalog['time_policy']['documents'] == [{'name': 'time.json', 'schema_id': 'sbk.config.time', 'schema_version': '1'}]
        assert set(catalog['owners']) == {'primary', 'polling'}
        assert catalog['archive']['branch'] == report['archive_lineage']['lineage']['branch']
    assert first['ota_confirmation']['manager_catalog']['archive_stall_blocked']
    assert first['ota_confirmation']['manager_catalog']['archive']['branch'] == second['ota_confirmation']['manager_catalog']['archive']['branch']
    assert first['ota_confirmation']['manager_catalog']['archive']['producer'] != second['ota_confirmation']['manager_catalog']['archive']['producer']
    assert first['ota_confirmation']['manager_catalog']['stall_blocked']
    assert second['ota_confirmation']['manager_catalog']['reboot_pair_preserved']
    assert first['ota_confirmation']['manager_catalog']['owners'] == second['ota_confirmation']['manager_catalog']['owners']
    a, b = (report['ota_confirmation']['manager_catalog']['time_policy'] for report in (first, second))
    for field in ('version', 'hardware_sha256', 'content_sha256', 'generation_metadata_format', 'store_metadata_format', 'documents'):
        assert a[field] == b[field]
    assert a['producer'] != b['producer']
PY
fi
cat "$evidence/result.txt"
