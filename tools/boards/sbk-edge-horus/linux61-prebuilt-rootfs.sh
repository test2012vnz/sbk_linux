#!/usr/bin/env bash
set -euo pipefail

# Replacement for the pinned R1 mk-prebuild.sh in the build mirror only.
test "${RK_CHIP_FAMILY:?}" = rk3562
test "${RK_BUILDROOT_BASE_CFG:?}" = ok3562-c
test "${RK_ROOTFS_SYSTEM:?}" = buildroot
test "${RK_ROOTFS_TYPE:?}" = ext4
test "${RK_KERNEL_ARCH:?}" = arm64
test "${SBK_BOARD_ID:?}" = sbk-edge-horus

prebuilt="$RK_SDK_DIR/prebuilts/forlinx/rk3562/buildroot/rootfs.ext4"
test -f "$prebuilt" && test ! -L "$prebuilt"
test -f "${SBK_PRISTINE_ROOTFS:?}" && test ! -L "$SBK_PRISTINE_ROOTFS"
stage_dir=$(mktemp -d -- "$(dirname -- "$prebuilt")/sbk-rootfs-XXXXXX")
mnt="$stage_dir/mount"
fuse_pid=
cleanup() {
    if mountpoint -q "$mnt"; then
        fusermount -u "$mnt" || return 1
    fi
    if [[ -n "$fuse_pid" ]]; then
        kill "$fuse_pid" 2>/dev/null || true
        wait "$fuse_pid" 2>/dev/null || true
    fi
    rm -rf -- "$stage_dir"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -- "$mnt" "$stage_dir/modules" "$stage_dir/etc"
image="$stage_dir/rootfs.ext4"
cp --sparse=always -- "$SBK_PRISTINE_ROOTFS" "$image"

"$RK_SDK_DIR/build.sh" kernel
# The BSP rebuilds Image in place for recovery after rootfs. Capture the
# inputs to the normal boot FIT while that kernel and DTB are still current.
cp -- "$RK_SDK_DIR/$RK_KERNEL_IMG" "${SBK_BOOT_SNAPSHOT:?}/kernel.img"
cp -- "$RK_SDK_DIR/$RK_KERNEL_DTB" "$SBK_BOOT_SNAPSHOT/board.dtb"
toolchain="$RK_SDK_DIR/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
make -C "$RK_SDK_DIR/kernel" CROSS_COMPILE="$toolchain" ARCH=arm64 \
    modules_install INSTALL_MOD_PATH="$stage_dir/modules"
find "$stage_dir/modules/lib/modules" -maxdepth 2 -type l \
    \( -name build -o -name source \) -delete

fuse2fs -f -o fakeroot,nosuid,nodev,noexec "$image" "$mnt" &
fuse_pid=$!
for (( attempt=0; attempt<50; attempt++ )); do
    if mountpoint -q "$mnt"; then break; fi
    kill -0 "$fuse_pid"
    sleep 0.1
done
mountpoint -q "$mnt"
rootfs_lib=$(realpath -e -- "$mnt/lib")
case "$rootfs_lib/" in "$mnt/"*) ;; *) exit 1 ;; esac
rsync -a --super --chown=0:0 "$stage_dir/modules/lib/modules/" "$rootfs_lib/modules/"
overlay="$RK_SDK_DIR/buildroot/board/rockchip/rk3562/fs-overlay"
rsync -a --super --chown=0:0 "$overlay/" "$mnt/"
if [[ -d "$overlay-c" ]]; then
    rsync -a --super --chown=0:0 "$overlay-c/" "$mnt/"
fi
printf '%s\n' "$SBK_BOARD_ID" > "$stage_dir/etc/hostname"
chmod 0644 "$stage_dir/etc/hostname"
rsync -a --super --chown=0:0 "$stage_dir/etc/hostname" "$mnt/etc/hostname"
test "$(stat -c '%u:%g %a' "$mnt/etc/hostname")" = '0:0 644'
fusermount -u "$mnt"
wait "$fuse_pid"
fuse_pid=
e2fsck -fn "$image"
mv -f -- "$image" "$prebuilt"
