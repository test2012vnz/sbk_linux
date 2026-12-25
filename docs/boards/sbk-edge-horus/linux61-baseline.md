# Build image nền SBK Edge Horus với Linux 6.1.118 R1

Target là `sbk-edge-horus`, dùng BSP Forlinx OK3562-C/OK3562J-C R1. Baseline
chọn `OK3562_C_buildroot_defconfig` của `rk3562` và kernel DTS
`OK3562-C-linux.dts`. Baseline dùng hệ điều hành mẫu của hãng và đặt hostname
`sbk-edge-horus`. Profile SBK đầy đủ và cross-build ứng dụng thuộc đợt port
runtime tiếp theo.

Nguồn SDK gốc đặt tại thư mục Forlinx người dùng cung cấp trên Windows.
Lock R1 ghi kích thước, MD5 hãng và SHA-256 của 5 phần source, `dl.tar.bz2`,
image tham chiếu và cross SDK. Lock cũng ghi SHA-256 của defconfig và layout
đọc từ source. Xem [BSP lock R1](../../../tools/boards/sbk-edge-horus/bsp-linux61-r1.json).

## Chạy trong Ubuntu VM

Windows giữ repo, lock và recipe. VMware cung cấp share SDK
`sbk_horus_linux61` chỉ đọc, share repo hiện có `sbk_ok3562_repo` và share
ghi được `sbk_horus_artifacts` trỏ tới `build/boards/sbk-edge-horus/artifacts`.
VM dùng scratch Linux `/var/tmp/h61` để giữ symlink, quyền và output trung gian.
Kiểm dung lượng của VM và ổ chứa VMDK trước khi chạy. Runner dừng tiến trình
build nếu scratch còn dưới 8 GiB trống. Đây là ngưỡng bảo vệ khi đang build.

```bash
repo=/mnt/hgfs/sbk_ok3562_repo
recipe="$repo/tools/boards/sbk-edge-horus"
bsp=/mnt/hgfs/sbk_horus_linux61
out=/mnt/hgfs/sbk_horus_artifacts
scratch=/var/tmp/h61

bash "$recipe/prepare-linux61-host.sh" "$scratch/host-tools"
python3 -B "$recipe/build_linux61.py" --bsp "$bsp" prepare --scratch-root "$scratch"

# Dùng đúng đường dẫn ở dòng Prepared và SHA HEAD của repo Windows.
python3 -B "$recipe/build_linux61.py" --bsp "$bsp" build \
  --prepared-work "$SBK_PREPARED_WORK" --repo-commit "$SBK_REPO_COMMIT" \
  --host-tools "$scratch/host-tools" --output "$out/linux61-r1-base-01"
```

