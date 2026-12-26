# Telemetry, điều khiển và lịch sử

::: tip Sau khi đọc
Bạn sẽ theo một số đo từ bus RS485 đến snapshot, SQLite hoặc SCADA. Sơ đồ cũng cho thấy yêu cầu điều khiển đi qua Runtime và có các bước xác nhận riêng.
:::

```mermaid
flowchart LR
    A["Thiết bị qua RS485"] --> B["Bus owner và polling Runtime"]
    B --> C["DeviceSnapshot với PointId, thời gian và quality"]
    C --> D["HistoryIngest của Manager"]
    D --> E["History SQLite WAL"]
    C --> F["Connector: IEC104 hoặc MQTT theo cấu hình"]
    F --> G["Master hoặc server"]
    H["Control intent đã kiểm nguồn"] --> I["Arbitration của Runtime"]
    C --> I
    I --> B
```

1. `apps/runtime/device_polling.cpp` tổ chức đọc theo binding. Một nguồn dữ liệu được ánh xạ thành `PointId` cùng instance và quality theo `device_snapshot.hpp` trong `libs/domain/include/sbk_edge/domain/`.
2. Runtime dùng trạng thái quan sát khi xét intent. Giữ riêng các mốc nhận lệnh, dispatch, readback và ảnh hưởng quan sát được. Tra `libs/control/` và quy tắc điều khiển trong `AGENTS.md` mục 6.
3. Với `SBK_EDGE_ENABLE_HISTORY_STORAGE=ON` và deployment có `history_socket`, `sbk-edge-runtime-service` chuyển snapshot cho `HistoryIngest` trong `apps/manager/history_ingest.cpp`. Kho SQLite WAL trong `libs/history/src/history_store.cpp` quản lý aggregate phút, khoảng thiếu và retention. Giá trị mất quality để trống trong lịch sử.
4. Connector có archive/replay IEC104 và worker delivery MQTT theo cấu hình CMake/runtime. Xem `apps/connector/main.cpp` và `apps/connector/mqtt_delivery.cpp`. Xác nhận và retry phụ thuộc từng giao thức và đích.

**Ví dụ.** Khi inverter mất kết nối, snapshot thể hiện quality lỗi. Cửa sổ history thể hiện dữ liệu thiếu theo coverage. Khi đọc lại lượng điện đã phát từ counter, kiểm riêng reset và gián đoạn. Muốn đối chiếu cách giữ dữ liệu khi restart và trên Horus, xem `docs/development/op01-history-cp2.md` và `docs/development/op01-history-acceptance.md` theo môi trường và phạm vi được ghi trong báo cáo.

## Đọc tiếp

Xem [luồng HTTPS và API](./web-auth-api.md) để biết Web đọc trạng thái và kiểm quyền ở đâu.
