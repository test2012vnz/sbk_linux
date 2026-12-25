#!/usr/bin/env bash
set -euo pipefail

if (( $# != 4 )); then
    printf 'Usage: %s BSP_SOURCE IMAGE FACTORY_PARAMETER LINUX_SCRATCH\n' "$0" >&2
    exit 2
fi

bsp=$(realpath -e -- "$1")
image=$(realpath -e -- "$2")
factory_parameter=$(realpath -e -- "$3")
scratch=$(realpath -e -- "$4")
pack="$bsp/tools/linux/Linux_Pack_Firmware/rockdev"
work=$(mktemp -d -- "$scratch/ok3562-image-check-XXXXXX")
trap 'rm -rf -- "$work"' EXIT

mkdir -- "$work/outer" "$work/payload"
sha256sum -- "$image"
"$pack/rkImageMaker" -unpack "$image" "$work/outer"
"$pack/afptool" -unpack "$work/outer/firmware.img" "$work/payload"

for name in parameter.txt boot.img rootfs.img uboot.img recovery.img misc.img oem.img userdata.img MiniLoaderAll.bin; do
    mapfile -d '' -t matches < <(find "$work/payload" -type f -name "$name" -print0)
    if (( ${#matches[@]} != 1 )) || [[ ! -s "${matches[0]}" ]]; then
        printf 'Missing, empty or ambiguous payload: %s\n' "$name" >&2
        exit 1
    fi
    cmp -- "${matches[0]}" "$bsp/rockdev/$name"
    printf 'Identical to build output: %s\n' "$name"
    case "$name" in
        parameter.txt) cmp -- "${matches[0]}" "$factory_parameter" ;;
        boot.img) boot="${matches[0]}" ;;
        rootfs.img) rootfs="${matches[0]}" ;;
    esac
done

dumpimage -l "$boot"
dumpimage -T flat_dt -p 0 -o "$work/boot.dtb" "$boot"
cmp -- "$work/boot.dtb" "$bsp/kernel/arch/arm64/boot/dts/rockchip/OK3562-C-Linux.dtb"
dumpimage -T flat_dt -p 1 -o "$work/boot.kernel" "$boot"
cmp -- "$work/boot.kernel" "$bsp/kernel/arch/arm64/boot/Image"
printf 'Packaged DTB model: '
fdtget -t s "$work/boot.dtb" / model
printf 'Packaged DTB compatible: '
fdtget -t s "$work/boot.dtb" / compatible
recovery="$bsp/rockdev/recovery.img"
dumpimage -l "$recovery"
dumpimage -T flat_dt -p 0 -o "$work/recovery.dtb" "$recovery"
cmp -- "$work/recovery.dtb" "$work/boot.dtb"
dumpimage -T flat_dt -p 1 -o "$work/recovery.kernel" "$recovery"
cmp -- "$work/recovery.kernel" "$work/boot.kernel"
dumpimage -T flat_dt -p 2 -o "$work/recovery.cpio.gz" "$recovery"
cmp -- "$work/recovery.cpio.gz" "$bsp/buildroot/output/OK3562_Linux_recovery/images/rootfs.cpio.gz"
gzip -t -- "$work/recovery.cpio.gz"
e2fsck -fn "$rootfs"
printf 'Verified package, R2 partition map, boot/recovery kernel/DTB/ramdisk and rootfs.\n'