Script host kiểm SHA-256 các gói đã pin và giải nén dưới scratch.
Ext4 mẫu có `orphan_file`, vì vậy recipe dùng fuse2fs và e2fsck 1.47 từ
[Debian Bookworm](https://packages.debian.org/bookworm/fuse2fs) trong scratch.
Runner đưa alias `python` và công cụ host vào PATH của lượt chạy. Header
MPC/MPFR bổ sung chỉ áp vào GCC host. Script hãng chọn defconfig và chạy
`all`. BSP R1 có U-Boot/SPL, rootfs ext4 của Buildroot 2024.02 và ramdisk
recovery do hãng cung cấp. Kernel và DTS được biên dịch trong scratch bằng
toolchain GCC 10.3 của BSP. Cross SDK ứng dụng đi kèm là bộ GCC 12.4 riêng.

Hook R1 gốc cần `sudo mount` để cài module và overlay vào ext4. Runner kiểm
hash hook rồi thay hook trong mirror bằng
[`linux61-prebuilt-rootfs.sh`](../../../tools/boards/sbk-edge-horus/linux61-prebuilt-rootfs.sh).
Hook dùng FUSE trên một bản sao của file ext4 trong scratch để cài module
kernel, overlay của hãng và hostname Horus với UID/GID 0. Hook tháo mount
và chạy `e2fsck -fn` trước khi đưa file vào bước đóng gói. Bản ext4 nguyên
gốc trong scratch được dùng làm đầu vào cho lần chạy sau. Đây là thay đổi
trên bản sao image, tách khỏi SDK gốc và môi trường hệ thống Ubuntu.

Log trực tiếp nằm trong `build.log` và có thể xem qua
[viewer Horus](http://127.0.0.1:8765/). Runner lưu snapshot recipe, config,
`parameter.txt`, `package-file`, `build-manifest.json` và `SHA256SUMS`.
Firmware được mở lại để so hash từng thành phần với output build. Runner
đối chiếu layout theo config R1, kernel và DTB trong boot/recovery FIT,
ramdisk recovery và filesystem ext4 rootfs.

## Layout và phạm vi thử nghiệm

R1 dùng GPT với `env`, `logo`, `userdata` cố định và `rootfs:grow`. Địa
chỉ phân vùng khác BSP 5.10.198 R2. So bảng phân vùng của thiết bị trước
khi chọn cách nạp và có phương án sao lưu userdata khi chuyển layout.
Image nền sử dụng rootfs mẫu dung lượng khoảng 1,70 GB. Ngân sách flash
256 MB cần profile và layout riêng sau khi xác nhận phần cứng lưu trữ.

Kiểm chứng firmware trên VM và kiểm boot/IO trên board là hai mốc riêng.
Kết quả board cần xác nhận chủ động qua console, hai cổng Ethernet và kiểm
layout. Baseline này phục vụ thử nghiệm môi trường và SDK.

## Kết quả ngày 09/12/2026

Build `linux61-r1-base-04` đã xuất
[`sbk-edge-horus-linux61-r1-base-04-update.img`](../../../build/boards/sbk-edge-horus/artifacts/linux61-r1-base-04/sbk-edge-horus-linux61-r1-base-04-update.img)
với 1.974.387.274 byte và SHA-256
`b70da702f839ef2616970cc0ef94e060811aee522117b2ec7a0c36bae5895f0e`.
Bản đọc lại từ Windows khớp manifest và `SHA256SUMS`.

Đã mở lại gói RKFW và kiểm các thành phần, boot/recovery FIT, ramdisk và
ext4 rootfs. `afptool` viết lại khoảng trắng và xuống dòng của `package-file`
khi mở gói, nên kiểm thứ tự và nội dung các mục. Runner lưu riêng đầu vào
boot FIT trước khi vendor biên dịch recovery ghi đè kernel trong scratch.
`parameter.txt` khớp byte với cấu hình nguồn và image mẫu của hãng.
Đọc trực tiếp rootfs xác nhận hostname `sbk-edge-horus` và chỉ mục module
`6.1.118`. Bộ test recipe hiện có đạt 45/45 trên VM.

Các lượt 01–03 lưu log chẩn đoán về yêu cầu sudo của hook hãng, phiên bản
e2fsprogs và cách `afptool` xuất bảng thành phần. Lượt 04 dùng lại cây build
và chạy kiểm tra tới khi xuất được image. Sau build VM còn khoảng 95,2 GiB
trống. Cây build/cache được giữ cho lần chạy tiếp theo. Đã tháo mount FUSE
và dọn các thư mục verify/staging tạm.

[Biên bản kiểm chứng](evidence/2026-12-09-linux61-baseline.json) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/linux61-r1-base-04/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/linux61-r1-base-04/SHA256SUMS) ·
[Log build](../../../build/boards/sbk-edge-horus/artifacts/linux61-r1-base-04/build.log)

## Profile `horus-r1-headless`

Profile này tạo rootfs ext4 từ Buildroot 2024.02 R1 và xuất cross SDK cùng
sysroot cho Cortex-A53. Kernel headers lấy từ cây R1 đã khóa. Runner đối
chiếu hash boot, recovery, loader, bảng phân vùng và userdata image với
baseline đã kiểm trước và sau build. Module 6.1.118 lấy từ rootfs của
baseline đó. Đầu ra để nạp là `rootfs.img` cho phân vùng `rootfs` trên
thiết bị **đã chạy đúng kernel và layout R1 tương ứng**. `parameter.txt`
trong output dùng để đối chiếu. Board đang ở layout R2 cần quy trình chuyển
layout và backup riêng trước khi dùng image này.

Profile giữ systemd/udev, BusyBox, NetworkManager/D-Bus, công cụ Ethernet,
nftables, chrony, CA bundle, OpenSSH server và công cụ mount/fsck. Truy cập
console và SSH lab dùng cùng chính sách đã kiểm ở R2. Runner cần CIDR, danh
sách cổng và khóa **công khai** Ed25519 được chọn rõ. Image chứa template
tài khoản khóa. Mật khẩu console do người dùng ghi danh trên board. SSH dùng
khóa, giới hạn theo mạng quản trị. `/data` dùng phân vùng `userdata` hiện
có. State xung đột của các lượt lab trước được giữ để xử lý bảo trì.
OpenSSL của profile tắt SSL3, weak TLS cipher và tùy chọn kiểm thử nội bộ.

Các nguồn cấu hình nằm trong
[defconfig](../../../packaging/buildroot/configs/sbk_edge_horus_linux61_headless_defconfig),
[hook headless](../../../packaging/buildroot/board/horus-r1-headless/post-build.sh),
[overlay lab](../../../packaging/buildroot/board/sbk-edge-horus/overlay) và
[runner](../../../tools/boards/sbk-edge-horus/linux61_headless.py).
Ví dụ chạy từ Ubuntu VM sau khi đã chuẩn bị BSP và host tools theo phần trên.

```bash
repo=/mnt/hgfs/sbk_ok3562_repo
bsp=/mnt/hgfs/sbk_horus_linux61
out=/mnt/hgfs/sbk_horus_artifacts
scratch=/var/tmp/h61
cache="$scratch/headless-cache"
work="$SBK_PREPARED_WORK"
lab="$repo/.cache/boards/sbk-edge-horus/lab-access"
mkdir -p "$cache" "$scratch/hd"

# Giải nén cache đã khóa một lần vào thư mục cache mới.
archive="$bsp/2-镜像及源码/1-源码/dl.tar.bz2"
printf '%s  %s\n' ecb1caabc780dc458e3a0b06acf2161bd1f8e920baac7dea8a234b65ab78e39b "$archive" \
  | sha256sum -c && tar -xjf "$archive" --no-same-owner -C "$cache"

python3 -B "$repo/tools/boards/sbk-edge-horus/build_linux61.py" --bsp "$bsp" headless \
  --prepared-work "$work" --baseline "$out/linux61-r1-base-04" \
  --repo-root "$repo" --repo-commit "$SBK_REPO_COMMIT" \
  --build-dir "$scratch/hd" --download-dir "$cache/dl" \
  --host-tools "$scratch/host-tools" --jobs 10 \
  --lab-config "$lab/network.json" --lab-public-key "$lab/client.pub" \
  --output "$out/horus-r1-headless-new"
```

Dùng `--build-dir` riêng khi đổi defconfig. Đặt tên `--output` mới mỗi lượt
để giữ log. Toolchain, nguồn tải và các bước đã build có thể dùng lại giữa
các lượt retry cùng cấu hình. Sau khi build, runner kiểm ext4 bằng e2fsck,
đọc filesystem cuối để đo payload và kiểm các đường dẫn bắt buộc. Output
gồm SDK, manifest package/license, bảng byte theo package, snapshot
recipe và SHA-256. Kiểm SDK dùng chương trình C++20 và OpenSSL, chạy với
loader/thư viện từ rootfs qua QEMU userspace trong namespace riêng. Boot,
DHCP thực, RS485, RTC, watchdog và dữ liệu qua reboot cần thử trên board.

### Kết quả `horus-r1-headless-05` ngày 10/12/2026

| Chỉ số | Số đo |
| --- | ---: |
| File ext4 `rootfs.img` | 109.072.384 byte (104,02 MiB) |
| Payload file thường trong rootfs | 74.661.552 byte (71,20 MiB) |
| Cây module kernel 6.1.118 | 155 module, 18.654.187 byte gồm cả chỉ mục |
| Cross SDK cùng sysroot | 222.922.705 byte (212,60 MiB) |

Payload đạt mục tiêu dưới 100 MiB. File ext4 nhỏ hơn 93,59% so với
rootfs của `linux61-r1-base-04`. Đã kiểm `e2fsck -fn` trên image cuối,
đọc 440 ELF ARM64, đối chiếu `modules.dep` và hash các thành phần R1
tham chiếu. SDK sau khi đổi đường dẫn cài đặt đã biên dịch probe C++20
với OpenSSL. Probe chạy bằng loader và thư viện trong image qua QEMU
userspace. Bộ test recipe đạt 45/45 trên Ubuntu VM. Windows đã đọc lại
và so kích thước, SHA-256 của rootfs, SDK và `parameter.txt`.

Log các lượt trước ghi lại lỗi khi dùng lại thư mục staging và archive
`libc.a` dở dang sau một lượt bị ngắt. Lượt 05 tạo lại archive từ object
đã build. Đã dọn file config tạm và thư mục đọc kiểm image, giữ cây build
và cache để chạy incremental. Log và manifest ghi HEAD của repo và
snapshot recipe thực dùng cho lượt build.

`legal-info` chứa manifest và các license mà Buildroot thu thập được.
Log ghi cảnh báo về bản sao source Buildroot và metadata license/source
của `linux-headers-custom`. Gói bàn giao này phục vụ lab. Việc kiểm boot
board, DHCP ở từng cổng, SSH, RS485 và gắn lại `/data` qua reboot còn mở.
Giới hạn flash 256 MB cần tính lại trên toàn bộ layout sản phẩm.

[Rootfs](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/rootfs.img) ·
[Cross SDK](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/horus-r1-headless-sdk.tar.gz) ·
[Bằng chứng](evidence/2026-12-10-horus-r1-headless.json) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/SHA256SUMS) ·
[Package và phiên bản](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/packages.json) ·
[Dung lượng theo package](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/package-size-stats.csv) ·
[Log](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05/build.log)

