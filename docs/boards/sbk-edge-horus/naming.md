# Tên target SBK Edge Horus

Ngày 09/12/2026, người dùng chỉ định tên `sbk-edge-horus` cho target board
test. Tên hiển thị là **SBK Edge Horus**. Đây là tên của target dự án;
phần cứng tham chiếu tiếp tục là Forlinx OK3562-C.

| Thành phần | Đường dẫn hoặc giá trị đang dùng |
| --- | --- |
| Recipe, runner, verifier và viewer | `tools/boards/sbk-edge-horus/` |
| Overlay, hook, tài khoản và fragment | `packaging/buildroot/board/sbk-edge-horus/` |
| Buildroot defconfig | `packaging/buildroot/configs/sbk_edge_horus_dev_defconfig` |
| Patch/package của BSP R2 | `packaging/buildroot/vendor-patches/sbk-edge-horus-r2/` |
| Tài liệu | `docs/boards/sbk-edge-horus/` |
| Output mặc định của viewer/build mới | `build/boards/sbk-edge-horus/artifacts/` |
| Cache nguồn và input lab trên Windows | `.cache/boards/sbk-edge-horus/` |
| Board ID trong lock/profile và release/flash metadata mới | `sbk-edge-horus` |
| Hostname và banner của profile image SBK mới | `sbk-edge-horus` / `SBK Edge Horus development` |
| Nguồn phần cứng trong lock/release/flash metadata | `hardware_base: forlinx-ok3562-c` |

Lock BSP là nguồn duy nhất của `hardware_base`; runner lấy giá trị này
khi ghi release hoặc flash metadata. Tên file source, DTS, defconfig gốc
và thành phần Rockchip của hãng được giữ đúng để xác minh input/payload.
Các file chuẩn `update.img`/`rootfs.img` được đặt trong output của target
Horus; tên partition và định dạng firmware không đổi trong checkpoint này.

## Tương thích và dữ liệu đã có

Checkpoint đổi tên ban đầu dùng Linux 5.10.198 R2. Quy trình tiếp theo
cho [baseline Linux 6.1.118 R1](linux61-baseline.md) dùng cùng ID Horus
và thêm phiên bản BSP vào tên file firmware. Hostname đang chạy trên board
phụ thuộc image đã nạp.

Artifact cũ tại `build/boards/ok3562-c/artifacts/`, cùng evidence tại
`docs/boards/ok3562-c/evidence/`, được giữ nguyên nội dung/hash/build ID.
Các thông tin tên board cũ trong báo cáo lịch sử mô tả đúng lượt đã chạy.
Tài liệu kỹ thuật đã chuyển sang namespace Horus; các đường dẫn tài liệu
cũ giữ trang trỏ tới tài liệu mới. Không sửa lại manifest cũ để gắn danh tính mới.

Cache nguồn và input lab đã chuyển sang namespace mới. Public key, CIDR,
port ID, UUID NetworkManager, quyền console và tài khoản `sbk-maint`
được giữ nguyên. File pin SSH Windows được sao chép và đối chiếu hash,
không khởi tạo lại trust. Các đường runtime `/etc/sbk-edge`, `/data/os`
và `/run/sbk-edge-lab` giữ contract của dịch vụ, không là tên model board.

Marker lock/profile và prefix scratch mới yêu cầu prepare mới. Không dùng
cache đã stage trước đổi tên hoặc base firmware cũ để bypass kiểm khớp
BSP/profile cho rootfs-only. Chuẩn bị lại một full baseline đã kiểm trước
khi xuất rootfs-only của target mới. Không có migration userdata, topology
hoặc OTA identity sản phẩm trong phạm vi này.

Các share VMware `sbk_ok3562_*` hiện có vẫn là môi trường R2 lịch sử;
checkpoint đổi tên không sửa cấu hình VM. Khi tích hợp SDK 6.1 cần cấu
hình share BSP/output phù hợp trước full build. Source/config/script chuẩn
tiếp tục ở Windows; VM chỉ dùng mirror và chạy build/test.

## Kiểm tra

Chạy từ root repo trên Linux, dùng Python mà không ghi bytecode lên share:

```bash
python3 -B -m unittest discover -s tools/boards/sbk-edge-horus -p 'test_*.py'
```

Kiểm thêm các đường overlay/hook/patch trong defconfig, JSON lock/profile,
syntax shell và viewer HTTP/tiêu đề với artifact directory mới. Đây là
kiểm recipe trên host, không phải full BSP build hoặc boot/HIL của board.
Kết quả checkpoint được lưu trong
[biên bản kiểm tra](evidence/2026-12-09-name-checks.json): 45/45 test Python
đạt trên VM Ubuntu 22.04; 16 file Python và 15 file shell qua kiểm syntax,
5 đường overlay/hook/fragment trong defconfig tồn tại. Viewer HTTP/tiêu đề
và API đạt; 131 liên kết tài liệu nội bộ hợp lệ, không còn tham chiếu source
đến đường dẫn board cũ. Pin SSH và hash ZIP evidence lịch sử không đổi. Chưa full build
BSP, tích hợp SDK 6.1 hoặc kiểm trên board thật trong checkpoint này.
