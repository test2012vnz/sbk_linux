# Dò thiết bị và xác nhận binding

::: tip Sau khi đọc
Bạn sẽ biết cách kết quả quét đi từ bus owner tới đề xuất binding và báo cáo commissioning. Dò thấy thiết bị là một bước trước khi kiểm dữ liệu, chốt cấu hình và cho phép điều khiển.
:::

```mermaid
flowchart LR
    W["Web API: status, bindings, report"] --> E["CommissioningEngine"]
    S["Tác vụ quét trong composition được cấu hình"] --> B["BoundedScanner"]
    B --> A["BusOwnerScanAdapter"]
    A --> O["RegisterBusOwner"]
    O --> P["Kênh RTU hoặc TCP được cấp"]
    O --> R["Kết quả thăm dò"]
    R --> E
    E --> Q["Preflight và báo cáo"]
```

| Thành phần | Vai trò |
| --- | --- |
| `CommissioningEngine` | Validate inventory/binding, theo dõi preflight rồi xuất báo cáo theo contract. Nguồn `libs/commissioning/src/commissioning_engine.cpp`. |
| `BoundedScanner` | Kiểm đối tượng quét, giới hạn số target, tốc độ, timeout, tổng thời gian và hủy. Nguồn `libs/commissioning/src/bounded_scanner.cpp`. |
| `BusOwnerScanAdapter` | Chuyển probe sang `RegisterBusOwner`, qua contract trong `libs/commissioning/include/sbk_edge/commissioning/bus_owner_scan_adapter.hpp`. |

Router Web v1 công bố `/api/v1/commissioning/status`, `/bindings` và `/report` dưới cùng tiền tố. `BoundedScanner` là API của thư viện trong luồng composition kiểm thử. Muốn biết thao tác quét nào đã được expose ở một deployment, đối chiếu route đang đăng ký và adapter runtime tại đó.

**Ví dụ.** Kiểm hai binding trùng `bus_id + unit_id` để thấy validation từ chối trước probe. Ca host dùng PTY trong `tests/unit/commissioning/bus_owner_pty_scan_test.cpp`. PTY xác minh đường adapter và fixture. Điện học RS485, timing trên bus thật và tương thích model thuộc bài kiểm board/HIL. Xem `docs/development/op06-mx01-commissioning.md`.

## Đọc tiếp

Xem [vòng đời OTA](./ota-lifecycle.md) để theo quá trình từ yêu cầu cập nhật đến boot trial.