## Firmware nạp tổng eMMC từ headless R1

Lượt `horus-r1-headless-05-full-01` đóng gói lại trên Ubuntu VM từ các
thành phần của baseline `linux61-r1-base-04` và `rootfs.img` đã kiểm của
`horus-r1-headless-05`. Gói dùng `package-file` R1 gồm loader, `parameter`,
U-Boot, `env`, `misc`, `boot`, `recovery`, `userdata` và `rootfs`. Build ID
hiển thị bên trong OS vẫn là `horus-r1-headless-05` vì bước này dùng lại
rootfs theo byte. Đây là firmware nền cho lab OK3562-C/eMMC, ứng dụng SBK
chưa tích hợp.

Chép các file theo `package-file` và đối chiếu với hai manifest đầu vào.
Trong thư mục đã staging, dùng các công cụ trong
`tools/linux/Linux_Pack_Firmware/rockdev` của BSP R1 như sau:

```bash
"$SBK_R1_PACK_TOOLS/afptool" -pack ./ "$SBK_PACK_WORK/payload.afp"
"$SBK_R1_PACK_TOOLS/rkImageMaker" -RK3562 MiniLoaderAll.bin \
  "$SBK_PACK_WORK/payload.afp" "$SBK_PACK_WORK/factory-update.img" -os_type:androidos
```

