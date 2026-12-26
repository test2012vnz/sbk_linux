# Cấu hình đa board

::: info Sau khi đọc
Bạn sẽ biết khai báo cổng ở đâu, ánh xạ điểm đo ở đâu và cấu hình nào gắn với từng công trình. Điều này giúp thay board hoặc thêm dòng inverter với phạm vi thay đổi rõ ràng.
:::

| Lớp cấu hình | Nội dung | Điểm bắt đầu trong repo |
| --- | --- | --- |
| Hardware | Cổng vật lý và capability, ID cổng ổn định, RS485/Ethernet/DI/DO/AI/CAN thực sự có | `board_profiles/`, `schemas/`, `libs/config/` |
| Device profile | Mapping register, kiểu, scale, đơn vị/dấu, instance và capability của model | `libs/profiles/`, `libs/domain/include/sbk_edge/domain/point_catalog.def` |
| Site | Danh sách thiết bị, quan hệ `device → port/profile`, vai trò WAN/LAN và điểm đấu nối | `configs/`, `apps/manager/polling_owner.cpp` |
| Update platform | Backend, hợp đồng slot/storage và điều kiện tương thích | `libs/update/`, `apps/update-agent/`, `docs/boards/` |

```mermaid
flowchart LR
    H["Hardware: cổng và capability"] --> V["Validate binding"]
    P["Device profile: mapping"] --> V
    S["Site: thiết bị và vai trò"] --> V
    V --> R["Runtime áp dụng topology"]
    U["Update platform: slot và backend"] --> O["Owner cập nhật"]
```

Ví dụ, board mới có thêm RS485 thì thêm cổng đúng ID vào `hardware.json` với capability tương ứng. Manager kiểm binding và tài nguyên thực trước apply. Runtime suy số lượng từ danh sách. Tài nguyên bắt buộc thiếu sẽ làm chức năng phụ thuộc bị chặn. Thay topology đang chạy cần maintenance/restart cùng đường phục hồi. Mock phải được khai báo rõ trong profile test.

## Đọc tiếp

Xem [mạng, quyền và lưu trữ](./security-storage.md) để biết các điều kiện trước khi mở giao diện hoặc ghi dữ liệu.
