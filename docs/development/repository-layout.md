# Cấu trúc repository sbk-edge-linux

Ngày lập: 23/11/2026.

Cấu trúc này tổ chức một codebase cho nhiều board Linux, phát triển trên Linux host trước, kiểm thử QEMU rồi tích hợp target. Phân chia theo quyền sở hữu và dependency của phần mềm; số cổng RS485/Ethernet lấy từ config, không tạo nhánh source riêng theo số cổng hoặc model board.

## Trạng thái hiện tại

Đã tạo cây thư mục và README mô tả trách nhiệm, sau đó triển khai G0.1 được người dùng duyệt: CMake/native presets, domain/config, runtime validation CLI, hardware schema/fixture, unit/CLI test và workflow native CI. Ubuntu WSL2 đã chuẩn bị; Debug/Release/ASan qua kiểm thử local. Chưa có Protobuf/IPC implementation, Web, image, QEMU hoặc board HIL. Các thư mục dành cho chức năng tương lai không có nghĩa chức năng đã được triển khai.

Kế hoạch G0.1 ở [kế hoạch tổng, mục 20](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#20-đợt-triển-khai-tiếp-theo-g01). Phạm vi chỉnh sửa mã nguồn/build/schema/test vẫn tuân theo [AGENTS.md](../../AGENTS.md), mục 1.

## Cây thư mục chính

Cây dưới thể hiện khu vực/module chính; README, source file và các thư mục include/src chi tiết được lược bớt để dễ đọc. README tại module/thư mục con giúp trách nhiệm được lưu cùng Git và tồn tại sau clone.

```text
code_linux_v2/
├── AGENTS.md
├── KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md
├── README.md
├── apps/
│   ├── connector/
│   ├── manager/
│   ├── net-agent/
│   ├── runtime/
│   └── update-agent/
├── libs/
│   ├── config/
│   ├── control/
│   ├── domain/
│   ├── ipc/
│   ├── observability/
│   ├── profiles/
│   ├── protocols/
│   │   ├── iec104/
│   │   ├── modbus/
│   │   └── mqtt/
│   ├── security/
│   ├── storage/
│   └── transport/
├── platform/
│   ├── linux/
│   └── mock/
├── board_profiles/
│   └── qemu-arm64/
├── configs/
│   ├── examples/
│   └── lab/
├── schemas/
│   ├── api/
│   └── ipc/
├── web_ui/
├── cmake/
│   └── toolchains/
├── packaging/
│   ├── buildroot/
│   ├── ipsec/
│   ├── network/
│   ├── ota/
│   └── systemd/
├── tests/
│   ├── e2e/
│   ├── fixtures/
│   ├── golden/
│   ├── hil/
│   ├── integration/
│   ├── qemu/
│   ├── scenarios/
│   └── unit/
│       └── config/
├── tools/
│   ├── diagnostics/
│   ├── qemu/
│   └── simulators/
├── docs/
│   ├── architecture/
│   ├── development/
│   ├── operations/
│   ├── protocols/
│   └── releases/
└── .github/
    └── workflows/
```

Tài liệu này nằm tại `docs/development/repository-layout.md`. Root giữ kế hoạch tổng, quy tắc và README hướng dẫn vào dự án.

## Trách nhiệm và quyền sở hữu

| Khu vực | Nội dung | Ranh giới |
| --- | --- | --- |
| `apps/` | Executable, composition root, request handler và lifecycle của từng service | Runtime sở hữu transport/control; Manager sở hữu config/history; Connector sở hữu northbound/outbox; agent sở hữu thao tác đặc quyền |
| `libs/domain/` | Kiểu nghiệp vụ, ID, point/quality, revision và command state | Thuần C++; không phụ thuộc SDK hãng, HTTP, IPC serialization hoặc database |
| `libs/config/` | Kiểu config, loader, structural/semantic validation và diagnostic | Không tự sửa cấu hình OS hoặc lưu một bản config persistent riêng |
| `libs/profiles/`, `libs/control/` | Profile/version/mapping và thuật toán/constraint/arbitration | Không mở bus hoặc bỏ qua quyền/TTL của Runtime |
| `libs/transport/` | Contract bus/giao dịch, scheduler và connection policy | Một physical bus có một owner; OS resource đi qua platform |
| `libs/protocols/` | Adapter libmodbus, lib60870-C, libmosquitto | Giữ contract/profile; lifecycle phiên được service owner điều phối |
| `libs/ipc/` | ZeroMQ/cppzmq, Protobuf boundary, RPC/snapshot/reconnect | Không biến queue thành persistence; không để control domain phụ thuộc thư viện IPC |
| `libs/storage/` | File config atomic commit/recovery; SQLite data transaction, migration, retention/checkpoint | Một writer owner trên mỗi store; không chặn control loop |
| `libs/observability/`, `libs/security/` | Log/metric, redaction, auth/credential primitives dùng chung | Giới hạn tài nguyên và giữ quyền tại service boundary |
| `platform/` | Resolver/HardwareRegistry và adapter Linux/mock, lifecycle/network/update backend | Không rẽ nhánh model board trong domain; mock phải được khai báo rõ |
| `board_profiles/` | Hardware và update-platform config theo inventory/layout | Đối chiếu với identity provision; không chứa private key hoặc credential thật |
| `configs/` | Lab fixture hợp lệ và ví dụ config công trình đã loại secret | Không phải thư mục lưu config thật; file cấu hình vận hành nằm trong persistent store do Manager sở hữu |
| `schemas/` | JSON Schema, IPC Protobuf, API contract và các schema version hóa | Mỗi contract có một nguồn; generated output nằm trong build directory |
| `web_ui/` | Vue/TypeScript và HTTP client của frontend | Sinh danh sách cổng/capability từ API; Node chỉ cần ở môi trường build/test |
| `cmake/` | Build modules, dependency pins và target toolchain files | Native build không phụ thuộc SDK target; không hard-code đường dẫn máy |
| `packaging/` | Buildroot, service units, network/IPsec/RAUC templates | Tách template khỏi site config, credential và release signing keys |
| `tests/` | Unit, golden, integration, scenario, QEMU, HIL và Web end-to-end | Tách evidence host/CI/QEMU/board, không suy diễn mức nghiệm thu |
| `tools/` | Simulator peers, QEMU helper và diagnostic | Dùng contract production; chỉ thao tác artifact/mục tiêu được chỉ định |
| `docs/` | Đặc tả, hướng dẫn phát triển/vận hành và release evidence | Đề xuất, đã triển khai và đã nghiệm thu phải được ghi khác nhau |

## Quy ước module C++

Khi bắt đầu triển khai module đã được duyệt, dùng cấu trúc:

```text
libs/<module>/
├── README.md
├── CMakeLists.txt
├── include/
│   └── sbk_edge/
│       └── <module>/      # public headers .hpp
└── src/                  # implementation .cpp và private headers
```

Đây là quy ước module. `domain` và `config` đã áp dụng phần cần thiết trong G0.1; `domain` là INTERFACE target vì hiện chỉ có type/header. Target nội bộ dùng tên `sbk_edge_<module>`, alias `sbk::edge::<module>`; khai báo PUBLIC/PRIVATE dependency tường minh. Public include dùng dạng `sbk_edge/<module>/<header>.hpp`.

Các module protocol dùng namespace/include tương ứng dưới `sbk_edge/protocols/<protocol>/`. Shared platform contract dự kiến tại `platform/include/sbk_edge/platform/`; implementation Linux/mock nằm trong backend tương ứng. Không thêm abstraction hoặc adapter chỉ để lấp đầy cây thư mục; chỉ tạo khi có contract và nhu cầu thực tế.

Entrypoint nằm trong `apps/<service>/`, binary dự kiến có prefix `sbk-edge-`. Test tập trung trong `tests/unit/<module>/`, không tạo bản cùng test/fixture ở nhiều nơi.

## Hướng dependency

- `domain` là nền tảng thuần C++. Config/profile/control dùng domain types và interface được khai báo.
- JSON/Protobuf/HTTP/database types được chuyển đổi tại boundary; không đi vào control/domain.
- Linux APIs và SDK target nằm sau platform adapter hoặc HAL được khai báo. Core không tự dò model board để chọn thuật toán.
- App/service composition root nối các module và giữ owner của resource/context. Không gọi trực tiếp implementation nội bộ của một service từ service khác; dùng IPC/contract.
- Dùng dependency manifest/pin/hash và recipe packaging cho thư viện upstream. Không copy nguồn của cùng dependency vào nhiều service.

## Phân tách config và hợp đồng

| Loại | Vị trí nguồn dự kiến | Ghi chú |
| --- | --- | --- |
| Hardware profile phát hành | `board_profiles/<profile-id>/hardware.json` | Inventory, port ID, selector, required/optional và capability |
| Update platform | `board_profiles/<profile-id>/update-platform.json` | Backend/layout/slot compatible; updater sử dụng |
| Profile test nhiều số cổng | `configs/lab/` | Nguồn fixture hợp lệ; một lần chạy chọn một file, không merge ngầm |
| Config công trình mẫu | `configs/examples/` | Role WAN/LAN, serial binding và network policy minh họa; config thật thuộc Manager |
| Device/northbound profiles | Package version hóa theo thiết kế profile | Khác hardware inventory; code loader ở `libs/profiles/`, golden ở `tests/golden/` |
| Hardware JSON Schema v1 | `schemas/hardware.schema.json` | Kết hợp semantic validator; không nhận schema/adapter chưa hỗ trợ rồi báo ready |
| IPC | `schemas/ipc/*.proto` | Tag/version/semantic tương thích, protoc/runtime khóa cùng build |
| HTTP API | `schemas/api/` | Request/response, role, revision, job và command state |
| Fixture lỗi/biên | `tests/fixtures/` | Dùng riêng cho testcase, không đưa vào config mặc định |

Hardware config không tự tạo driver hoặc tài nguyên OS. Chế độ validation phải phân biệt config hợp lệ và resolve phần cứng thật thành công. Mẫu hai Ethernet dùng một WAN và một LAN qua site binding.

## Build và dữ liệu sinh ra

Các file `CMakeLists.txt`, `CMakePresets.json`, `cmake/Dependencies.cmake`, `dependencies.lock.json`, `.gitignore`, `tests/CMakeLists.txt` và `.github/workflows/native.yml` đã tạo trong G0.1 được duyệt. Xem [build/test Linux](linux-build.md) và [evidence](../releases/g0.1-native.md) để phân biệt local pass với CI hosted chưa chạy.

Build out-of-source. Binary, generated schema/Protobuf/API code, dependency cache, `node_modules`, Web `dist`, disk image và OTA bundle không đặt cùng source đã quản lý. `.gitignore` đã có cho build/cache/artifact/private runtime data. Key/credential thật, runtime database, log và dữ liệu công trình không đưa vào Git.

Phiên bản toolchain/dependency, source revision, target/profile và kết quả test được ghi trong manifest/evidence thực tế. `docs/releases/` lưu báo cáo/tham chiếu; artifact lớn được lưu ngoài repository.

## Thứ tự lấp đầy cấu trúc

1. G0.1: Linux host, build/native CI, domain/config loader, hardware schema/fixture và unit test.
2. Resolver/HardwareRegistry/lifecycle và ZeroMQ/Protobuf theo gate reconnect/deadline.
3. Config owner file JSON/revision/atomic commit/recovery, Drogon API và snapshot consumer; SQLite history/event/audit/outbox theo workload riêng.
4. Simulator qua protocol production, polling, control và UI; northbound theo contract đã chốt.
5. QEMU/network/IPsec/OTA backend và các gate boot/HIL tương ứng. Đặc tả UpdateBackend/maintenance bắt đầu sớm trong G0/G1.
