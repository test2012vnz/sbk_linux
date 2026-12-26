# Vòng đời cập nhật A/B

::: info Sau khi đọc
Bạn sẽ biết job OTA được lưu ở lớp nào, khi nào Runtime cấp cửa sổ maintenance và vì sao xác nhận boot thử phụ thuộc receipt từ backend. Web, MQTT và Cloud dùng chung mô hình job theo roadmap. Khả năng nhận lệnh thực tế tùy adapter và profile đã được kiểm.
:::

```mermaid
flowchart TD
    A["Yêu cầu cập nhật đã được kiểm quyền"] --> B["OtaJobService lưu trạng thái job"]
    B --> C["SeqpacketMaintenanceClient"]
    C -->|"Được phép và có ACK Runtime"| D["OtaUpdateCoordinator"]
    C -->|"Chưa đủ bằng chứng"| E["Hoãn hoặc từ chối"]
    D --> F["UpdateBackend và slot đích"]
    F --> G["Boot trial"]
    G --> H["ConfirmationOwner kiểm health và receipt"]
    H --> I["Confirmed"]
    H --> J["Rollback hoặc cần đối soát"]
```

| Chặng | Điểm đọc source |
| --- | --- |
| RL07, lưu và điều phối job | `libs/update/include/sbk_edge/update/job_service.hpp`, `apps/update-agent/ota_update_coordinator.cpp` |
| Maintenance | `apps/update-agent/runtime_maintenance_client.cpp` dùng kênh Unix `SOCK_SEQPACKET` cho contract này. Phía Runtime xem `apps/runtime/ota_maintenance.cpp`. |
| RL02, boot thử và điều kiện confirm | `libs/update/include/sbk_edge/update/confirmation_owner.hpp` và `libs/update/include/sbk_edge/update/backend.hpp`. |

Ví dụ, `trigger_maintenance` ghi trạng thái chờ, nhận hold từ Runtime rồi chỉ cho sang `installing` khi có ACK phù hợp và trạng thái mới đã được lưu. Khi boot thử, `OtaUpdateCoordinator` kiểm binding với job và kết quả từ `ConfirmationOwner`. Trạng thái `confirmed` cần receipt thực từ backend. Nếu backend và job chưa khớp, theo đường đối soát được mô tả trong contract.

Xem `docs/development/rl07-ota-job-service.md`, `docs/boards/sbk-edge-horus/` và `docs/releases/` để phân biệt fixture, QEMU, target backend và board/HIL. Kiểm điều kiện image, layout, hash, chữ ký và board trước khi chọn bằng chứng OTA của lần chạy.

## Đọc tiếp

Sang [hướng dẫn build và test](../guides/getting-started.md) để chọn bài kiểm đầu tiên.
