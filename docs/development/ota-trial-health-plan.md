# OTA U1: gate health gắn đúng boot trial

Ngày30/11/2026. Scope tiếp theo theo ủy quyền tự lập kế hoạch/triển khai/kiểm lỗi; bắt đầu source sau khi đóng checkpoint time service. Giữ QEMU256MiB, hai Ethernet WAN/LAN, tunnel và board thật để sau. Đây là bước nền OTA, không gọi mark-good, ghi slot hoặc công bố A/B boot đã pass.

## Mục tiêu

Chuyển health candidate hiện tại thành đầu vào có binding tường minh: job/release digest/slot/boot attempt/boot ID + hardware/config/data generation. Một candidate từ process alive, bộ service cũ hoặc boot cũ không được authorize confirm. Local operation có thể healthy khi WAN offline theo deployment; time_valid là requirement được policy chốt, không bỏ chữ ký/TLS khi time lỗi.

## Phạm vi và cách triển khai

- `libs/update/include/sbk_edge/update/trial_health.hpp` và `src/trial_health.cpp`: core C++20 không I/O, gate nhận expected identity/policy và immutable health observation. Validate closed bounds, deadline/probation dùng monotonic, đối chiếu BOOTTIME offset để hủy window khi suspend/discontinuity. Mỗi observation phải tăng sequence và giữ sampled age gốc, generation/config binding đúng. Fault/stale/mismatch reset stable window; deadline/boot mismatch fail closed. Eligibility chưa là slot confirmation, backend phải revalidate current context trước side effect.
- `libs/update/CMakeLists.txt`, root CMake và `tests/unit/update/trial_health_test.cpp`: target tách biệt, không kéo updater vào Runtime/Connector. Regression boot/job/release/slot/data mismatch, stale/duplicate/out-of-order, clock jump/suspend, health degrade/PID-generation/window reset, deadline equality và overflow. Queue/download/journal/backend install không nằm trong U1; không tạo endpoint rỗng hoặc private key gateway.
- `docs/development/ota-trial-health.md`, architecture service evolution và SESSION: public contract, ownership, hạn chế và evidence. UpdateBackend/RAUC adapter/journal/file-slot lab là bước U2 sau; bootloader target thực là gate riêng.

Không migration config/archive hoặc thay wire IPC trong U1. CP0 incremental build + unit trực tiếp; CP1 kiểm boundary với health fixture và ASan/UBSan vì clock/arithmetic/parser bounds. Không full Debug lặp cho module chưa nối runtime; full integration tại bước adapter U2. Không ghi block device host/board, không dùng signer release trong lab.

Chi tiết triển khai U1: binding config/data biểu diễn bằng digest catalog prepare, chưa có adapter tính digest. Single-owner gate noncopyable, report age/gap và fixed clock baseline, lỗi identity/proof clear window, clock/deadline terminal. CP1 ở U1 kiểm các boundary thuần bằng typed proof và ASan/UBSan; actual supervisor health fixture/IPC adapter được kiểm cùng U2, không tạo bridge giả rồi nhận đã nối service. [Technical](ota-trial-health.md).

RAUC tiếp tục là backend đã chọn; không tự thiết kế lại crypto bundle. Phải verify signed compatible bundle trước admission; app chịu trách nhiệm data migration/health policy và journal binding. [RAUC basics](https://rauc.readthedocs.io/en/latest/basic.html), [RAUC data migration](https://rauc.readthedocs.io/en/latest/advanced.html#application-data-migration). Version/backend pin sẽ chốt khi U2 thực sự dùng dependency, không lấy latest docs làm artifact đã kiểm.

## CP1 U1 đã chạy

`build/evidence/ota-u1-trial-health/`: Debug9/9 (0,13s), ASan/UBSan9/9 (1,06s), halt-on-error. ARM64 Release build riêng sbk_edge_update đạt; chưa chạy library mới trong guest hoặc tích hợp actual supervisor/backend. Không chạy lại full941 cho core mới chưa link Runtime/Connector. Source/API/technical đi cùng; chưa commit/push/CI. Tiếp theo [U2.1 journal](ota-trial-journal-plan.md), sau đó confirmation owner/backend.
