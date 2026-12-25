#!/usr/bin/env bash
set -euo pipefail

if (( $# != 1 )); then
    printf 'Usage: %s LINUX_HOST_TOOLS_DIR\n' "$0" >&2
    exit 2
fi
tools_dir=$(realpath -m -- "$1")
mkdir -p -- "$tools_dir/debs" "$tools_dir/root"
cd "$tools_dir/debs"
apt-get download libmpc-dev=1.2.1-2build1 libmpfr-dev=4.1.0-3build3 \
    gettext=0.21-4ubuntu4 gperf=3.1-1build1 libfuse2=2.9.9-5ubuntu3
sha256sum --check - <<'SOURCES'
603db7218c8acb9717986e3f68562b982a4ecac4010bc7429e827aea14dc0349  libmpc-dev_1.2.1-2build1_amd64.deb
ee3fc55ad08686f89a1839b5673e38c2dd269b0335bc80f8e881e4b641259116  libmpfr-dev_4.1.0-3build3_amd64.deb
d7ca7d040b80cfeef9f85248af63f5796d8ebc59c95a37e942de85b602e9baac  gettext_0.21-4ubuntu4_amd64.deb
f6701027304592fe819d219a5ee00d8b56ba4b2a05a7623dd923f1884d595042  gperf_3.1-1build1_amd64.deb
accb0569b063a9d21e2c2a4e30b299da4e87d11af3b41ac1c01f7329ba393ea2  libfuse2_2.9.9-5ubuntu3_amd64.deb
SOURCES
for name in libmpc-dev_1.2.1-2build1 libmpfr-dev_4.1.0-3build3 gettext_0.21-4ubuntu4 \
    gperf_3.1-1build1 libfuse2_2.9.9-5ubuntu3; do
    dpkg-deb -x "${name}_amd64.deb" "$tools_dir/root"
done

# R1 ext4 uses orphan_file. Jammy's e2fsprogs 1.46 cannot verify that feature.
for name in fuse2fs libext2fs2 e2fsck-static; do
    file="${name}_1.47.0-2+b2_amd64.deb"
    if [[ ! -s "$file" ]]; then
        wget -q -T 15 -t 2 "https://deb.debian.org/debian/pool/main/e/e2fsprogs/$file" -O "$file"
    fi
done
sha256sum --check - <<'SOURCES'
1b3b1e4dad7c409842464871ee61dc978d1c7a19dfa7f42b682fca9b62ccadb4  fuse2fs_1.47.0-2+b2_amd64.deb
dff731f2318df99da4b8bf5f330f415f95b94c609bac29e7b2edba0a38f22a98  libext2fs2_1.47.0-2+b2_amd64.deb
2a4944f323de78fcb8bc77151d9ec3282525e6e205a7bec30912eef91aa13a4c  e2fsck-static_1.47.0-2+b2_amd64.deb
SOURCES
for name in fuse2fs libext2fs2 e2fsck-static; do
    dpkg-deb -x "${name}_1.47.0-2+b2_amd64.deb" "$tools_dir/bookworm"
done
sha256sum -- libmpc-dev_1.2.1-2build1_amd64.deb libmpfr-dev_4.1.0-3build3_amd64.deb \
    gettext_0.21-4ubuntu4_amd64.deb gperf_3.1-1build1_amd64.deb libfuse2_2.9.9-5ubuntu3_amd64.deb \
    fuse2fs_1.47.0-2+b2_amd64.deb libext2fs2_1.47.0-2+b2_amd64.deb \
    e2fsck-static_1.47.0-2+b2_amd64.deb > "$tools_dir/host-tools.sha256"
