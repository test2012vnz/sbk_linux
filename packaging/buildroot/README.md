# Buildroot packaging

BR2_EXTERNAL dùng profile `sbk_edge_horus_dev_defconfig` cho SBK Edge Horus,
dựa trên phần cứng Forlinx OK3562-C và BSP R2 đã dùng ở B2.1:
headless/systemd, rootfs chỉ đọc, persistent OS state trên userdata, mạng/
IPsec/chrony và recipe thư viện đã pin. Recipe image sở hữu version/runtime
library; SDK xuất từ cùng build. Đây chưa là image ứng dụng hoặc bằng chứng
boot board. Xem [quy trình và cấu hình B2.1](../../docs/boards/sbk-edge-horus/sbk-image-build.md).

Scope sửa boot/console lab bổ sung stat, mode overlay, enrollment mật khẩu
cục bộ và xuất rootfs riêng giữ userdata.
[Cấu hình, build và nạp rootfs](../../docs/boards/sbk-edge-horus/console-lab-rootfs.md).

Bước 1 DHCP/SSH lab đã duyệt bổ sung input port/CIDR/public key, bootstrap
NetworkManager, binding SSH theo IP active và sửa `/var/empty` trong seed.
Full build xuất cả rootfs riêng và firmware tổng. [Cấu hình và giới hạn
kiểm chứng](../../docs/boards/sbk-edge-horus/lab-network-ssh.md).

Chỉnh config/fragment/overlay tại repo Windows rồi dùng runner profile
`sbk-dev`. Không chỉnh cây build VM làm nguồn chính. Thay toolchain/init
hoặc thêm/bỏ package phải dùng output sạch; runner kiểm baseline vendor và
snapshot recipe của mỗi attempt. Tích hợp application package thuộc B2.2.

## Profile RAM 256 MiB

Yêu cầu cấu hình board là tối đa **2 cổng Ethernet vật lý**, mẫu đủ hai cổng dùng một WAN và một LAN. Mục tiêu **8 tunnel IPsec đồng thời** thuộc đợt sau. [Kế hoạch Ethernet/IPsec](../../docs/development/board-256mib-ethernet-ipsec-capacity-plan.md).

- Khi có image đích, bật policy phần cứng 256 MiB khi nạp inventory và cấu hình Startup Runtime. Preflight có thể dùng `sbk-edge-runtime --validate-hardware --hardware-config FILE --profile-256-mib`. Bật profile IPC 256 MiB khi composition tạo IPC server/client. Lập danh sách daemon, driver và plugin theo inventory của board. Giữ Ethernet WAN/LAN, RS485, IPsec, Modbus/IEC104 và các thiết bị cần dùng.
- Chốt quota cùng số đo cho log, `/tmp`, cache lịch sử và buffer OTA. Bundle RAUC tải theo luồng xuống vùng staging trên eMMC có quota. Kiểm chữ ký, deadline và phục hồi theo contract OTA.
- Ghi `MemTotal`, mức `MemAvailable` thấp nhất trong bài tải đồng thời, PSS theo tiến trình, socket memory, độ trễ và OOM. Tiêu chí dự án là còn ít nhất 25% `MemTotal` khả dụng ở tải nghiệm thu. Đo guest trước và xác nhận trên board thật.

[Tài liệu build sản phẩm](../../docs/development/production-build-plan.md) · [Preflight đã kiểm trên image QEMU](../../docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#4-kiểm-tra-image-qemu-chưa-cần-board) · [Baseline Release OS và hai app trên QEMU](../../docs/development/ram256-release-baseline.md) · [Số đo IPC 256 MiB](../../docs/development/vp03-cp0.3g-256mib-encoding-and-pressure.md).
