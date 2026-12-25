#!/usr/bin/env bash
set -euo pipefail

source /etc/os-release
if [[ "$ID" != ubuntu || "$VERSION_ID" != 22.04 ]]; then
    printf '%s\n' 'This package list is for Ubuntu 22.04.' >&2
    exit 2
fi
if (( EUID != 0 )); then
    printf '%s\n' 'Run this script with sudo in the build VM.' >&2
    exit 2
fi

apt-get update
apt-get install -y \
    build-essential git bzip2 file lzop libncurses-dev libssl-dev lz4 \
    expect patchelf chrpath gawk texinfo diffstat binfmt-support qemu-user-static \
    live-build bison flex fakeroot cmake gcc-multilib g++-multilib unzip \
    device-tree-compiler bsdextrautils cpio bc rsync libgmp-dev libmpc-dev python3-distutils \
    xxd dosfstools mtools libelf-dev pkg-config zstd u-boot-tools
