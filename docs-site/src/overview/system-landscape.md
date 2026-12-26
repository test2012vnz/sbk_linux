# Toàn cảnh hệ thống

::: tip Sau khi đọc
Bạn sẽ nhận ra năm vai trò dịch vụ trong `apps/` và vị trí của giao diện `web_ui/`. Dùng bảng này để tìm owner trước khi theo một lỗi qua các tiến trình.
:::

```mermaid
flowchart LR
    B["Trình duyệt với web_ui"] -->|HTTPS| M["Manager"]
    D["Thiết bị trường"] -->|RS485 hoặc TCP| R["Runtime"]
    M -->|"Cấu hình qua IPC"| R
    R -->|"Snapshot"| M
    R -->|"Snapshot"| C["Connector"]
    C -->|"Giao thức northbound"| S["Server và SCADA"]
    N["net-agent"] -->|"Policy mạng"| L["Interface WAN và LAN"]
    U["update-agent"] -->|"Maintenance"| R
    U -->|"Backend cập nhật"| O["Slot hệ thống"]
```

| Vai trò | Quyền sở hữu | Kênh hoặc nguồn dữ liệu |
| --- | --- | --- |
| Manager | Cấu hình persistent, điều phối apply, Web và các composition history/quan sát | HTTPS cho Web. Cấu hình và dữ liệu Runtime qua các IPC được cấu hình. |
| Runtime | Transport, polling và thực thi điều khiển | Bus RS485 hoặc TCP theo binding. Cung cấp snapshot có revision và quality. |
| Connector | Giao thức northbound, archive và delivery theo giao thức | Đọc dữ liệu Runtime. Điểm vào build và adapter phụ thuộc profile, ví dụ IEC104 và MQTT/TLS. |
| net-agent | Chính sách mạng và áp dụng ở Linux | Tiến trình production nhận cấu hình đã chốt và thao tác qua adapter mạng. |
| update-agent | Điều phối job và dùng backend cập nhật | IPC maintenance với Runtime và hợp đồng install/boot/confirm của backend. |
| web_ui | Trình bày dữ liệu và gửi yêu cầu của người dùng | Vue chạy trong trình duyệt, gọi API được Manager phục vụ. |

Sơ đồ biểu diễn vai trò. Các binary cụ thể phụ thuộc tùy chọn CMake và cách đóng gói từng profile. Ví dụ `apps/connector/CMakeLists.txt` chọn `main.cpp` cho `sbk-edge-connector`, và bật nguồn delivery khi cấu hình MQTT. [Bản đồ entrypoint](../code-map/apps.md)

## Đọc tiếp

Dùng [từ điển thuật ngữ](./glossary.md) làm bảng tra khi đọc tiếp kiến trúc.
