# IPC contracts

Nguồn G0.3.2B gồm `common/v1/header.proto` và `runtime_read/v1/runtime_read.proto`, đã được duyệt/đạt CP1 native. Giữ field number/semantic tương thích, reserve tag/name đã xóa và khóa protoc/runtime cùng build. Không đặt `.pb.h`/`.pb.cc` hoặc binary descriptor generated trong repository.

[Contract IPC read-only](../../docs/architecture/ipc-contract.md), thiết kế 1.3/wire source 1.0 chưa phát hành, chốt identity/clock/deadline, full Snapshot/ViewUnavailable, presence/enum và bounds. [Technical codec](../../docs/development/ipc-codec.md) và [CP1 B](../../docs/releases/g0.3.2b-codec-native.md) ghi API/semantics, golden/tag/descriptor baseline, kết quả và giới hạn. Domain enum map tường minh; missing/unknown không mặc định healthy/success. Legacy host_boot_only vẫn cần local admission, không auto-fallback.

Theo [thiết kế mở rộng service/OTA](../../docs/architecture/service-evolution-ota.md), common header tách oneof từng family; chỉ common/Runtime read đã hiện thực. Hello bootstrap 1.0 có minor ranges, supported/required feature và limits client; reply chọn minimum limits hai phía. Base feed 1.0 có version riêng với RPC. Payload tags 16..63 có closed-set handling; unknown optional metadata ngoài khoảng này được bỏ trong budget. Whole descriptor SHA baseline và bốn golden hex ở `tests/fixtures/ipc/v1/` không tự refresh khi schema thay đổi. B chưa hiện thực socket/session hoặc updater/manifest schema.

[Manager config IPC PL06.5](../../docs/architecture/manager-config-ipc-contract.md) triển khai family `manager_config/v1` với common header, payload tags 32–47 và required family marker. Descriptor Manager được generate riêng và có SHA fixture riêng. [Technical Manager config IPC](../../docs/development/manager-config-ipc.md).

Runtime Read v1.1 thêm tag 24–25 cho query EVN. Feature `telemetry.evn.read` được thương lượng riêng, giữ các tag và golden v1.0 hiện có. Descriptor SHA của Runtime Read bao gồm hai message mới. [Contract truy vấn EVN](../../docs/development/ipc-query-transport.md#đọc-snapshot-telemetry-evn).
