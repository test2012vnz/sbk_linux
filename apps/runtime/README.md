# sbk-edge-runtime

Foreground `sbk-edge-runtime-service` nhận deployment file, lấy desired/confirmed polling từ Manager IPC, đổi version bằng process/epoch mới và phục hồi last-good khi apply lỗi. [Contract và giới hạn lab/production](../../docs/development/manager-runtime-polling.md).

Composition development có mode `serve-256mib-polling` để Runtime sở hữu các pool RTU/TCP, giải mã profile và dựng snapshot cho Connector qua ZeroMQ. Cấu hình polling v1 lấy danh sách transport và thiết bị từ file. [Ownership, lifecycle, cấu hình và kiểm thử](../../docs/development/runtime-device-polling.md).

Sở hữu polling, transport thiết bị, snapshot, tổng hợp site và thực thi điều khiển. Mỗi physical RS485 bus có đúng một owner/context. Mọi lệnh điều khiển đi qua arbitration, kiểm revision và deadline trước dispatch.

CLI có validation `sbk-edge-runtime --validate-hardware --hardware-config FILE` và development mode `--run-lab --hardware-config FILE [--duration-ms N]`. Cả hai nhận `--profile-256-mib` để áp giới hạn hai cổng Ethernet vật lý. Lab dùng JSON Lines, startup/stop có kiểm soát và signal bridge. [Hardware config](../../docs/development/hardware-config-v1.md#profile-phần-cứng-256-mib).

Bước 5 có target `sbk::edge::lab_runtime` với public API `include/sbk_edge/runtime/lab_runtime.hpp`, implementation `lab_runtime.cpp`. Engine nạp profile, khởi tạo owner/worker/observer theo inventory, chờ first progress required trước publish và chạy heartbeat/stop/cleanup. P2 đã nối engine vào executable development qua lab_process.cpp, compile guard SBK_EDGE_ENABLE_LAB_CLI và signal/output adapter Linux. Xem [runtime lifecycle](../../docs/development/runtime-lab-engine.md) và [CLI/process contract](../../docs/development/runtime-lab-cli.md).

Xem [hardware config v1](../../docs/development/hardware-config-v1.md) và [build/test](../../docs/development/linux-build.md).

P1 tách phần điều phối sang `sbk::edge::runtime_core`, header `include/sbk_edge/runtime/runtime_core.hpp` và implementation `runtime_core.cpp`; LabRuntime giữ API facade. Core nhận backend preparation/epoch qua interface và không link mock/Linux backend. CMake variant development tạo lab/mock/validation CLI; variant production hiện dừng configure vì thiếu real backend/production bootstrap. Xem [technical core/variant](../../docs/development/runtime-core-variants.md).