Gói xuất 381.620.810 byte (363,94 MiB). Đã mở lại lớp RKFW và AFP, so
SHA-256 loader và từng payload, so danh sách partition, đọc FIT của
boot/recovery và kiểm `e2fsck -fn` cho rootfs và userdata. SHA-256 khi đọc
trực tiếp trên Windows khớp với manifest. Chưa nạp thử trên board.

**Gói tổng ghi GPT R1 và `userdata.img` khởi tạo của BSP.** Sao lưu dữ
liệu cần giữ ra ngoài board trước khi nạp, nhất là khi chuyển từ R2 sang
R1. Nếu yêu cầu giữ nguyên phân vùng đang có trên board đã khớp R1, dùng
rootfs riêng ở mục trên. Sau khi sao lưu, trong RKDevTool v3.37 vào
`Upgrade Firmware` → `Firmware` → chọn file `factory-update.img` → `Upgrade`.
Chờ tool hoàn tất, rồi kiểm log COM9, build ID và mount `/data` sau boot.

[Firmware nạp tổng](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05-full-01/sbk-edge-horus-r1-headless-05-factory-update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05-full-01/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05-full-01/SHA256SUMS) ·
[Log đóng gói](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05-full-01/build.log)

## Firmware compact eMMC 256 MB

`horus-r1-compact-01` là một file `update.img` cho OK3562-C/eMMC lab.
Giới hạn thiết kế là 256.000.000 byte, sector 512 byte. Kernel Linux
6.1.118 R1 được nén theo định dạng LZ4 zboot của BSP. Giải nén trả lại đúng
kernel nền, nên giữ tương thích module đã kiểm. DTB của boot FIT dùng
PARTUUID của GPT mới, thêm `rootfstype=squashfs` và mount root chỉ đọc.
Recovery FIT, loader, U-Boot, env và misc dùng thành phần đã kiểm ở
`linux61-r1-base-04`. Package và sysroot bắt nguồn từ
`horus-r1-headless-05`. Bước compact đổi format rootfs và fstab, dùng
userdata ext4 trống thay thư viện media mẫu. SDK của headless cùng
toolchain và ABI dùng được cho lượt khảo sát tích hợp ứng dụng.

### Layout và số đo

