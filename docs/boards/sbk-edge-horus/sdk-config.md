# SDK và cấu hình OK3562-C R2

Phần này ghi cấu trúc bộ Forlinx đang dùng và cách quản lý thay đổi từ Windows.
Để dựng firmware hoặc theo dõi output, xem [quy trình build image](build-image.md).

## Hai bộ SDK của Forlinx

| Bộ | Đầu vào trong bản R2 | Dùng khi nào |
| --- | --- | --- |
| BSP để dựng hệ điều hành | Năm file `OK3562-linux-source.tar.bz2.00` đến `.04`. Sau khi nối và giải nén, thư mục `OK3562-linux-source` chứa kernel, Buildroot, recovery, file đóng gói, cross compiler cho kernel và blob boot. | Dựng firmware `rockdev/update.img`. Build B1 dùng đầu vào này. |
| Cross SDK để build app | `Tools/aarch64-buildroot-linux-gnu_sdk-buildroot.tar.gz` chứa GCC 12.3, toolchain file CMake và sysroot AArch64. | Cross-build app theo ABI của rootfs đích. Dùng từ bước B2 sau khi kiểm khớp runtime. |

Trong cây BSP, `build.sh` trỏ tới
`device/forlinx/common/scripts/build.sh`. Các script `mk-loader.sh`,
`mk-kernel.sh`, `mk-rootfs.sh`, `mk-firmware.sh` và
`mk-updateimg.sh` trong cùng thư mục lần lượt dựng loader, kernel, rootfs,
stage firmware và đóng gói. Theo config R2, kernel dùng cross GCC 10.3
trong `prebuilts/gcc/linux-x86/aarch64/`. Buildroot có chuỗi toolchain
riêng theo `BR2_TOOLCHAIN_*` trong Buildroot defconfig.

Trong cross SDK ứng dụng, `relocate-sdk.sh` cập nhật vị trí đã giải nén.
`environment-setup` đặt `CC`, `CXX`, `READELF`, `CROSS_COMPILE`,
`PATH` và `STAGING_DIR`. Các header và thư viện target nằm trong
`aarch64-buildroot-linux-gnu/sysroot/` dưới thư mục SDK. CMake dùng
`share/buildroot/toolchainfile.cmake`.

```bash
# APP_SDK là đường dẫn tuyệt đối tới gói cross SDK đã giải nén trên Linux.
( cd "$APP_SDK" && ./relocate-sdk.sh )
source "$APP_SDK/environment-setup"
"$CC" --version
"$CC" -print-sysroot
```

Trước khi build app, dùng `readelf` đối chiếu ELF, loader, libc,
`GLIBCXX` và thư viện runtime với rootfs sẽ nạp. Sysroot Forlinx cung cấp
OpenSSL 1.1, còn [dependency lock của SBK](../../../dependencies.lock.json)
yêu cầu OpenSSL từ 3.0. B2 cần chuẩn bị thư viện target phù hợp và kiểm
link/runtime từ cùng sysroot.

## Quản lý cấu hình

