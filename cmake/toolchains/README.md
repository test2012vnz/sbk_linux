# Target toolchains

Toolchain file cho ABI/sysroot mục tiêu khi được tích hợp. QEMU/board có preset và manifest riêng; cùng ARM64 không đảm bảo dùng chung binary. Native host build không cần toolchain target.

## Horus R1 ARM64 LAB

Preset `horus-r1-lab-release` gọi toolchain của SDK Buildroot đã relocate.
Xác minh SDK và rootfs từ cùng manifest `horus-r1-headless-05` trước khi
dùng. Điền đường dẫn tuyệt đối trong môi trường gọi CMake.

```sh
export SBK_HORUS_R1_SDK=/path/to/relocated-r1-sdk
export SBK_HORUS_R1_ROOTFS=/path/to/extracted-r1-rootfs
export SBK_HORUS_R1_QEMU=/usr/bin/qemu-aarch64-static
export SBK_EDGE_HOST_PROTOC=/path/to/verified/host/protoc
export SBK_EDGE_HOST_PROTOC_SHA256='sha256-cua-host-protoc-da-xac-minh'

cmake --preset horus-r1-lab-release
cmake --build --preset horus-r1-lab-release
```

Preset dựng Runtime CLI, Runtime IPC LAB, P3 Linux ports LAB và Manager Web.
Protoc chạy trên host, được kiểm hash khi configure và kiểm phiên bản trước
khi sinh mã. Dependency target được dò trong sysroot của SDK. Emulator dùng
Cortex-A53 và gọi loader R1 với thư viện của rootfs đã cấp. Build tree mặc
định là `build/horus-r1-lab-release`. Giữ các biến đầu vào khi build để
ZeroMQ ExternalProject có cùng SDK/sysroot. [Cách kiểm và hồ sơ CP3](../../docs/development/horus-r1-app-vmware.md#kế-hoạch-cp3-trên-ubuntu-vmware).

`horus-r1-pl10-release` dùng cùng đầu vào và toolchain. Preset build
chọn `sbk-edge-runtime-production` và `sbk-edge-manager-web` cho staging
bench. Bản phát hành variant `production` dùng gate riêng của repo.
[Hướng dẫn staging](../../board_profiles/sbk-edge-horus/README.md).

## Đầu vào ARM64 trên Ubuntu VMware

Checkpoint ngày 05/12/2026 dùng sandbox Noble trên host x86_64. Cache
`~/work/sbk-arm64-offline` trong VM chứa 25 gói `.deb` và GNU cross toolchain
đã giải nén, cùng 27 gói RAUC target khớp `packaging/ota/qemu-rauc-dependencies.json`.
Bốn gói `libblkid`/`libmount` lấy lại qua hồ sơ phát hành Launchpad với đúng
version, kích thước và SHA trong lock. Protobuf host `libprotoc 36.2` khớp bản
đã khóa. Gói tải bằng APT hoặc HTTPS, kiểm metadata trước khi dùng.

GCC 13.3 biên dịch và link ELF AArch64 với `-march=armv8-a` và interpreter
`/lib/ld-linux-aarch64.so.1`. Parser native đồng ý với note giữ sau strip và từ
chối ELF mẫu bỏ note. Smoke riêng link `libcrypto.so.3`, `libmount.so.1` và
`libblkid.so.1` từ chính các gói ARM64 đã khóa. Chỉ trình biên dịch, parser
native và `readelf` chạy trong VMware. Xem [manifest evidence](../../build/evidence/native-arm64-toolchain/attempt1/reports.sha256)
và [ABI smoke](../../build/evidence/native-arm64-toolchain/attempt1/arm64-abi.txt).
Toolchain CMake hiện tại còn yêu cầu emulator và sysroot userspace của recipe.
Gateway ARM64, RAUC target daemon, kernel/boot image và signed boot/NOR còn mở.
