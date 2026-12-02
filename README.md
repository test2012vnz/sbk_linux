# sbk-edge-linux

Gateway năng lượng và bộ điều khiển EMS trên Linux, phát triển từ Aster ESP32 cho nhiều board. Hardware inventory được cấu hình bằng file; mẫu hai Ethernet có vai trò WAN/LAN. Thiết kế gồm northbound Modbus TCP/IEC104, MQTT, VPN IPsec và OTA phục hồi.

Trạng thái hiện tại: G0.2/P2 cùng review R1–R4, S1–S4 và T1–T8 đã hoàn thành native, gồm validation, runtime lab, duration và SIGINT/SIGTERM. Debug, Release và ASan/UBSan qua 280/280 mục CTest; TSan qua 159/159 test concurrency. JSON Lines lab luôn báo simulated=true, resources_verified=false và ready_for_control=false. Production configure vẫn bị chặn vì chưa có real I/O backend/bootstrap; chưa có QEMU/HIL hoặc image production.

- [Kế hoạch phát triển](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md): phạm vi, kiến trúc, công nghệ, backlog, nghiệm thu và đợt G0.1 ở mục 20.
- [Quy tắc phát triển](AGENTS.md): phạm vi công việc và duyệt kế hoạch trước khi chỉnh sửa mã nguồn.
- [Session bàn giao](SESSION.md), [checkpoint kiểm thử](docs/development/testing-checkpoints.md) và [kế hoạch G0.3 IPC](docs/development/g0.3-ipc-plan.md): bước đã làm, quy trình test theo mốc và phạm vi tiếp theo.
- [Cấu trúc repository](docs/development/repository-layout.md): cây thư mục, module boundary, config/schema và build artifact.
- [Bảo vệ phần mềm và deploy production](docs/architecture/production-security.md): source/binary, quyền truy cập, Secure Boot, mã hóa và bảo vệ khóa.
- [RuntimeCore và build variant](docs/development/runtime-core-variants.md), [nghiệm thu P1](docs/releases/p1-runtime-core-native.md): core không link backend cụ thể, facade lab giữ API và kiểm gate production.
- [CLI runtime lab P2](docs/development/runtime-lab-cli.md) và [nghiệm thu P2](docs/releases/p2-runtime-cli-native.md): JSONL, duration/signals, exit code, output I/O và sửa shutdown race đã duyệt bổ sung.
- [Review R1–R4](docs/development/g0.2-precommit-review.md), [technical fixes](docs/development/file-input-and-review-fixes.md) và [nghiệm thu đợt R1–R4](docs/releases/g0.2-review-native.md): sửa input FIFO race, canonical selector, hash error và giảm copy/allocation.
- [Review lần hai S1–S4](docs/development/g0.2-second-review.md) và [nghiệm thu native mới](docs/releases/g0.2-second-review-native.md): giữ ưu tiên runtime fault khi output/stop chồng nhau, chặn tên interface sai và giảm chi phí poll/collect.
- [Nghiệm thu T1–T8](docs/releases/g0.2-third-review-native.md): stdout mọi mode, đúng nguyên nhân startup/resolution, heartbeat budget, status allocation, mapping và sanitizer CI; [chốt Git/CI bee60bf](docs/releases/g0.2-review3-github.md) đã pass bốn job.
- [Kế hoạch tách lab/mock và build production](docs/development/production-build-plan.md): P1–P2 đã xong native; backend thật, cross-build, đóng gói và phát hành ở các bước sau.
- [Contract tài nguyên phần cứng](docs/architecture/resource-registry-contract.md), [backend mock](docs/development/mock-resource-backend.md), [registry](docs/development/hardware-registry.md) và [runtime lifecycle](docs/development/runtime-lab-engine.md): xem [nghiệm thu bước 5](docs/releases/g0.2-step5-native.md) cho phạm vi native hiện tại.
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

Các README trong thư mục phân biệt trách nhiệm dự kiến và phần đã triển khai; xem báo cáo nghiệm thu để biết phạm vi đã kiểm chứng. [GitHub CI mới](https://github.com/test2012vnz/sbk_linux/actions/runs/45175546186) đã pass Debug/Release/ASan 280/280 mỗi job và TSan 159/159 tại commit source `bee60bf`; xem [báo cáo chốt checkpoint](docs/releases/g0.2-review3-github.md). [Mốc R1–R4](docs/releases/g0.2-github.md) và [G0.1](docs/releases/g0.1-github.md) giữ kết quả lịch sử.

Build và chạy trong Linux (Ubuntu/WSL2):

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
./build/linux-debug/apps/runtime/sbk-edge-runtime --validate-hardware --hardware-config configs/lab/lab-3rs485-4eth.hardware.json
./build/linux-debug/apps/runtime/sbk-edge-runtime --run-lab --hardware-config configs/lab/lab-3rs485-4eth.hardware.json --duration-ms 1000
```

Kết quả validation valid chỉ xác nhận cấu hình khai báo. Run-lab chạy adapter mô phỏng, không mở field device hoặc đổi mạng. Cả hai mode đều giữ resources_verified=false và ready_for_control=false.

OTA development: [installed catalog technical](docs/development/ota-installed-catalog.md)
và [checkpoint native C4D5](docs/development/ota-installed-catalog-checkpoint.md)
đã kiểm signed current/candidate/fallback, running files/startup và actual storage
reader floors. Target/boot/install authority còn thiếu, chưa là production OTA
hoặc QEMU256MiB/board pass. Mốc CI lịch sử ở trên không nghiệm thu worktree mới.
