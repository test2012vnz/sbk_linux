# sbk-edge-runtime

Sở hữu polling, transport thiết bị, snapshot, tổng hợp site và thực thi điều khiển. Mỗi physical RS485 bus có đúng một owner/context. Mọi lệnh điều khiển đi qua arbitration, kiểm revision và deadline trước dispatch.

CLI có validation `sbk-edge-runtime --validate-hardware --hardware-config FILE` giữ contract G0.1 và development mode `--run-lab --hardware-config FILE [--duration-ms N]` của P2. Lab dùng JSON Lines, startup/stop có kiểm soát và signal bridge; chưa có production daemon/polling hoặc chức năng điều khiển.

Bước 5 có target `sbk::edge::lab_runtime` với public API `include/sbk_edge/runtime/lab_runtime.hpp`, implementation `lab_runtime.cpp`. Engine nạp profile, khởi tạo owner/worker/observer theo inventory, chờ first progress required trước publish và chạy heartbeat/stop/cleanup. P2 đã nối engine vào executable development qua lab_process.cpp, compile guard SBK_EDGE_ENABLE_LAB_CLI và signal/output adapter Linux. Xem [runtime lifecycle](../../docs/development/runtime-lab-engine.md) và [CLI/process contract](../../docs/development/runtime-lab-cli.md).

Xem [hardware config v1](../../docs/development/hardware-config-v1.md) và [build/test](../../docs/development/linux-build.md).

P1 tách phần điều phối sang `sbk::edge::runtime_core`, header `include/sbk_edge/runtime/runtime_core.hpp` và implementation `runtime_core.cpp`; LabRuntime giữ API facade. Core nhận backend preparation/epoch qua interface và không link mock/Linux backend. CMake variant development tạo lab/mock/validation CLI; variant production hiện dừng configure vì thiếu real backend/production bootstrap. Xem [technical core/variant](../../docs/development/runtime-core-variants.md).