| Vùng | Bắt đầu (MiB) | Dung lượng (MiB) | Payload trong gói (byte) |
| --- | ---: | ---: | ---: |
| Loader, GPT đầu đĩa và khoảng dành trước U-Boot | 0 | 8 | 471.488 cho loader |
| U-Boot, env, misc | 8 | 12 | 8.437.760 |
| `boot` | 20 | 24 | 22.079.488 |
| `recovery` | 44 | 58 | 60.544.512 |
| `userdata` | 102 | 24 | 25.165.824 |
| `rootfs` | 126 | 24 | 21.626.880 |
| `boot_b` và `rootfs_b` | 150 | 48 | Dành chỗ cho slot B |
| `ota_stage` | 198 | 44 | Dành chỗ cho staging |

LBA cuối của phân vùng là 495.615. Layout cần tối thiểu **253.772.288
byte** tính cả GPT dự phòng, dư **2.227.712 byte** ở trần thiết kế.
File nạp **138.805.834 byte**. Disk model 256.000.000 byte trên VM được
ghi GPT và toàn bộ payload phân vùng trích từ RKFW. Kiểm bằng `sgdisk`
trước và sau khi ghi, `sfdisk` đọc trùng toàn bộ LBA, tên và PARTUUID.
Loader lấy từ lớp ngoài RKFW được đối chiếu hash với baseline.
Các vùng B và staging chỉ cấp dung lượng trong lab, chưa có cơ chế
chuyển slot, OTA hoặc rollback. App SBK, kiểm boot/IO và recovery thực
trên board còn mở.

### Chạy build và kiểm

Windows giữ [layout compact](../../../packaging/buildroot/board/horus-r1-compact/parameter.txt)
và [runner](../../../tools/boards/sbk-edge-horus/build_linux61_compact.py).
Ubuntu VM cần công cụ BSP trong scratch đã chuẩn bị và các lệnh
`fakeroot`, `squashfs-tools`, `lz4`, `u-boot-tools`, `device-tree-compiler`,
`gdisk`, `sfdisk`, `e2fsprogs`, `qemu-user-static` và `bubblewrap`.
Dùng `SBK_PREPARED_WORK` của baseline đã kiểm và `SBK_REPO_COMMIT` bằng
`git rev-parse HEAD` trên Windows.

```bash
repo=/mnt/hgfs/sbk_ok3562_repo
out=/mnt/hgfs/sbk_horus_artifacts
python3 -B "$repo/tools/boards/sbk-edge-horus/build_linux61_compact.py" \
  --prepared-work "$SBK_PREPARED_WORK" --baseline "$out/linux61-r1-base-04" \
  --headless "$out/horus-r1-headless-05" --repo-commit "$SBK_REPO_COMMIT" \
  --output "$out/horus-r1-compact-new"
```

Kết quả đã kiểm ngày 10/12/2026 gồm mở RKFW/AFP và so từng payload,
kiểm hash kernel khi giải nén, đối chiếu nội dung, mode, owner và
symlink của SquashFS sau khi giải nén, `e2fsck -fn` trên userdata,
kiểm lệnh pre-init và NetworkManager qua QEMU ARM64 userspace. Bộ kiểm
recipe trên VM đạt 48/48. Windows đọc lại `update.img` và so SHA-256 với
manifest. Lượt đầu lỗi tùy chọn ext4 của host, runner chuyển sang danh
sách feature tường minh tương thích e2fsprogs của Ubuntu VM trước khi
publish. Đã dọn scratch và staging. Snapshot recipe đi cùng manifest,
HEAD nguồn `3a1c988`, chưa commit/CI.

### Nạp và kiểm trên board

**Nạp tổng ghi lại GPT và khởi tạo userdata.** Sao lưu dữ liệu ra ngoài
board trước. Vào Loader qua TYPE-C0/OTG rồi chọn `Upgrade Firmware` →
`Firmware` → `update.img` → `Upgrade` trong RKDevTool v3.37. Chờ tool
báo xong. Trên COM9 xác nhận image-release có build ID
`horus-r1-compact-01`, kernel `6.1.118`, `/` là SquashFS chỉ đọc,
và `/data` là ext4. Cấu hình lab kiểm đăng nhập console, DHCP và SSH
ở từng Ethernet, RS485, RTC, watchdog, recovery và giữ dữ liệu qua
reboot. Khi chuyển từ R1/R2 cũ, khôi phục dữ liệu đã sao lưu theo file
sau khi kiểm mount đúng userdata mới.

[update.img compact](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-01/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-01/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-01/SHA256SUMS) ·
[Log build và kiểm GPT](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-01/build.log)
