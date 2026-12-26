# Từ điển thuật ngữ

::: info Sau khi đọc
Bạn sẽ hiểu các từ thường gặp trong source, log và biên bản kiểm thử. Mỗi mục chỉ ra nơi có thể đối chiếu trong checkout.
:::

| Thuật ngữ | Ý nghĩa trong dự án | Đối chiếu |
| --- | --- | --- |
| Canonical Point | Định danh đại lượng dùng chung cùng đơn vị, dấu và quy tắc instance. Register thiết bị được profile ánh xạ vào đại lượng này. | `libs/domain/include/sbk_edge/domain/point_catalog.def` |
| Snapshot | Bản giá trị bất biến có định danh nguồn, sequence, tuổi mẫu và quality. | `libs/domain/include/sbk_edge/domain/device_snapshot.hpp` |
| Bus Owner | Thành phần có quyền truy cập transport của bus và phân bổ thời gian giao dịch trên bus. | `libs/commissioning/include/sbk_edge/commissioning/bus_owner_scan_adapter.hpp` |
| Arbitration | Runtime chọn hoặc từ chối yêu cầu điều khiển theo nguồn, quyền, revision, deadline và an toàn. | `libs/control/` và `AGENTS.md` mục 6 |
| Persist-before-ack | Owner ghi bền vững rồi mới xác nhận mức hoàn tất tương ứng. | `docs/development/rl07-ota-job-service.md` |
| Fail-closed | Thiếu bằng chứng, quyền hoặc dữ liệu bắt buộc thì chức năng liên quan dừng ở trạng thái an toàn đã định. | `AGENTS.md` mục 3, 6 và 8 |
| Slot A/B và Boot Trial | Cập nhật slot không hoạt động, boot thử và chỉ xác nhận khi đủ điều kiện health. | `libs/update/` và `docs/boards/sbk-edge-horus/` |
| Receipt và ACK | Receipt mô tả kết quả do owner phát. ACK giao thức xác nhận đúng mức mà giao thức quy định. | `docs/architecture/iec104-northbound.md` và `docs/development/rl07-ota-job-service.md` |
| CP0–CP3 | CP0 kiểm thay đổi nhỏ, CP1 kiểm component, CP2 kiểm tích hợp, CP3 chốt ma trận chất lượng theo phạm vi. | `docs/development/testing-checkpoints.md` |

Ví dụ, gateway có thể nhận ACK từ phía truyền tải trong khi bên nhận chưa xác nhận đã lưu dữ liệu vào kho ứng dụng. Khi bàn giao, ghi rõ mức bằng chứng nào đã có.

## Đọc tiếp

Đọc [quyền sở hữu](../architecture/ownership.md) để biết ai được phép ghi từng loại trạng thái.
