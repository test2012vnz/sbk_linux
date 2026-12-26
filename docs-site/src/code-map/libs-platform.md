# Thư viện lõi và adapter platform

::: tip Sau khi đọc
Bạn sẽ tìm được thư viện phù hợp với vấn đề đang xem, từ kiểu dữ liệu đến protocol hay lưu trữ. Mã nghiệp vụ đi qua contract platform khi cần hệ điều hành hoặc phần cứng.
:::

| Thư mục trong `libs/` | Trách nhiệm chính |
| --- | --- |
| `domain`, `profiles`, `analytics` | Điểm chuẩn và snapshot, ánh xạ thiết bị, tính toán/phân tích telemetry. |
| `control`, `commissioning` | Arbitration và điều khiển, quét thiết bị có giới hạn và đề xuất binding. |
| `config`, `storage`, `history` | Schema/validate cấu hình, file store và SQLite history/delivery theo component. |
| `observability`, `time` | Journal và lọc sự kiện/cảnh báo, các contract clock và trạng thái đồng bộ. |
| `ipc`, `transport`, `protocols` | Giao tiếp trong gateway, xử lý kênh truyền và codec/adapter như Modbus, IEC104, MQTT. |
| `security`, `vpn`, `update` | Quy ước bảo mật, VPN và máy trạng thái/job/backend cập nhật. |

`platform/include/` chứa hợp đồng công khai, `platform/linux/` chứa adapter Linux, `platform/mock/` dành cho fixture được khai báo. Ví dụ `DurableFiles` có contract trong `platform/include/sbk_edge/platform/durable_files.hpp`; adapter ghi file Linux nằm ở `platform/linux/src/durable_files.cpp`.

## Đọc tiếp

Xem [giao diện Web](./web-ui.md) để theo một yêu cầu từ trình duyệt tới backend.
