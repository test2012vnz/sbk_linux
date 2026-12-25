#!/usr/bin/env bash
set -euo pipefail

dv01=0
dv01_manager_fleet=0
mx02=0
dv02=0
dv06=0
ct01=0
iec104=0
iec104_archive=0
case "${1:-}" in
    --dv01) dv01=1; shift ;;
    --dv01-manager-fleet) dv01=1; dv01_manager_fleet=1; shift ;;
    --mx02-profile-package) dv01=1; mx02=1; shift ;;
    --dv02|--dv03|--dv04|--dv04-sg33cx|--dv05) dv01=1; dv02=1; shift ;;
    --dv06) dv01=1; dv02=1; dv06=1; shift ;;
    --ct01|--ct02|--ct03|--ct04|--nb03|--nb03-control|--nb03-solarbk) dv01=1; dv02=1; ct01=1; shift ;;
    --nb03-iec104|--nb03-iec104-control) dv01=1; dv02=1; ct01=1; iec104=1; shift ;;
    --nb03-iec104-archive|--nb03-iec104-connector|--nb03-runtime-polling|--manager-runtime-polling|--startup-polling-reset) dv01=1; dv02=1; ct01=1; iec104=1; iec104_archive=1; shift ;;
esac
if (( $# != 3 )); then
    echo 'Use --nb03-runtime-polling to build the Runtime-owned polling checkpoint.' >&2
    echo 'Usage: build-arm64-wan-lan.sh [--dv01|--dv02|--dv03|--dv04|--dv04-sg33cx|--dv05|--dv06|--ct01|--ct02|--ct03|--ct04|--nb03|--nb03-control|--nb03-solarbk|--nb03-iec104|--nb03-iec104-control|--nb03-iec104-archive|--nb03-iec104-connector] BUILD_DIR HOST_PROTOC HOST_PROTOC_SHA256' >&2
    exit 2
fi
build=$(realpath -m -- "$1")
protoc=$(realpath -e -- "$2")
protoc_hash=$3
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
cd -- "$repo"
packages=$(realpath -e -- "${SBK_ARM64_PACKAGES:-build/qemu-arm64}")
toolchain_packages=("$packages"/toolchain-debs/*.deb)
user_packages=("$packages"/userspace-debs/*.deb)
emulator_packages=("$packages"/debs/qemu-user_*.deb)
if (( ${#emulator_packages[@]} != 1 )); then
    echo 'Expected one qemu-user package' >&2
    exit 2
fi
printf '%s  %s\n' "$protoc_hash" "$protoc" | sha256sum -c -

export SBK_EDGE_QEMU_ARM64_ROOT="$build/toolchain"
mkdir -p "$SBK_EDGE_QEMU_ARM64_ROOT"
sha256sum "${toolchain_packages[@]}" "${user_packages[@]}" "${emulator_packages[@]}" > "$build/package-inputs.sha256"
if ! cmp -s "$build/package-inputs.sha256" "$SBK_EDGE_QEMU_ARM64_ROOT/package-inputs.sha256"; then
    if [[ -e "$SBK_EDGE_QEMU_ARM64_ROOT/package-inputs.sha256" ]]; then
        echo 'Package inputs changed. Use a new build directory.' >&2
        exit 2
    fi
    for package in "${toolchain_packages[@]}" "${user_packages[@]}" "${emulator_packages[@]}"; do
        dpkg-deb -x "$package" "$SBK_EDGE_QEMU_ARM64_ROOT"
    done
    cp "$build/package-inputs.sha256" "$SBK_EDGE_QEMU_ARM64_ROOT/package-inputs.sha256"
fi
# Ubuntu Noble packages expect the usrmerge link at the sysroot boundary.
if [[ ! -e "$SBK_EDGE_QEMU_ARM64_ROOT/lib" ]]; then
    ln -s usr/lib "$SBK_EDGE_QEMU_ARM64_ROOT/lib"
fi
test -e "$SBK_EDGE_QEMU_ARM64_ROOT/lib/ld-linux-aarch64.so.1"
export LD_LIBRARY_PATH="$SBK_EDGE_QEMU_ARM64_ROOT/usr/lib/x86_64-linux-gnu"

rtu_options=(-DSBK_EDGE_ENABLE_RTU_LAB=OFF)
targets=(sbk-edge-runtime sbk-edge-ipc-lab sbk-edge-manager-config-lab sbk-edge-net-agent-lab sbk-edge-qemu-wan-lan-load)
if (( dv01 )); then
    rtu_debs=(libmodbus5_3.1.10-1ubuntu1_arm64.deb libmodbus-dev_3.1.10-1ubuntu1_arm64.deb)
    rtu="$build/rtu-lab"
    mkdir -p "$rtu"
    (
        cd "$packages/rtu-debs"
        sha256sum -c ../rtu-debs.sha256
        for deb in "${rtu_debs[@]}"; do dpkg-deb -x "$deb" "$rtu"; done
    )
    rtu_options=(-DSBK_EDGE_ENABLE_RTU_LAB=ON "-DSBK_EDGE_RTU_LAB_DEPENDENCY_ROOT=$rtu")
    targets+=(sbk-edge-dv01-rtu-lab)
fi
if (( dv01_manager_fleet )); then targets+=(sbk-edge-runtime-service); fi
if (( mx02 )); then
    targets=(sbk-edge-runtime sbk-edge-dv01-rtu-lab sbk-edge-mx02-profile-package-lab sbk-edge-modbus-profile-package-tests)
fi
tcp_option=-DSBK_EDGE_ENABLE_TCP_LAB=OFF
if (( dv02 )); then
    tcp_option=-DSBK_EDGE_ENABLE_TCP_LAB=ON
    targets+=(sbk-edge-dv02-tcp-lab sbk-edge-transaction-scheduler-tests)
fi
if (( dv06 )); then targets+=(sbk-edge-dv06-fleet-lab); fi
if (( ct01 )); then targets+=(sbk-edge-ct01-site-power-lab); fi
iec104_option=-DSBK_EDGE_ENABLE_IEC104_LAB=OFF
archive_option=-DSBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=OFF
if (( iec104 )); then
    iec104_option=-DSBK_EDGE_ENABLE_IEC104_LAB=ON
    targets+=(sbk-edge-iec104-monitoring-tests)
fi
if (( iec104_archive )); then
    archive_option=-DSBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=ON
    targets+=(sbk-edge-iec104-archive-tests sbk-edge-connector sbk-edge-runtime-service)
fi
cmake -S "$repo" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$repo/cmake/toolchains/qemu-arm64.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    -DSBK_EDGE_ENABLE_QEMU_ARM64=ON -DSBK_EDGE_ENABLE_IPSEC_LAB=OFF \
    -DSBK_EDGE_HOST_PROTOC="$protoc" -DSBK_EDGE_HOST_PROTOC_SHA256="$protoc_hash" \
    "${rtu_options[@]}" "$tcp_option" "$iec104_option" "$archive_option"
cmake --build "$build" --parallel "${SBK_ARM64_BUILD_JOBS:-4}" --target "${targets[@]}"
