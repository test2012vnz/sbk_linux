# sbk-edge-connector

`sbk-edge-connector` sở hữu phiên IEC104 và DB lịch sử. Listener nhận `EvnProjection`, giữ quality và tuổi dữ liệu. Worker SQLite độc quyền giữ quota, retention và cursor. SQLite schema v1 của kho đã có được mở lại theo identity trạm và CA hiện hành.

DB mới do Connector tạo có branch metadata format1 bền qua append/replay/reboot, độc lập ID trạm/cursor. DB legacy vẫn đọc được và `iec104_archive_stats.lineage` trả null; không tự adopt. Metadata sai/phiên bản tương lai chặn archive startup, không fallback sang legacy. User_version1 và payload giữ nguyên; [format, adoption và compatibility test](../../docs/development/ota-archive-lineage.md). Metadata hiện là diagnostic, chưa cấp quyền OTA hoặc chứng minh fallback software/data.

## Build và chạy

```sh
cmake -S . -B "$LINUX_BUILD" -DSBK_EDGE_ENABLE_IEC104_LAB=ON -DSBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=ON
cmake --build "$LINUX_BUILD" --target sbk-edge-connector
cmake --install "$LINUX_BUILD" --prefix "$CONNECTOR_STAGE" --component Connector
"$LINUX_BUILD/apps/connector/sbk-edge-connector" /etc/sbk-edge/connector.json
```

File mẫu dùng một địa chỉ LAN đã được net-agent áp dụng trên `eth1`. Thư mục lưu DB phải có sẵn và nằm trên vùng có quota riêng cho SQLite cùng WAL. `runtime_ipc` chỉ tới thư mục socket, cặp khóa riêng của Connector và public key Runtime đã provision. Component `Connector` cài executable và file mẫu. [File cấu hình mẫu](../../packaging/connector/connector.example.json).

Connector kiểm tra IPv4 thuộc interface LAN được cấu hình trước khi mở listener. Master replay phải khớp IPv4 đã provision. Việc kiểm ingress theo interface/VPN thuộc policy firewall của net-agent. Khởi động bình thường lấy UTC từ Linux sau khi đồng hồ synchronized. Chưa có UTC hợp lệ thì trì hoãn capture, expiry và replay. [Linux `adjtimex`](https://man7.org/linux/man-pages/man2/adjtimex.2.html).

## Nguồn snapshot và kiểm thử

Khi có `runtime_ipc`, Connector mở QueryClient ZeroMQ CURVE, yêu cầu `telemetry.evn.read` và poll tối đa 4 Hz. Dữ liệu sai, trùng sequence hoặc hết tuổi bị loại. Khi Runtime báo hết dữ liệu khả dụng, Connector xóa projection live và listener phát quality invalid. Lỗi IPC ngắn hạn giữ projection đến deadline ban đầu của nó. Replay tiếp tục từ kho riêng khi UTC hợp lệ.

`--fixture-stdin` dùng pipe riêng của test harness cho chẩn đoán, UTC mô phỏng và nhịp ghi rút ngắn. Khi chạy với IPC, lệnh đưa projection trực tiếp qua stdin bị từ chối. Runtime trong QEMU nhận dữ liệu thiết bị mô phỏng ở composition development rồi trao đổi với Connector bằng Protobuf qua ZeroMQ. Target hiện có trong build development opt-in. Backend board, provisioning hệ thống và control production thuộc nghiệm thu tiếp theo. [Contract IEC104](../../docs/architecture/iec104-northbound.md) · [Cách chạy QEMU](../../tools/qemu/README.md#connector-iec104-trên-qemu-arm64).

Runtime restart trên cùng endpoint và khóa đã provision được phục hồi tự động qua QueryClient. Sequence có thể bắt đầu lại từ 1 ở epoch mới, với capture timestamp tăng. Diagnostic fixture `iec104_stats` có `ipc_epoch_changes` đếm số lần Connector nhận epoch khác sau snapshot đầu tiên. Server yêu cầu Runtime `running` hoặc `degraded`, cùng epoch với snapshot và quality còn hiệu lực ở từng điểm. [Kế hoạch và regression phục hồi](../../docs/development/nb03-connector-runtime-recovery-plan.md).

Checkpoint `--nb03-runtime-polling` dùng Runtime trực tiếp đọc register từ simulator RTU/TCP, dựng canonical snapshot và telemetry. Connector tiếp tục dùng cùng contract ZeroMQ/config v1. Archive ghi các điểm được giải mã từ polling, với quality và timestamp từ Runtime. [Luồng polling](../../docs/development/runtime-device-polling.md).

Optional `archive_catalog:{"hardware":"/absolute/hardware.json"}` cùng `time_ipc` bật publisher metadata kho cho Manager trên chính connection đọc giờ. Cần key Connector riêng với quyền publisher, Manager bật binding cùng file Connector; key chỉ đọc giờ không được nâng quyền tự động. Capture serial-worker có deadline500ms, một future, original expiry và producer mới mỗi worker; không đọc diagnostic cache thay progress hoặc mở SQLite từ thread IPC. [Cấu hình, lifetime và kiểm thử](../../docs/development/ota-archive-catalog-ipc.md#c3b3-executable-và-typed-reader). Metadata này chưa cấp install authority.
