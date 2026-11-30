# Buildroot packaging

BR2_EXTERNAL tree/package/patch cho image dự án quản lý khi được triển khai. Recipe image sở hữu version/runtime library và tạo manifest tái lập. Không dùng sự hiện diện của thư mục này làm bằng chứng đã có image boot được.

## Profile RAM 256 MiB

Yêu cầu cấu hình board là tối đa **2 cổng Ethernet vật lý**, mẫu đủ hai cổng dùng một WAN và một LAN. Mục tiêu **8 tunnel IPsec đồng thời** thuộc đợt sau. [Kế hoạch Ethernet/IPsec](../../docs/development/board-256mib-ethernet-ipsec-capacity-plan.md).

- Khi có image đích, bật policy phần cứng 256 MiB khi nạp inventory và cấu hình Startup Runtime. Preflight có thể dùng `sbk-edge-runtime --validate-hardware --hardware-config FILE --profile-256-mib`. Bật profile IPC 256 MiB khi composition tạo IPC server/client. Lập danh sách daemon, driver và plugin theo inventory của board. Giữ Ethernet WAN/LAN, RS485, IPsec, Modbus/IEC104 và các thiết bị cần dùng.
- Chốt quota cùng số đo cho log, `/tmp`, cache lịch sử và buffer OTA. Bundle RAUC tải theo luồng xuống vùng staging trên eMMC có quota. Kiểm chữ ký, deadline và phục hồi theo contract OTA.
- Ghi `MemTotal`, mức `MemAvailable` thấp nhất trong bài tải đồng thời, PSS theo tiến trình, socket memory, độ trễ và OOM. Tiêu chí dự án là còn ít nhất 25% `MemTotal` khả dụng ở tải nghiệm thu. Đo guest trước và xác nhận trên board thật.

[Tài liệu build sản phẩm](../../docs/development/production-build-plan.md) · [Preflight đã kiểm trên image QEMU](../../docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#4-kiểm-tra-image-qemu-chưa-cần-board) · [Baseline Release OS và hai app trên QEMU](../../docs/development/ram256-release-baseline.md) · [Số đo IPC 256 MiB](../../docs/development/vp03-cp0.3g-256mib-encoding-and-pressure.md).
