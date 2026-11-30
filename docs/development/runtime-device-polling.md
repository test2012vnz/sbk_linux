# Runtime device polling

Mở rộng MRP nhận logical config từ Manager thay vì để CLI làm owner persistent. DevicePolling dùng decoder đã pin trong catalog; physical binding được composition cấp lại mỗi boot. File mode cũ giữ tương thích. [Apply, recovery và startup](manager-runtime-polling.md).

## Ownership và luồng dữ liệu

`DevicePolling` trong `apps/runtime/` sở hữu các pool transport và vòng polling. Mỗi bus RS485 và endpoint TCP đang có thiết bị được gán một worker tuần tự. Thiết bị cùng transport dùng chung context. Simulator chỉ phục vụ Modbus register. Runtime đọc register, giải mã bằng `ModbusReadProfile`, tạo `DeviceSnapshot` bất biến và dựng `EvnProjection`. Connector lấy projection qua `telemetry.evn.read` trên ZeroMQ CURVE rồi phục vụ IEC104 và archive.

Component được build khi cả adapter RTU/TCP lab đã bật. Adapter RTU kiểm PTY, checkpoint TCP dùng địa chỉ IPv4 loopback. Mode `serve-256mib-polling` của `sbk-edge-ipc-lab` là composition development cho checkpoint này. RuntimeCore vẫn giữ hardware inventory, lifecycle và epoch. Driver serial thật, điều khiển chiều RS485 và bootstrap production được nghiệm thu riêng khi tích hợp board.

## Cấu hình polling v1

File tối đa 32 KiB, độ sâu JSON tối đa 16. Parser từ chối key trùng, key thiếu/thừa, sai version và số ngoài giới hạn. Config có các field bắt buộc sau.

| Field | Kiểu và quy tắc |
| --- | --- |
| `schema_version` | Integer 1 |
| `site_revision` | UInt64 khác 0 |
| `poll_interval_ms` | Integer 100–1000, khoảng thời gian tối thiểu giữa hai lượt bắt đầu vòng poll của một group |
| `max_age_ms` | Integer 100–5000, tuổi tối đa của sample khi dựng telemetry |
| `max_skew_ms` | Integer 0 đến `max_age_ms` |
| `rs485` | Danh sách `{port_id,path}`, mỗi port trong hardware inventory có đúng một binding PTY. Số cổng suy từ danh sách |
| `tcp_endpoints` | Tối đa 16 phần tử `{id,address,port}`, địa chỉ IPv4 và port 1–65535. Checkpoint dùng endpoint loopback |
| `devices` | 1–32 phần tử có ID logic và station duy nhất |

Mỗi device có đúng tám field `id`, `role`, `profile`, `transport`, `endpoint`, `unit`, `power_point`, `inverted`. `id` là UInt32 khác 0. `role` thuộc `pcc`, `pv`, `pcs`. `profile` là đường dẫn tuyệt đối tới profile đã version. `transport` là `rtu` hoặc `tcp` và phải khớp profile. `endpoint` tham chiếu port ID hoặc TCP endpoint ID, unit 1–247. `power_point` phải có trong profile và phù hợp với role theo contract EVN. `inverted` là boolean khai báo chiều công suất. Cùng transport/endpoint/unit không được xuất hiện hai lần.

Validation diễn ra trước khi mở pool. TCP pool kiểm ID/địa chỉ vật lý trùng và giới hạn endpoint. PTY pool kiểm inventory, đường dẫn devpts, ownership và lock của từng bus. Thiếu binding, đường dẫn không hợp lệ hoặc owner khác đang giữ bus làm startup polling thất bại. Config được nạp một lần. Thay topology/profile cần dừng owner rồi khởi động lại theo maintenance.

## Polling, thời gian và quality

Mỗi lượt đọc một device có deadline monotonic 700 ms dùng chung cho identity probe và các register block. Block dùng function FC03/FC04 và kích thước từ profile. Khi có identity probe, Runtime kiểm mã thiết bị trước khi giải mã telemetry. Identity không xác minh được làm các point của lượt đó mang `configuration_error`.

