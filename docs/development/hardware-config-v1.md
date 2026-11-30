# Hardware config v1 trong G0.1

Trạng thái: đã có schema, loader và CLI kiểm tra trên Linux; P2 đã tích hợp runtime lab với profile/hash, registry/status/store và backend mock. Validation chỉ kiểm cấu hình khai báo. Resolver/driver thật và trạng thái sẵn sàng điều khiển thuộc đợt tiếp theo.

[Contract tài nguyên phần cứng và HardwareRegistry](../architecture/resource-registry-contract.md) chốt đầu ra bước 2 G0.2, giữ schema v1 và quy định resolution, required/optional, ownership và status. Contract này chưa thay đổi hành vi CLI G0.1 dưới đây.

[Hướng dẫn backend mock](mock-resource-backend.md) mô tả phần bước 3 đã triển khai; adapter declaration được validator nhận diện không đồng nghĩa backend tương ứng đã hỗ trợ tài nguyên đó.

[Profile và registry](hardware-registry.md) mô tả API load_profile_text/load_profile_file và SHA-256 trên cùng buffer đã validate. API validation/CLI dưới đây giữ nguyên format, không tự xuất raw profile hoặc khởi động runtime; T1 bổ sung exit 8 khi stdout lỗi.

## Nguồn và cách chạy

Schema nguồn: [hardware.schema.json](../../schemas/hardware.schema.json), JSON Schema Draft 7. Schema được nhúng vào binary từ file nguồn khi CMake configure; sửa schema tự kích hoạt reconfigure. Runtime không cần tìm schema trong source tree hoặc tải schema từ Internet.

Tên sản phẩm hiện là `sbk-edge-linux`; schema identifier là `https://sbk-edge-linux.invalid/schemas/hardware-v1.json`. Đổi identifier/title không đổi trường hoặc `schema_version: 1`. Fixture lab dùng alias `/dev/sbk-edge/...`; chưa có dữ liệu/cấu hình board production cần migration.

Ví dụ sau khi build Debug:

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime \
  --validate-hardware \
  --hardware-config configs/lab/lab-2rs485-2eth.hardware.json
