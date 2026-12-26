# Điểm vào của các tiến trình

::: info Sau khi đọc
Bạn sẽ biết mở file nào để theo một tiến trình từ lúc khởi động. Bảng dùng đúng tên target trong CMake, kèm điều kiện cần kiểm trước khi build.
:::

| Vùng | Entry point ví dụ | Target CMake và vai trò |
| --- | --- | --- |
| `apps/manager/` | `production_config_main.cpp` | `sbk-edge-manager-config` khi `SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION` bật. Composition cấu hình persistent và IPC. |
| `apps/manager/web/` | `https_main.cpp` | `sbk-edge-manager-web` cho nhánh HTTPS development. `sbk-edge-horus-web` cho nhánh Horus PL10 staging tương ứng. |
| `apps/runtime/` | `main.cpp` cùng `lab_process.cpp` hoặc `production_main.cpp` | `sbk-edge-runtime` ở development và `sbk-edge-runtime-production` cho composition production tương ứng. Kiểm thêm `managed_main.cpp` của `sbk-edge-runtime-service` ở root CMake. |
| `apps/connector/` | `main.cpp` | `sbk-edge-connector` khi điều kiện IEC104 archive của root CMake thỏa mãn. `SBK_EDGE_ENABLE_MQTT_DELIVERY` chọn phần delivery MQTT. |
| `apps/net-agent/` | `production_main.cpp` | `sbk-edge-net-agent` khi `SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION` bật. `SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION` chọn phần áp dụng WAN. |
| `apps/update-agent/` | `lab_main.cpp`, `catalog_main.cpp`, `ota_transfer_main.cpp`, `horus_root_main.cpp` | `sbk-edge-update-lab`, `sbk-edge-ota-transfer` và tùy chọn Horus `sbk-edge-horus-root` là các executable khác nhau theo composition. |

Ví dụ khi tra đường đọc cấu hình, theo `apps/manager/CMakeLists.txt` từ target Manager tới alias `sbk::edge::config_owner`, rồi mở `apps/manager/config_owner.cpp`. Khi tìm Web, đổi sang CMake của `apps/manager/web/` và kiểm tùy chọn `SBK_EDGE_ENABLE_MANAGER_WEB`.

## Đọc tiếp

Xem [thư viện và platform](./libs-platform.md) để biết cách tìm phần logic hoặc adapter mà entrypoint gọi.
