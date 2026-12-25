# SBK Edge Horus

Tên target là `sbk-edge-horus`, dựa trên phần cứng Forlinx OK3562-C.
Baseline đang dùng recipe Linux 6.1.118 R1. Các checkpoint Linux 5.10.198
R2 ghi lại quy trình, build ID và artifact đã kiểm tại thời điểm đó.
Xem [quy ước tên và migration](naming.md).

| Cần xem | Tệp hoặc thư mục |
| --- | --- |
| Build nền Linux 6.1.118 R1 | [Recipe, lệnh chạy và kiểm image R1](linux61-baseline.md) |
| Rootfs tối giản và cross SDK R1 | [Cấu hình và lệnh build](linux61-baseline.md#profile-horus-r1-headless) · [Kết quả bước 1](linux61-baseline.md#kết-quả-horus-r1-headless-05-ngày-10122026) |
| Firmware tổng R1 để nạp một lần | [File RKFW và hướng dẫn nạp eMMC](linux61-baseline.md#firmware-nạp-tổng-emmc-từ-headless-r1) |
| Horus compact eMMC 256 MB | [Firmware, bảng phân vùng và kiểm dung lượng](linux61-baseline.md#firmware-compact-emmc-256-mb) |
| Horus eMMC 256 MB với rollback A/B | [Firmware, layout và bước kiểm trên board](compact-ab.md) |
| VM đã dọn BSP/cache cũ để chuẩn bị SDK Linux 6.1 | [Checkpoint cleanup 09/12/2026](vm-cleanup.md) |
| Thứ tự triển khai từ lab tới storage 256 MB | [Kế hoạch tổng hợp](implementation-roadmap.md) |
| Chuẩn bị VM, chạy build và kiểm image | [Build image nền R2](build-image.md) |
| SDK, file cấu hình và cách thay đổi | [SDK và cấu hình](sdk-config.md) |
| Cấu hình image SBK và phạm vi B2 | [Phương án](sbk-image-plan.md) · [Triển khai B2.1](sbk-image-build.md) |
| Image nền và kết quả kiểm B1 | [Checkpoint B1 ngày 07/12/2026](b1-checkpoint.md) |
| Image SBK, SDK và kết quả kiểm B2.1 | [Checkpoint B2.1 ngày 07/12/2026](b2-checkpoint.md) |
| Log board và cấu hình cần điều chỉnh | [Rà log mới08/12, hai cổng sau RESET](lab-network-ssh.md#rà-log1156-và-kiểm-hai-cáp-sau-reset--08122026) · [Review07/12 trước sửa](boot-log-review.md) |
| Rootfs sửa boot, quyền file và console lab | [Build rootfs riêng, nạp giữ userdata](console-lab-rootfs.md) |
| Một file firmware tổng sau sửa console | [Gói update.img](console-lab-rootfs.md#gói-tổng-updateimg) |
| Sửa DHCP hai cổng, SSH LAN và agent kiểm board | [Cấu hình/vận hành đã triển khai](lab-network-ssh.md) · [Scope bước 1 đã duyệt](lab-network-ssh-fix-plan.md) |
| Giới hạn flash eMMC/NAND 256 MB | [Ngân sách storage và backend chưa chốt](flash-256mb-budget.md) |
| Đo footprint và lập phương án flash256MB | [Audit bước2 đã duyệt](footprint-audit.md) |
| Lệnh build, lock BSP và gói host | [Recipe trong repo Windows](../../../tools/boards/sbk-edge-horus/) |
| Log, manifest, checksum và firmware | `build/boards/sbk-edge-horus/artifacts/` trên Windows |
| Xem log đang chạy trong trình duyệt | [Viewer cổng 8765](http://127.0.0.1:8765/) · [Cách khởi động](build-image.md#xem-log-qua-cổng-cố-định) |
| Trạng thái và bằng chứng checkpoint | [SESSION.md](../../../SESSION.md) |

Windows giữ Git, recipe và đầu ra bàn giao. Ubuntu VMware chạy build từ recipe được chia sẻ chỉ đọc.
