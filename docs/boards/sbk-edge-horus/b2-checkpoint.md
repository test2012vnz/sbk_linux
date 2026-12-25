# B2.1 OK3562-C — checkpoint build và kiểm artifact

Ngày 07/12/2026. Scope B2.1 đã duyệt: nền OS SBK và SDK cùng build, source/
config/script chuẩn ở repo Windows, VM chạy build. Lượt `b2-sbk-11` trả 0;
kiểm file image/SDK đạt lúc 08:43 giờ Việt Nam. Tại mốc kiểm file này chưa
flash hoặc boot board; cập nhật bench do người dùng báo được ghi bên dưới.

## Artifact và truy vết

Thư mục Windows: `build/boards/ok3562-c/artifacts/b2-sbk-11/` trong repo.

| Artifact | Byte | SHA-256 |
| --- | ---: | --- |
| `update.img` | 511754826 | `4a5f08d0d850f352c91b2494ff66f7b15050e3135739b0174a12bd08da86b3e0` |
| `application-sdk.tar.gz` | 242556697 | `3d8091a823fb231abf3a4c4aac49be5a1559670325020b732fb24f60a97db5b6` |
| `legal-info.tar.gz` | 681831 | `b05dc7462503fa1d88e81bc9ef6d019e9245a09f663e7d6245d71f8623c71db2` |
| `configuration.tar.gz` | 106210 | `6dfeeab3d33557fe3d926d6f4f07fd0ae5537e3b79a46878b459201f9ba7379d` |

Base commit `3a1c9883efe793295b02ecaf19fe3f959c66543f`; cấu hình B2.1 còn là
thay đổi chưa commit. Digest profile thực tế
`46eeee66554371484b54c12792a88e0c70c521dffd0456174c52bc31d519d5ef`.
`image-release.json` và bản trong `/etc/sbk-edge/` ghi cùng build ID/profile/
digest, với application_integrated và production_admission đều false.

`configuration.tar.gz` lưu snapshot recipe/tools lúc bắt đầu build và config/
DTS/kernel đã áp. `profile-inputs.json`, `build-manifest.json`, config cuối,
inventory package và inventory host ghi riêng. Verifier dùng để nghiệm thu
được lưu cùng log tại `checks/sbk-lyfxe_ux/`; phiên bản này có thêm phép kiểm
TLS/identity, khác snapshot verifier ở đầu build và có SHA riêng trong receipt.

## Cấu hình đã tạo

- AArch64/ARMv8-A, glibc 2.37, GCC 12.3 và C++20; SDK có CMake 3.31.8.
- Rootfs headless/systemd 250.4, NetworkManager, nftables, chrony,
  OpenSSL 3.5.10, strongSwan 6.1.0 có IKEv2 và SQLite 3.54.1.
- Rootfs ext4 135266304 byte (129 MiB); GPT và blob U-Boot/SPL giữ R2.
  Rootfs nhỏ không thu nhỏ partition rootfs 6 GiB. OEM/userdata rỗng;
  userdata image 256 MiB, không tự resize lúc boot.
- Root mount ro; state OS persistent trên userdata, `/var`/`tmp`/`run`
  tmpfs có giới hạn. Machine-id/SSH host key tạo riêng lúc boot.
- Không có app SBK, GUI/demo, Python target hoặc RAUC install service.
  SSH khóa-only và loopback; NetworkManager không tự tạo DHCP; chưa gán
  WAN/LAN, NTP upstream hoặc VPN peer. Hardware watchdog chưa kích hoạt.

Recovery giữ init/chức năng vendor R2 và output riêng. Recipe thư viện thay
trong BSP cũng áp dụng ở recovery khi package đó được chọn. Legal-info là
manifest/license của rootfs chính và host/SDK do Buildroot xuất; chưa là
nghiệm thu license/security maintenance cho toàn bộ BSP/blob sản phẩm.

## Kết quả kiểm thực tế