```

CLI G0.1 yêu cầu rõ chế độ `--validate-hardware` và đường dẫn file; không tự khởi động daemon hoặc chọn profile thay thế. Kết quả JSON ra stdout, log tóm tắt ra stderr. Dùng `--help` hoặc `--version` để xem thông tin.

### Profile phần cứng 256 MiB

```sh
sbk-edge-runtime --validate-hardware --hardware-config hardware.json --profile-256-mib
```

Tùy chọn áp tối đa hai mục trong `ethernet_ports`. Cổng vẫn tính vào giới hạn nếu role của cổng trong `network.json` là `disabled`. Khi vượt trần, CLI trả exit 4 với `hardware_capacity_exceeded` tại `/ethernet_ports`, kèm số cổng khai báo. Mẫu đủ hai cổng dùng WAN và LAN theo ID logic trong `network.json`.

Composition bật cùng policy bằng `HardwareConfigLoader{HardwareCapacityProfile::low_memory_256_mib}` khi nạp inventory để truyền cho Manager và Runtime. Schema chung tiếp tục mô tả được board nhiều cổng. Profile 256 MiB đến từ cấu hình khởi động tin cậy của image.

## Cấu trúc và tương thích

Các trường bắt buộc:

- `schema_version`: chỉ nhận 1; `profile_id` và `profile_revision` xác định profile.
- `board`: model, revision và update-platform ID khai báo, chưa đối chiếu identity đã provision.
- `rs485_ports`, `ethernet_ports`: danh sách port, cho phép rỗng. Không có trường count.
- `wifi`, `bluetooth`, `cellular`, `rtc`, `watchdog`: ít nhất có `present`; khi có mặt phải có chi tiết theo schema.
- `digital_inputs`, `digital_outputs`, `analog_inputs`, `can_ports`: dự trù schema nhưng G0.1 chỉ nhận collection rỗng.
- `resource_limits`: ngân sách cấu hình có giới hạn, không phải kết quả capacity benchmark.

`environment` có thể là `production` hoặc `lab`; thiếu trường này được hiểu là production. Mock RS485 chỉ được khai báo trong môi trường lab rõ ràng. Các trường khác không tự được điền vào inventory bị lỗi.

Field lạ bị reject ở các object. Đổi format hoặc nhận thêm adapter/capability phải cập nhật schema/semantic validator, compatibility và test cùng nhau; không âm thầm bỏ qua. CLI output là projection chẩn đoán, không phải format để ghi ngược thay hardware config.

## Adapter và selector được nhận diện

| Tài nguyên | Contract được validator nhận diện | Kiểm tra |
| --- | --- | --- |
| RS485 Linux | `linux_termios`, direction `kernel_rs485`, `rts_active_high` bắt buộc | Device path tuyệt đối dưới `/dev/`, canonical; không trùng khai báo |
| RS485 mock | `mock_rs485`, direction `mock` | Bắt buộc environment lab; G0.1 chưa tạo backend mock thực thi |
| Ethernet | Một trong `match.name`, `match.mac_address`, `match.of_path` | Chính xác một selector; MAC so sánh không phân biệt hoa/thường; path canonical |
| Wi-Fi/Bluetooth/cellular | `linux_wifi`, `bluez`, `modem_manager` tương ứng | Schema chi tiết, mode Wi-Fi không trùng; chưa kiểm driver/backend có mặt |
| RTC/watchdog | Device path | Canonical, không trùng device đã khai báo; chưa mở device |

Port ID duy nhất giữa danh sách RS485/Ethernet, không dùng vị trí phần tử làm identity. Đảo thứ tự danh sách giữ ID-to-selector binding. Hai path symlink hoặc hai selector khác loại vẫn có thể chỉ cùng tài nguyên OS; chỉ resolver thật mới chứng minh được và phải kiểm trước khi cho chạy.

Role WAN/LAN, IP và serial operating parameters thuộc cấu hình công trình của Manager; schema hardware không nhận role trên Ethernet. Cấu hình lab không được dùng để tự sửa topology của một board thật bị lỗi.

## Giới hạn đầu vào

| Giới hạn | Giá trị G0.1 |
| --- | ---: |
| Dung lượng file | 1 MiB |
| Độ sâu parse callback | 32 |
| Tổng parse events | 16.384 |
| Độ dài key / số key mỗi object | 128 byte / 128 |
| Độ dài string trước khi chạy schema regex | 1.024 byte |
| Diagnostic tối đa | 32 |
| Số phần tử RS485/Ethernet mỗi collection | 64 |
| max_configured_devices | 1–10.000 |
| max_tcp_connections | 1–512 |
| max_pending_control_requests | 1–4.096 |

Đây là trần bảo vệ parser/config, không tuyên bố target đáp ứng 64 bus hoặc 10.000 thiết bị. Device/ID/selector và field khác còn có giới hạn nhỏ hơn trong schema. Không thực hiện I/O thiết bị hoặc cấp worker theo các giá trị trên ở G0.1.

Từ chối JSON trùng key, UTF-8/JSON lỗi, version không hỗ trợ, cấu trúc/giới hạn sai, selector/ID trùng và adapter binding không hợp lệ. Diagnostic schema không chép lại instance value từ error message upstream. Chỉ đọc regular file với số byte giới hạn; directory và FIFO bị reject.

Sau review R1–R2, selector device/device-tree không được có slash cuối; validator không tự normalize. Linux file input pin object bằng O_PATH, kiểm regular type trước readable open rồi đọc cùng object qua descriptor/procfs với identity check và giới hạn byte. Symlink tới regular file được hỗ trợ; thiếu capability/permission trả input_io_error. Validate/hash dùng cùng buffer đã đọc; không cung cấp transactional filesystem snapshot hoặc hard deadline cho storage I/O. Xem [technical file input và review fixes](file-input-and-review-fixes.md); schema v1 và các fixture hợp lệ giữ nguyên.

S3 của [review lần hai](g0.2-second-review.md) reject chính xác match.name `.` và `..` bằng schema; mock catalog/inventory normalization cũng reject hai tên này. Hai CLI mode đều schema_violation/exit 4, không publish registry. Tên có dấu chấm khác như eth.0, .eth, ..eth vẫn hợp lệ. Giữ schema_version 1; lab config cũ dùng hai tên bị cấm cần sửa selector tường minh, không tự đổi sang NIC khác.

## Exit code và kết quả

| Exit | Ý nghĩa |
| ---: | --- |
| 0 | Config hợp lệ theo validation build này |
| 2 | Thiếu/sai CLI arguments |
| 3 | Không đọc được input hoặc không phải regular file |
| 4 | Config không hợp lệ, quá lớn/phức tạp hoặc version không hỗ trợ |
| 5 | Lỗi nội bộ không thể hoàn tất validation |
| 8 | Không ghi/khôi phục stdout thành công |

T1 đưa cả validation/help/version/parser error qua bounded writer; lỗi stdout ưu tiên exit 8 thay cho exit thông thường. Pretty JSON/text và inventory đầy đủ được giữ, payload tối đa 2 MiB; lab có giới hạn dòng riêng. Deadline 250 ms giới hạn chờ pipe/socket, không cam kết deadline cứng cho storage I/O. Xem [stdout contract](runtime-lab-cli.md).

Kết quả bình thường luôn có:

```json
{
  "validation_scope": "configuration_only",
  "resources_verified": false,
  "ready_for_control": false
}
```

Chỉ có `inventory` khi hợp lệ. `port_counts` được suy ra từ inventory trong cùng output, không lưu thêm count trong config. Không được biến kết quả valid thành readiness, boot health hoặc quyền điều khiển thực tế.
