# Dọn VM trước khi chuyển SDK Linux 6.1

Checkpoint ngày 09/12/2026 theo yêu cầu dọn các file build image trên VM.
Đã xóa các bản giải nén BSP 5.10 R2, output, toolchain/sysroot sinh từ build,
cache và sandbox Jammy dành riêng cho lượt OK3562-C cũ:

| Đường dẫn trên Ubuntu VM | Nội dung đã xóa |
| --- | --- |
| `/var/tmp/sbk` | Mirror BSP B2, output/cache BSP và mirror đo ứng dụng cho audit flash |
| `/home/fancy/sbk-ok3562-build` | Mirror BSP B1 và output build cũ |
| `/home/fancy/sbk-ok3562-jammy` | Sandbox Ubuntu Jammy riêng, rootfs, build-home và gói tải của sandbox |
| `/home/fancy/.buildroot-ccache` | Cache/config Buildroot cũ của tài khoản build |

Trước khi xóa đã đối chiếu marker checksum BSP R2, kiểm tra đường dẫn thực,
mount và tiến trình tham chiếu. Sau khi xóa đã kiểm tra cả bốn đường dẫn
không còn tồn tại. Dung lượng trống tăng từ 3.176.431.616 lên
139.083.583.488 byte, chênh lệch khoảng 135,9 GB (126,6 GiB).
Các tiến trình khác vẫn chạy nên số đo `df` có thể thay đổi nhẹ.

Ubuntu 22.04.5, bộ công cụ build đã cài, SSH, open-vm-tools, khóa truy cập
và các share VMware vẫn hoạt động. Giữ các cây build ứng dụng/QEMU của
công việc khác, gồm `/home/fancy/work`. Source/config/script chuẩn và
artifact trên Windows, cùng BSP gốc tại `E:\Forlinx`, được giữ lại.
Không thao tác với flash hoặc userdata của board.

Biên bản máy đọc được và các kiểm tra sau dọn nằm trong
[vm-cleanup.json](../ok3562-c/evidence/2026-12-09-vm-cleanup.json).
Đã lưu thêm [gói bằng chứng](../ok3562-c/evidence/2026-12-09-image-build-evidence.zip)
gồm log, báo cáo, cấu hình và snapshot truy vết từ artifact Windows;
SHA-256 và danh mục nằm trong
[biên bản lưu bằng chứng](../ok3562-c/evidence/2026-12-09-image-build-cleanup.json).
Gói ZIP không chứa image hoặc SDK nhị phân.

VM không còn cache incremental R2; build lại R2 cần giải nén lại từ BSP
gốc trên Windows. Recipe hiện tại vẫn khóa BSP 5.10 R2. Chưa tích hợp,
build hoặc kiểm chứng SDK Linux 6.1. Khi có SDK mới, cần kiểm tra đúng
OK3562-C, tài liệu hãng, toolchain, kernel/DTS và layout trước khi đề xuất
thay lock/config/recipe. SDK gốc và các chỉnh sửa chuẩn tiếp tục lưu trên
Windows; VM nhận bản giải nén/mirror để chạy build.

Checkpoint chỉ dọn output/cache và cập nhật tài liệu. Không sửa mã nguồn,
config hay script build; không chạy build/test ứng dụng.