| Phạm vi | Tệp nguồn cần đọc hoặc chỉnh trong scratch BSP |
| --- | --- |
| Phiên bản BSP và đầu vào | [`bsp-r2.json`](../../../tools/boards/sbk-edge-horus/bsp-r2.json) trong Git Windows. Khi đổi BSP, xác minh lại archive, SDK và image recovery theo release mới. |
| Target và bộ thành phần | `device/forlinx/.chips/ok3562/forlinx_ok3562_linux_defconfig` chọn kernel, DTS, Buildroot, recovery và parameter. `output/.config` là kết quả sau khi chọn target. |
| Driver và phần cứng Linux | `kernel/arch/arm64/configs/OK3562_Linux_defconfig` bật tính năng kernel. `kernel/arch/arm64/boot/dts/rockchip/OK3562-C-Linux.dts` và các `.dtsi` được include mô tả tài nguyên phần cứng. |
| Package và file trong rootfs | `buildroot/configs/OK3562_Linux_defconfig` chọn package và BusyBox init. File cài vào rootfs đến từ overlay `buildroot/board/forlinx/common/base` và `buildroot/board/forlinx/ok3562/fs-overlay/`. Recovery dùng `buildroot/configs/OK3562_Linux_recovery_defconfig`. |
| Layout và định dạng boot | `device/forlinx/.chips/ok3562/parameter-buildroot-fit.txt` định nghĩa layout eMMC. `boot.its` và `boot4recovery.its` của cùng board xác định cấu trúc FIT. |
| Ứng dụng SBK ở B2 | Hardware profile, cấu hình triển khai và update platform được quản lý riêng theo [board profiles](../../../board_profiles/README.md) và [hardware config v1](../../development/hardware-config-v1.md). |

**Kernel và DTB.** `OK3562-C-Linux.dts` include
`OK3562-C-common.dtsi`, `FET3562-C.dtsi` và `OK3562-C-Camera.dtsi`.
Khi chỉnh một cổng vật lý, tìm node và pinctrl trong chuỗi include, rồi đối
chiếu driver tương ứng trong defconfig. Với driver dạng module, kiểm module
được cài vào rootfs. Sau build, dùng `fdtget` kiểm model/compatible và đối
chiếu DTB thực sự nhúng trong `boot.img`.

**Rootfs và recovery.** Package chọn qua `BR2_PACKAGE_*`. File cấu hình,
script init và tài nguyên tĩnh nằm trong overlay theo đường dẫn đích.
Startup BSP R2 dùng BusyBox init. Kiểm
`buildroot/board/forlinx/common/post-build.sh` nếu một file thay đổi trong
giai đoạn tạo rootfs. Recovery có defconfig và overlay
`buildroot/board/forlinx/ok3562/fs-recovery-overlay/` riêng. Template FIT
`boot4recovery.its` đóng gói initramfs recovery.

**Loader và layout.** `u-boot/make.sh` của bộ R2 nối tới blob `uboot.img`
và SPL bên dưới `u-boot/imgs/`. Đọc `parameter-buildroot-fit.txt` khi
kiểm partition, và đối chiếu UUID rootfs với `chosen/bootargs` trong DTS.
Với thay đổi package hoặc driver, kiểm layout vẫn khớp bản nền trước khi
đưa image mới lên board.

## Thay đổi cấu hình và build lại

1. Chốt BSP, target và mục tiêu thay đổi trên Windows. Ví dụ một gói chẩn
   đoán thuộc Buildroot, cấu hình UART thuộc DTS, và bật một tùy chọn
   driver thuộc kernel defconfig. Thay layout, boot chain hoặc recovery cần
   phạm vi duyệt riêng vì ảnh hưởng đường nạp và phục hồi.
2. Chạy `prepare` để tạo scratch riêng cho lần thử. Trên VM vào thư mục
   `OK3562-linux-source` của scratch đó từ một terminal có môi trường công
   cụ B1. Chọn target rồi dùng lệnh cấu hình tương ứng. Vendor
   `kernel-config` ghi lại kernel defconfig sau khi thoát. Vendor
   `buildroot-config` mở menuconfig trong output tạm và cập nhật Buildroot
   defconfig của board.

   ```bash
   (
     host_tools="$(mktemp -d)"
     trap 'rm -f -- "$host_tools/python"; rmdir -- "$host_tools"' EXIT
     ln -s "$(command -v python3)" "$host_tools/python"
     export PATH="$host_tools:$PATH"
     ./build.sh defconfig:forlinx_ok3562_linux_defconfig
     ./build.sh kernel-config
     # Thay kernel-config bằng lệnh này khi chỉnh Buildroot.
     # ./build.sh buildroot-config OK3562_Linux
   )
   ```

