# Gateway SBK Edge Linux

::: tip Sau khi đọc
Bạn sẽ biết gateway đứng ở đâu trong công trình điện mặt trời và vì sao dự án chia việc đọc thiết bị, điều khiển và lưu trữ cho nhiều owner. Bạn cũng sẽ biết ngân sách của Horus R1 và cách phân biệt kết quả kiểm thử với kết quả trên board.
:::

Gateway đọc công tơ, inverter và thiết bị phụ trợ. Nó chuẩn hóa số đo, giữ trạng thái gần nhất và đưa dữ liệu lên giao diện vận hành hoặc hệ thống giám sát. Khi có yêu cầu điều khiển, Runtime kiểm nguồn yêu cầu, dữ liệu đầu vào và điều kiện an toàn trước khi thực thi.

```mermaid
flowchart LR
    A["Công tơ và inverter"] --> B["Transport thiết bị"]
    B --> C["Runtime và điểm đo chuẩn"]
    C --> D["Manager và lịch sử"]
    C --> E["Connector và hệ giám sát"]
    D --> F["Trình duyệt vận hành"]
```

**Ví dụ.** Catalog trong `libs/domain/include/sbk_edge/domain/point_catalog.def` định nghĩa `ac.active_power.total` với đơn vị W. Profile thiết bị ánh xạ dữ liệu hãng vào điểm đó. Người đọc snapshot còn phải xét quality và thời điểm đo.

| Ràng buộc Horus R1 | Cách đọc |
| --- | --- |
| Flash tối đa 256 MB | 256.000.000 byte cho cả `update.img` và toàn bộ bố trí flash, gồm bootloader, các slot và vùng dự phòng theo layout. |
| RAM tối đa 256 MiB | 268.435.456 byte cho hệ thống. Checkpoint tích hợp ghi nhận `MemAvailable` thấp nhất và kết quả kiểm OOM. |
| Nhiều loại board | Lấy cổng và capability từ `hardware.json`. Dùng ID ổn định cho cổng và binding. |

Ca native trên Ubuntu VMware kiểm logic và tích hợp trong môi trường Linux thử. QEMU ARM64 kiểm ảnh, boot và hành vi dưới cấu hình máy ảo. Timing điện, cổng thật, độ bền lưu trữ và HIL cần bằng chứng theo board. Xem `docs/boards/sbk-edge-horus/flash-256mb-budget.md` và `AGENTS.md` mục 3.1.

## Đọc tiếp

Xem [toàn cảnh hệ thống](./system-landscape.md) để xác định tiến trình chịu trách nhiệm cho từng việc.
