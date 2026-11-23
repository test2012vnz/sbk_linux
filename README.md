# sbk-edge-linux

Gateway năng lượng và bộ điều khiển EMS trên Linux, phát triển từ Aster ESP32 cho nhiều board. Hardware inventory được cấu hình bằng file; mẫu hai Ethernet có vai trò WAN/LAN. Thiết kế gồm northbound Modbus TCP/IEC104, MQTT, VPN IPsec và OTA phục hồi.

Trạng thái hiện tại: đã triển khai G0.1 native Linux với CLI kiểm tra hardware config và inventory đa board. Debug, Release và ASan/UBSan đều qua 46/46 mục CTest. Chưa có daemon polling/control, QEMU/HIL hoặc image production.

- [Kế hoạch phát triển](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md): phạm vi, kiến trúc, công nghệ, backlog, nghiệm thu và đợt G0.1 ở mục 20.
- [Quy tắc phát triển](AGENTS.md): phạm vi công việc và duyệt kế hoạch trước khi chỉnh sửa mã nguồn.
- [Cấu trúc repository](docs/development/repository-layout.md): cây thư mục, module boundary, config/schema và build artifact.
- [Bảo vệ phần mềm và deploy production](docs/architecture/production-security.md): source/binary, quyền truy cập, Secure Boot, mã hóa và bảo vệ khóa.
- [Build/test Linux](docs/development/linux-build.md), [hardware config v1](docs/development/hardware-config-v1.md), [nghiệm thu G0.1](docs/releases/g0.1-native.md) và [nghiệm thu đổi tên](docs/releases/g0.1-rename.md).
- Public include hiện dùng `sbk_edge/<module>/`, namespace `sbk::edge`; xem [nghiệm thu cấu trúc include](docs/releases/include-layout.md).

| Thư mục | Trách nhiệm |
| --- | --- |
| `apps/` | Runtime, Manager, Connector, net-agent, update-agent |
| `libs/` | Domain/config/control, protocol/transport, IPC, storage và thư viện dùng chung |
| `platform/` | Linux và mock adapters, resolver/HardwareRegistry |
| `board_profiles/`, `configs/`, `schemas/` | Inventory/layout board, config mẫu và hợp đồng có version |
| `web_ui/` | Vue/TypeScript |
| `cmake/`, `packaging/` | Build/toolchain và image/deployment |
| `tests/`, `tools/` | Kiểm thử, simulator, lab QEMU và diagnostic |
| `docs/`, `.github/workflows/` | Tài liệu/evidence và CI khi được triển khai |

Phát triển bắt đầu trên Linux host, sau đó QEMU ARM64 và board thật bằng cùng codebase/contract/scenario. SDK/BSP của board được tích hợp ở luồng target. Kết quả host, QEMU và HIL được ghi riêng.

Các README trong thư mục phân biệt trách nhiệm dự kiến và phần đã triển khai; xem báo cáo nghiệm thu để biết phạm vi đã kiểm chứng. [GitHub CI G0.1](https://github.com/test2012vnz/sbk_linux/actions/runs/45102295770) đã pass cả Debug và Release tại commit source `c69af50`; xem [báo cáo chốt mốc](docs/releases/g0.1-github.md).

Build và chạy trong Linux (Ubuntu/WSL2):

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
./build/linux-debug/apps/runtime/sbk-edge-runtime --validate-hardware --hardware-config configs/lab/lab-3rs485-4eth.hardware.json
```

Kết quả valid chỉ xác nhận cấu hình khai báo. Output luôn ghi `resources_verified: false` và `ready_for_control: false`; chương trình G0.1 không mở thiết bị hoặc đổi cấu hình mạng.