3. Rà diff với BSP gốc đã khóa. Đưa file cấu hình hoặc patch cần thiết về
   Git Windows cùng lý do, phạm vi tương thích và phép kiểm. Tái áp dụng
   thay đổi đã duyệt vào scratch đúng phiên bản trước khi build lại.
   `output/.config`, `kernel/.config`, thư mục staging rootfs và file
   sinh ra trong `rockdev` là đầu ra để chẩn đoán.
4. Nếu thử cấu hình kernel/DTS, chạy `./build.sh kernel` trong scratch đã
   có các thành phần cùng phiên bản. Nếu chỉ thử package hoặc overlay, dùng
   `./build.sh rootfs`. Chạy `./build.sh firmware` để stage lại thành phần,
   rồi `./build.sh updateimg` để đóng gói. Kiểm các payload trong gói.
   Với image bàn giao, dùng runner chạy đủ
   `defconfig` → `all` → `updateimg` với một đường dẫn output mới và lưu
   hash của patch hoặc cấu hình được áp dụng. B1 hiện sử dụng BSP gốc.
5. Lưu từng lượt theo thư mục riêng dưới
   `build/boards/ok3562-c/artifacts/`. Giữ image, SHA-256, log, manifest,
   inventory gói build và kết quả check của lượt cần dùng. Đối chiếu hash
   `boot.img`, `rootfs.img` và `parameter.txt` với image nền để biết
   chính xác thành phần thay đổi. Khi cần phục hồi, chọn lại gói nền đã
   kiểm đúng board và layout.

## Cấu hình SBK sau image nền

Image R2 nguyên bản dùng để chứng minh môi trường build và làm mốc phục
hồi. B2.1 đã được duyệt và có defconfig/overlay riêng trong repo Windows;
xem [file cấu hình, lệnh build và thay đổi](sbk-image-build.md). Profile
`sbk-dev` dùng SDK xuất từ chính Buildroot SBK, không dùng sysroot Forlinx
gốc OpenSSL 1.1 để link ứng dụng với rootfs OpenSSL 3.5. Tích hợp executable
và service SBK thuộc B2.2; package nền không chứng minh ứng dụng đã chạy.

| Yêu cầu | Thành phần cần đối chiếu | Phép kiểm sau khi rút gọn |
| --- | --- | --- |
| Boot, eMMC và phục hồi | Loader, DTB, driver lưu trữ, filesystem và recovery R2 | So layout, mở gói, kiểm ext4 và boot/recovery trên bench |
| Ethernet, RS485 và I/O đã chốt | DTS, kernel config, module, firmware, device node và hardware profile SBK | Nhận đúng cổng, thử link và giao tiếp qua cổng thật |
| Dịch vụ SBK và Web | Binary, thư viện target, init, cấu hình, Web assets và nơi lưu dữ liệu | Kiểm loader và ABI, start/restart service, đọc snapshot và chạy luồng API/Web |
| Đồng bộ thời gian, mạng hoặc giao thức khác | Package, cấu hình và quyền theo chức năng đã duyệt | Thử luồng tương ứng, gồm trường hợp dịch vụ hoặc kết nối gián đoạn |

Rà các gói demo, desktop, QtWebEngine, công cụ media và driver ngoại vi
theo yêu cầu thực tế. Nếu Web chỉ được truy cập từ máy ngoài qua trình
duyệt, kiểm đường phục vụ Web và phụ thuộc trước khi quyết định giữ
trình duyệt nhúng trên board. Dùng layout R2 cho image SBK đầu tiên nếu
đáp ứng dung lượng. Ghi manifest gói, kích thước, checksum và kết quả
kiểm board cho từng cấu hình. Defconfig SBK đã bỏ GUI/demo và có nền
systemd/mạng/thời gian/thư viện; trạng thái build, SDK và kiểm chứng thực
tế được cập nhật tại tài liệu B2.1, không suy boot từ build thành công.
