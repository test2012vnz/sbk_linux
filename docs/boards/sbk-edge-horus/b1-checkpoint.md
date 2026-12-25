# B1 image nền OK3562-C R2

Checkpoint ngày 07/12/2026. Phạm vi B0–B1 đã được người dùng duyệt.
Lượt `b1-jammy-05` hoàn tất build và kiểm gói image trên file.

## Artifact và nguồn build

| Hạng mục | Giá trị |
| --- | --- |
| Board và BSP | Forlinx OK3562-C, Linux 5.10.198 R2 |
| SDK defconfig | `forlinx_ok3562_linux_defconfig` |
| Kernel và DTS | `OK3562_Linux_defconfig`, `OK3562-C-Linux.dts` |
| Rootfs và recovery | `OK3562_Linux_defconfig`, `OK3562_Linux_recovery_defconfig` của Buildroot |
| VM host | Ubuntu 22.04.5 x86_64, kernel host 6.8.0-149-generic |
| Công cụ build | Môi trường Jammy riêng qua bubblewrap, chạy với UID thường. Cross GCC kernel 10.3 đi kèm BSP. Buildroot dựng GCC 12.3 cho rootfs và recovery. |
| Baseline repo Windows | `3a1c9883efe793295b02ecaf19fe3f959c66543f` |
| Recipe chạy thực tế | `build_bsp.py`, SHA-256 `956fd58f37f81a7b579faa3d834d12eeb9c9f1dc2edf8c181e97f2f75b412b30` |
| Hoàn tất build | 01:01:09 ngày 07/12/2026, UTC+7 |
| Image | [update.img](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/update.img) |
| Kích thước | 1.397.602.890 byte |
| SHA-256 | `b6cd0561810ec665244e6787bec812ea3d9bf9e8b6e728110ee1b7b67d4edda5` |

Archive BSP gốc và gói cross SDK được khóa bằng kích thước và SHA-256
trong [bsp-r2.json](../../../tools/boards/sbk-edge-horus/bsp-r2.json). Recipe,
manifest và tài liệu nằm trong repo Windows. Source vendor được giải nén
vào scratch Linux của VM để thực thi build. U-Boot và SPL sử dụng blob
Forlinx cung cấp dưới `u-boot/imgs/`.

## Các phép kiểm đã đạt

- Runner kết thúc mã 0 sau `defconfig`, `all` và `updateimg`.
  [Log build](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/build.log)
  và [log khởi chạy](../../../build/boards/ok3562-c/artifacts/b1-jammy-05-launch.log).
- SHA-256 của image đọc lại trên Windows khớp với manifest và
  [SHA256SUMS](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/SHA256SUMS).
  [Receipt Windows](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/windows-verification.json)
  ghi kết quả đọc lại image, header, manifest và digest recipe.
  [Manifest build](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/build-manifest.json)
  lưu lock BSP, môi trường, hash recipe và các thành phần.
- Công cụ Forlinx mở được gói RKFW. Các payload `parameter.txt`,
  `boot.img`, `rootfs.img`, `uboot.img`, `recovery.img`,
  `misc.img`, `oem.img`, `userdata.img` và `MiniLoaderAll.bin`
  khớp file rời sau build. `parameter.txt` khớp byte với image R2 gốc.
  [Log kiểm gói](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/verification.log).
- Kernel và DTB trích từ cả boot FIT và recovery FIT khớp đầu ra kernel
  hiện tại. Model DTB là `Forlinx OK3562 Board`, compatible gồm
  `forlinx,ok3562` và `rockchip,rk3562`. Ramdisk recovery khớp
  `rootfs.cpio.gz` vừa build và qua `gzip -t`.
  [Log đối chiếu FIT](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/fit-payload-check.log).
- `e2fsck -fn` của rootfs đạt. BusyBox là ELF64 AArch64 với loader
  `/lib/ld-linux-aarch64.so.1`. Hash BusyBox và QtWebEngine đọc trực
  tiếp từ image khớp binary target vừa build.
  [Kiểm rootfs](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/rootfs-prepack-check.log)
  và [đối chiếu binary](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/rootfs-payload-check.log).

## Xử lý môi trường và giữ evidence

Runner tạo alias `python` riêng trỏ tới Python 3 cho GCC wrapper của
vendor. Các lỗi phát hiện trước khi thành công gồm thiếu `libmpc-dev`,
tên tệp Ninja quá dài và prefix QMake khác đường dẫn Buildroot khi đổi
mount. Lượt 04 biên dịch xong QtWebEngine qua đường dẫn ngắn. Lượt 05
giữ cả hai alias đường dẫn và trở lại prefix sysroot gốc để cài target.
Cấu hình chức năng R2 được giữ trong các lượt này.

Các log lỗi vẫn nằm trong thư mục artifact từng lượt. Thư mục Qt sinh ra
của lượt 03 đã được dọn sau khi kiểm image đạt. Giữ cây build thành công
và cache cho incremental. [Log dọn checkpoint](../../../build/boards/ok3562-c/artifacts/b1-jammy-05/cleanup.log).
Danh sách gói host của lượt thành công có tại
[package inventory](../../../build/boards/ok3562-c/artifacts/b1-jammy-05-packages.tsv).

## Phần còn cần kiểm trên target

Checkpoint này xác nhận build và cấu trúc file image. Boot thực tế,
driver, IO, RS485, mạng, recovery và OTA trên board cần bằng chứng bench
riêng. Image đang dùng package/demo gốc của Forlinx. Cấu hình rút gọn,
ứng dụng SBK và thư viện OpenSSL phù hợp ứng dụng thuộc bước tích hợp sau.
Chưa commit hoặc chạy CI riêng cho bộ recipe này.
