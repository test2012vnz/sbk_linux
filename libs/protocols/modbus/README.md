# Modbus

## Transport RTU lab

`PtyRtuPool` nhận inventory lab đã validate và danh sách mapping từ ID RS485 tới PTY slave. Mỗi ID và mỗi endpoint chỉ xuất hiện một lần. Pool kiểm descriptor thuộc devpts và khóa nó trước khi chỉnh tty sang raw 9600 8N1, tắt flow control. Khi đóng hoặc khởi tạo thất bại, descriptor đã mở được dọn và tty được khôi phục theo khả năng của driver. Caller giữ pool sống cho đến khi các thao tác đang chạy kết thúc.

`read_holding` thực hiện FC03 với unit 1–247 và vùng thanh ghi hợp lệ. Mỗi bus có một context libmodbus và một mutex riêng. Hai bus có thể đọc đồng thời. Lệnh đến cùng bus trong lúc có giao dịch nhận `busy`. Response timeout lấy từ thời hạn monotonic còn lại. Adapter kiểm cancellation trước I/O và ngay khi hàm libmodbus đồng bộ trả về. Output chỉ đổi khi đủ dữ liệu hợp lệ trong thời hạn.

`read_input` thực hiện FC04 qua cùng owner, mutex, deadline, quy tắc thay output và cách ly bus. Profile v2 dùng FC04 để đọc device code và telemetry.

Exception Modbus hợp lệ giữ bus sẵn sàng cho thao tác kế tiếp. Timeout hoặc lỗi khiến trạng thái giao dịch chưa xác định đặt bus vào `quarantined`. Lab phải thay phiên PTY để đọc tiếp vì phản hồi RTU muộn có thể trùng với lệnh sau. Schema inventory và IPC giữ nguyên. Target thử nghiệm mặc định tắt, dùng libmodbus `3.1.10-1ubuntu1` và chỉ build khi bật `BUILD_TESTING` cùng `SBK_EDGE_ENABLE_RTU_LAB`.

[Checkpoint DV01](../../../docs/development/dv01-rs485-transport-plan.md) · [Lệnh build/chạy QEMU ARM64](../../../tools/qemu/README.md#dv01-rtu-dưới-tải-wanlan-và-ipc).

## Transport TCP lab

`TcpPool` nhận clock monotonic sống cùng pool, danh sách endpoint IPv4 dạng số, giới hạn số endpoint và thời gian backoff. Caller dùng cùng clock cho `ResourceOperation`. Constructor từ chối ID hoặc địa chỉ/cổng trùng, port 0, địa chỉ sai và danh sách vượt ngân sách. Mỗi endpoint có tối đa một giao dịch, một context libmodbus và một socket mở lười để phục vụ FC03.

`read_input` bổ sung FC04 bằng cùng connection owner và luật timeout/backoff của FC03. Đường profile EH12 dùng FC04 cho telemetry và health.

Connect nonblocking theo deadline, kiểm `SO_ERROR` trước khi truyền. Phần còn lại của cùng deadline dùng làm libmodbus response timeout. Đường receive đồng bộ thấy cancellation khi trả về. Thao tác chỉ cập nhật output khi đã đọc đủ và còn thời hạn. Timeout hoặc lỗi giao dịch chưa xác định đóng socket. Lần đọc đến trong thời gian chờ nhận `backoff`; lần đến sau đó có thể connect lại. Exception Modbus hợp lệ giữ kết nối.

Build dùng `BUILD_TESTING=ON`, `SBK_EDGE_ENABLE_TCP_LAB=ON` và cùng `SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT` với target RTU. Target `sbk-edge-dv02-tcp-lab` kiểm pool bằng hai peer trên loopback. [Phạm vi DV02](../../../docs/development/dv02-tcp-pool-scheduler-plan.md).

Chế độ `serve` dùng hai slot worker của `TransactionScheduler`. Hai peer loopback mô phỏng một thiết bị đọc thành công và một thiết bị nhận request rồi im lặng. Trình đo đếm đọc thành công và timeout theo từng pha, đồng thời kiểm server thực sự đã nhận request. [Contract scheduler](../../transport/README.md).

## Các mốc giao thức kế tiếp

Northbound TCP server có mốc riêng. Register map, version, word order, scale và sentinel thuộc profile cùng golden vector. Việc ghi thiết bị đi qua Runtime arbitration và transport owner. Board thật dùng `linux_termios` cùng gate driver và timing riêng.

## EVN northbound

`sbk::edge::modbus_evn` cung cấp projection register cho `evn.legacy-v1`, `evn.2026-v1` và parser đọc TCP. [Technical EVN northbound](../../../docs/architecture/evn-northbound.md).

## SolarBK northbound

`sbk::edge::modbus_solarbk` cung cấp map FC04 IR0–5649, FC03 holding view và codec lệnh cho `solarbk.legacy-v1`. Map giữ slot inverter/meter theo ID và tạo từng cửa sổ từ snapshot. Fixture QEMU dùng cùng listener LAN và Runtime policy owner với EVN. [Technical SolarBK northbound](../../../docs/architecture/solarbk-northbound.md).