Mỗi block giữ timestamp lúc nhận và giải mã. Exception Modbus mang `configuration_error`, lỗi giao tiếp/deadline mang `communication_error`. Transport lỗi giữ output buffer cũ, decoder nhận trạng thái lỗi và phát point không có value hợp lệ. `DeviceSnapshot` có binding chứa Runtime epoch, device ID, config revision và identity generation. Sequence của từng device chỉ do worker sở hữu transport tăng.

Luồng composition đọc các snapshot atomic và dựng projection khoảng mỗi 50 ms, độc lập I/O. Projection giữ timestamp của từng point, áp dụng tuổi và skew đã cấu hình. Việc dựng projection mới không gia hạn sample cũ. `EvnTelemetrySlot` chỉ có một writer, IPC reader giữ shared immutable snapshot khi encode. Worker gặp exception ngoài lỗi transport đã phân loại sẽ đặt `failed`, composition xóa telemetry slot và query trả `VIEW_UNAVAILABLE`.

Runtime restart đóng các owner cũ và tạo epoch mới. Connector thương lượng lại server binding, nhận sequence mới và giữ archive riêng. Timeout RTU làm stream quarantined theo contract transport hiện có. Khôi phục link sau timeout cần mở lại owner/context, tránh nhận response cũ thành kết quả của transaction mới.

## Lifecycle và diagnostic development

```text
serve-256mib-polling ENDPOINT_DIRECTORY KEY_DIRECTORY HARDWARE_JSON
start
polling-start /absolute/path/polling.json
stats
quit
```

`polling-start` trả event `polling_started` có `started`. Mode này từ chối lệnh đưa projection `telemetry` từ bên ngoài. `stats.polling` gồm `devices`, `reads`, `unsuccessful_reads`, `identity_rejections`, `captures`, `failed`. Counter được đọc atomic. Khi dừng, composition xóa telemetry slot, request stop mọi worker, đánh thức wait, join worker, đóng transport rồi dừng IPC và RuntimeCore. Query mới thấy `VIEW_UNAVAILABLE` trong khi owner đang đóng. I/O thiết bị chạy ngoài state lock của Runtime.

## Build và kiểm thử

Native cần bật `SBK_EDGE_ENABLE_RTU_LAB`, `SBK_EDGE_ENABLE_TCP_LAB`, `SBK_EDGE_ENABLE_IEC104_LAB`, `SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB` và khai báo dependency root libmodbus đã pin. Target `sbk-edge-ipc-lab`, `sbk-edge-connector`, `sbk-edge-dv01-rtu-lab` và `sbk-edge-dv02-tcp-lab` dùng cùng codebase.

CTest `runtime-device-polling-process` tạo simulator register, lấy binding PTY và port TCP qua readiness event, ghi file polling v1 rồi khởi động Runtime và Connector. Kiểm cấu hình sai, owner bus trùng, identity probe, telemetry PCC/PV/PCS, lỗi PCC, timeout/quarantine, Runtime restart và archive từ dữ liệu polling.

```sh
ctest --test-dir "$LINUX_BUILD" -R '^runtime-device-polling-process$' --output-on-failure --no-tests=error
bash tools/qemu/build-arm64-wan-lan.sh --nb03-runtime-polling "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-runtime-polling \
  "$ARM_BUILD" "$ARM_KERNEL_RELEASE" build/evidence/qemu-arm64-runtime-polling-recheck
```

QEMU dùng cùng test flow, net-agent áp dụng WAN DHCP/LAN và master IEC104 nằm ngoài guest qua TAP LAN. Kiểm WAN deny khi listener đang phục vụ LAN, WAN mất lease/phục hồi, thiết bị không phản hồi và Runtime restart. Bộ nhớ/PSS được lấy tại từng pha của scenario ba thiết bị. Capacity tối đa và tải production cần benchmark riêng.

[Kế hoạch và checkpoint](runtime-device-polling-plan.md) · [Transport IPC](ipc-query-transport.md#đọc-snapshot-telemetry-evn) · [Connector](../../apps/connector/README.md).
