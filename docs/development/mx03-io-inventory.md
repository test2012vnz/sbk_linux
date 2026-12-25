# MX03 · Mở rộng inventory phần cứng cho DI/DO/AI/CAN (GAP03)

Tài liệu đặc tả phần mềm đã triển khai cho hạng mục `MX03` (mở rộng `PL08`/`PL09` theo `GAP03` và yêu cầu kiểm thử `MKT-T03`), được xác minh native trên Ubuntu VMware (`Debug`, `ASan/UBSan`, `Release`).

## 1. Mục tiêu và ranh giới tương thích

- **Giữ nguyên hợp đồng v1:** `schemas/hardware.schema.json` (v1, khóa `maxItems: 0` cho `digital_inputs`, `digital_outputs`, `analog_inputs`, `can_ports`), `HardwareConfigLoader` v1 và `domain::ResourceKind` (`1..7` cho IPC Protobuf wire v1) không thay đổi.
- **Opt-in schema v2:** Bổ sung `schemas/hardware-v2.schema.json` (`schema_version: 2`) cho phép khai báo đầy đủ collection `digital_inputs`, `digital_outputs`, `analog_inputs`, `can_ports` (rỗng hoặc có phần tử), với ID logic ổn định (`id`), không thêm trường `count` trùng lặp và không hard-code số cổng theo model board.
- **Không fallback ngầm sang mock:** Các adapter `mock_di`, `mock_do`, `mock_ai`, `mock_can` chỉ được phép khi `environment == "lab"`. Trong môi trường `production`, cả loader lẫn resolver đều chặn fail-closed.

## 2. Thành phần và mã nguồn

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| Schema v2 | `schemas/hardware-v2.schema.json` | JSON Schema Draft-07 cho `schema_version: 2`, định nghĩa cấu trúc DI/DO/AI/CAN, polarity, debounce, scaling, safe state và danh sách protocol CAN. |
| Domain & guards | `libs/domain/include/sbk_edge/domain/io_inventory.hpp`, `libs/domain/src/io_inventory.cpp` | Kiểu dữ liệu `ExtendedHardwareInventory`, `IoPortKind`, `IoCapabilityStatus`, hàm `resolve_io_capabilities` và 3 bộ guard `MKT-T03`. |
| Loader & formatter | `libs/config/include/sbk_edge/config/io_hardware_loader.hpp`, `libs/config/src/io_hardware_loader.cpp`, `libs/config/hardware_v2_schema.hpp.in` | Target `sbk_edge_io_config` (`sbk::edge::io_config`): nạp thống nhất cả v1 và v2, kiểm semantic nâng cao và xuất JSON capabilities qua `format_io_capabilities_json`. |
| Lab fixture | `configs/lab/lab-io-extended-v2.hardware.json` | Hồ sơ lab mẫu v2 có đủ RS485, Ethernet và 1 cổng cho mỗi loại `DI`/`DO`/`AI`/`CAN`. |
| Unit tests | `tests/unit/domain/io_inventory_test.cpp`, `tests/unit/config/io_hardware_loader_test.cpp` | Target CTest `sbk-edge-io-inventory-tests` (label `mx03`), phủ resolver, loader v1/v2 và `MKT-T03`. |

## 3. Kiểm tra semantic và độ an toàn của Loader v2

`IoHardwareConfigLoader` áp dụng cùng rào giới hạn kích thước đầu vào (tối đa 1 MiB, khóa độ sâu JSON, chống duplicate key ở mọi object, trả `DiagnosticCode` chuẩn):
- Nếu `schema_version == 1`: ủy quyền cho `HardwareConfigLoader` v1 và bọc thành `ExtendedHardwareInventory` với 4 collection I/O rỗng.
- Nếu `schema_version == 2`: kiểm JSON Schema v2, sau đó kiểm semantic:
  - Không trùng `id` trên toàn bộ collection (RS485, Ethernet, peripheral, DI, DO, AI, CAN).
  - Không trùng cặp GPIO `(chip, line)` giữa tất cả DI và DO; không trùng `(device, channel)` của AI; không trùng `interface` của CAN.
  - Chỉ chấp nhận adapter trong allowlist từng loại (`linux_gpiod`/`mock_di`, `linux_gpiod`/`mock_do`, `linux_iio`/`mock_ai`, `socketcan`/`mock_can`), đồng thời chặn `mock_*` khi `environment == "production"`.
  - Kiểm `raw_min < raw_max` và `scaled_min != scaled_max` cho AI, `bitrate_bps > 0` cho CAN, và áp dụng ngân sách tài nguyên `HardwareCapacityProfile`.