| Checkpoint | Kết quả và evidence |
| --- | --- |
| CP1 runner/config | 21 tests đạt (`b2-configure/profile-tests-tz.log`), syntax Python/shell đạt |
| CP1 CA | 4 tests đạt; so parser mới/gốc trên NSS thật cho 127 PEM trùng byte; `ca-tests.log`, `ca-real-equivalence.json` |
| CP0 IKEv2 guard | GNU Make chấp nhận enabled và chặn disabled; `ikev2-guard.json` |
| Config cuối | 48 kernel symbol khớp fragment; profile đang ở Windows khớp input build; graph 107 entry; `checkpoint-audit.json` |
| RKFW/FIT/ext4 | 9 payload trùng output, GPT trùng parameter R2 đã pin; kernel/DTB boot/recovery và ramdisk khớp, gzip/ext4 check chỉ đọc đạt |
| Nội dung rootfs | 328 ELF đều AArch64; ro boot argument, metadata, machine-id mapping, OEM/userdata rỗng và không có shared SSH key đạt |
| SDK | Giải nén sang prefix mới, relocate, dùng CMake/GCC SDK cross-build C++20; chạy probe thread/OpenSSL SHA-256/SQLite transaction bằng QEMU userspace đạt |
| Runtime thư viện | Loader NetworkManager/nft/chronyd/sshd/swanctl/charon đạt; default OpenSSL provider, không legacy; HTTPS trusted pass/untrusted lỗi 60; sshd syntax/key-only/loopback đạt |
| Windows | Đọc lại 4 artifact: size/hash khớp manifest và SHA256SUMS; header RKFW và digest frozen runner đạt; `windows-verification.json` |

Receipt tổng: `sbk-verification.json`, log `checks/sbk-lyfxe_ux/verification.log`.
QEMU dùng `qemu-aarch64-static` trong rootless bubblewrap cách ly mạng;
không boot kernel OK3562-C trên QEMU virt. TLS dùng fixture/socket Unix
tạm, không Internet hoặc credential thật; key thử đã dọn.

Vendor luôn cài e2fsck khi chọn e2fsprogs; symbol phụ
BR2_PACKAGE_E2FSPROGS_E2FSCK trong input không được Kconfig R2 nhận và
không đổi output. Binary e2fsck đã kiểm có; audit ghi rõ ngoại lệ này.

## Cleanup và phần còn mở

Đã lưu cấu hình/log lỗi trước khi dọn scratch sớm, work lỗi z2d76s_h,
staging strongSwan cài dở và rootfs lượt 10 bị chặn publish. Các receipt
cleanup nằm ở attempt tương ứng. Scratch verifier, SDK relocate và fixture
tạm đã tự dọn; Windows không còn `.publish-*`/`.tmp`/`.part` của lượt này.
Giữ work thành công y7bnh7hc, download/ccache, B1 và evidence để incremental.

Chưa kiểm: boot systemd/read-only/data trên OK3562-C, IO/RS485/Ethernet,
RTC/watchdog, VPN handshake/routing, provisioning/SSH từ mạng, ứng dụng SBK,
OTA/A-B và tải RAM/độ bền storage. Build thành công không chứng minh các mục
này. B2.2 tích hợp app và B3 boot/OTA vẫn cần scope riêng. Trước bench cần
chốt inventory, public key/zone quản trị, NTP và phương án giữ userdata.

Hướng dẫn file/config, chạy build và retry: [B2.1](sbk-image-build.md).

## Cập nhật bench do người dùng báo — 07/12/2026

Người dùng đã tự nạp image và xác nhận COM9 hiện `sbk-edge login:`/`login:`.
Ban đầu đây chỉ là thông tin do người dùng báo. Log sau đó cung cấp tại
`log.txt.txt` cho thấy trước prompt login thực tế có pre-init lỗi thiếu
stat và vào Emergency Mode, rồi mới chuyển default target. **Chưa đạt boot
bench**, không chỉ thiếu mật khẩu. Hash kernel/DTB trong log khớp output
build; chưa đối chiếu build ID rootfs bằng shell trên board.
Chi tiết và phạm vi sửa đề nghị trong [rà log boot](boot-log-review.md).

Đường truy cập lab chưa dùng được: users.txt có sbk-maint UID 1104 với
password `*`, root login bị khóa; SSH chỉ khóa công khai, loopback và chưa
provision public key. Vì vậy không có mật khẩu mặc định để nhập ở console.
Phần cấp quyền truy cập lab đã thiếu trước khi hướng dẫn nạp.

Đề xuất bổ sung console provisioning trong profile lab, nhập mật khẩu tại
máy/console cục bộ, không lưu secret/hash vào source/log/config export.
Giữ UID/layout và dữ liệu userdata hiện có; xuất rootfs riêng có checksum
để người dùng chỉ nạp partition rootfs. Scope sửa auth/getty/hook/runner,
verifier/test và tài liệu cần được duyệt trước khi thay code/config.
Scope này sau đó đã được người dùng duyệt và triển khai riêng:
[rootfs sửa boot và console lab](console-lab-rootfs.md). Chưa có phép thử
đăng nhập UID 1104 trên board với bản sửa; không nâng mốc bench từ kiểm
ARM userspace.
