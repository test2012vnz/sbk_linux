#!/usr/bin/env bash
set -euo pipefail

if (( $# < 2 )); then
    echo 'Usage: run-arm64-user-test.sh TOOLCHAIN_ROOT DYNAMIC_TEST [ARGS...]' >&2
    exit 2
fi
toolchain_root=$(realpath -e -- "$1")
test_binary=$(realpath -e -- "$2")
shift 2
emulator="$toolchain_root/usr/bin/qemu-aarch64"
loader="$toolchain_root/lib/ld-linux-aarch64.so.1"
if [[ ! -x "$emulator" || ! -f "$loader" || ! -f "$test_binary" ]]; then
    echo 'ARM64 emulator, dynamic loader or test executable is missing' >&2
    exit 2
fi
# -L sysroot rewrites open("/") but not subsequent relative openat calls;
# descriptor-based path verification would walk a different filesystem root.
# Run the target loader explicitly so -L / preserves actual path semantics.
# Host QEMU needs its x86 libraries; the ARM process gets only ARM library paths.
exec env "LD_LIBRARY_PATH=$toolchain_root/usr/lib/x86_64-linux-gnu" \
    "$emulator" -cpu cortex-a53 -U LD_LIBRARY_PATH -L / "$loader" \
    --library-path "$toolchain_root/usr/lib/aarch64-linux-gnu:$toolchain_root/lib/aarch64-linux-gnu" \
    "$test_binary" "$@"