## 4. Capability Resolver & định dạng JSON

`domain::resolve_io_capabilities(inventory, adapters)` đối chiếu từng cổng khai báo với danh sách `IoAdapterCapability` hiện có ở runtime và trả về `IoResolutionReport`:
- Trạng thái từng cổng (`IoCapabilityStatus`):
  - `ready`: adapter khớp loại cổng, sẵn sàng, không vi phạm môi trường và (với CAN) hỗ trợ đủ protocol khai báo.
  - `mock_blocked_in_production`: profile là `production` nhưng cấu hình hoặc adapter là mock.
  - `unsupported_adapter`: adapter chưa đăng ký hoặc sai loại cổng.
  - `unavailable`: adapter có đăng ký nhưng driver/thiết bị chưa sẵn sàng (`available == false`).
  - `unsupported_protocol`: cổng CAN có protocol không nằm trong `supported_protocols` của adapter.
- Cờ `startup_blocked = true` nếu bất kỳ cổng nào đánh dấu `required == true` không đạt trạng thái `ready`. Cổng optional không sẵn sàng chỉ báo trạng thái rõ ràng mà không chặn khởi động.
- `config::format_io_capabilities_json(inventory, resolution)` xuất JSON có `schema_version`, `startup_blocked` và 4 mảng `digital_inputs`, `digital_outputs`, `analog_inputs`, `can_ports` kèm trạng thái driver/protocol để tầng Manager/Web tiêu thụ.

## 5. Bộ guard `MKT-T03`

1. **`DigitalInputDebouncer`:** dùng đồng hồ monotonic (`std::uint64_t now_ms`), bỏ qua xung nhiễu ngắn hơn `debounce_ms` và chỉ chuyển trạng thái logical khi tín hiệu ổn định đủ ngưỡng; áp dụng `active_low` tại ranh giới đọc.
2. **`evaluate_analog_input`:** từ chối giá trị không hữu hạn (`NaN`/`Inf`) và giá trị nằm ngoài dải hợp lệ `[raw_min, raw_max]` (ví dụ lỗi đứt dây 4–20 mA) bằng trạng thái `AnalogQuality::invalid` (không ép về `0` hoặc `good`), chỉ nội suy tuyến tính sang đơn vị kỹ thuật khi hợp lệ.
3. **`DigitalOutputController`:** khởi tạo tức thì theo `boot_state`, chuyển đổi trạng thái logical ↔ physical theo `active_low`, từ chối lệnh ghi khi `read_only` hoặc chưa sẵn sàng, và cưỡng bức hồi về `safe_state` khi vượt `command_timeout_ms` (monotonic clock) mà không có cập nhật hợp lệ.

## 6. Cách build và kiểm thử

Trên môi trường Linux (GCC 13+, CMake 3.28+, Ninja):

```bash
cmake --build build/linux-debug --target sbk-edge-io-inventory-tests sbk-edge-config-tests
ctest --test-dir build/linux-debug --output-on-failure -L mx03
ctest --test-dir build/linux-debug --output-on-failure -R '(^|/)HardwareConfig\.|LabProfileTest'
```

Kết quả đã kiểm chứng trên Ubuntu VMware (25/12/2026):
- **Debug:** `6/6` `mx03` + `43/43` hồi quy v1 (`49/49`).
- **ASan/UBSan:** `6/6` `mx03` + `43/43` hồi quy v1 (`49/49`).
- **Release:** `6/6` `mx03` + `43/43` hồi quy v1 (`49/49`).

Chi tiết checksum, thời gian chạy và môi trường xem tại [bằng chứng kiểm thử MX03](../../build/evidence/mx03-io-inventory-vmware/report.md).

## 7. Phần chưa kiểm chứng / phạm vi tiếp theo

- Driver Linux thật (`libgpiod`, Linux IIO, SocketCAN) và kiểm chứng điện/timing/HIL trên board có phần cứng DI/DO/AI/CAN thật.
- Mở rộng IPC Protobuf/Manager API để xuất live capabilities v2 trong tiến trình production (khi có board/profile v2 mục tiêu).
