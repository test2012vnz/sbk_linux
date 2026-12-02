# IPC contracts

Nguồn G0.3.2B gồm `common/v1/header.proto` và `runtime_read/v1/runtime_read.proto`, đã được duyệt/đạt CP1 native. Giữ field number/semantic tương thích, reserve tag/name đã xóa và khóa protoc/runtime cùng build. Không đặt `.pb.h`/`.pb.cc` hoặc binary descriptor generated trong repository.

[Contract IPC read-only](../../docs/architecture/ipc-contract.md), thiết kế 1.3/wire source 1.0 chưa phát hành, chốt identity/clock/deadline, full Snapshot/ViewUnavailable, presence/enum và bounds. [Technical codec](../../docs/development/ipc-codec.md) và [CP1 B](../../docs/releases/g0.3.2b-codec-native.md) ghi API/semantics, golden/tag/descriptor baseline, kết quả và giới hạn. Domain enum map tường minh; missing/unknown không mặc định healthy/success. Legacy host_boot_only vẫn cần local admission, không auto-fallback.

Theo [thiết kế mở rộng service/OTA](../../docs/architecture/service-evolution-ota.md), common header tách oneof từng family; chỉ common/Runtime read đã hiện thực. Hello bootstrap 1.0 có minor ranges, supported/required feature và limits client; reply chọn minimum limits hai phía. Base feed 1.0 có version riêng với RPC. Payload tags 16..63 có closed-set handling; unknown optional metadata ngoài khoảng này được bỏ trong budget. Whole descriptor SHA baseline và bốn golden hex ở `tests/fixtures/ipc/v1/` không tự refresh khi schema thay đổi. B chưa hiện thực socket/session hoặc updater/manifest schema.

[Manager config IPC PL06.5](../../docs/architecture/manager-config-ipc-contract.md) triển khai family `manager_config/v1` với common header, payload tags 32–47 và required family marker. Descriptor Manager được generate riêng và có SHA fixture riêng. [Technical Manager config IPC](../../docs/development/manager-config-ipc.md).

Runtime Read v1.1 thêm tag 24–25 cho query EVN. Feature `telemetry.evn.read` được thương lượng riêng, giữ các tag và golden v1.0 hiện có. Descriptor SHA của Runtime Read bao gồm hai message mới. [Contract truy vấn EVN](../../docs/development/ipc-query-transport.md#đọc-snapshot-telemetry-evn).

Manager U3C2C2A thêm tag58/59 cho `GetConfigCatalog`/`ConfigCatalog`, feature `manager.config.catalog.read.v1`, role riêng và opt-in mặc định tắt. [Contract metadata OTA](../../docs/development/ota-config-catalog-ipc.md) quy định strict presence/unknown/limits và original worker progress; chưa là catalog đầy đủ hoặc install authority. Baseline descriptor Manager thay đổi có review, Runtime descriptor/golden cũ giữ nguyên.

Archive catalog C3B2 thêm tags60/61 cho nested query/reply, feature `manager.archive.catalog.v1`, publisher128/reader64 và cap2KiB. [Contract](../../docs/development/ota-archive-catalog-ipc.md) giữ original sample/validity, explicit legacy và không cấp quyền OTA. Golden literal pin created/adopted/legacy/ACK. Descriptor baseline được cập nhật sau audit: bỏ đúng sáu message/enum ArchiveOrigin và hai Envelope field mới cho lại SHA cũ98fb2719…; toàn bộ field/type/enum cũ giữ nguyên byte. Baseline mới1a0bf909677756a768b211365ed7180e463b5fcfeb328a8eebdf0975ccd51c44. Runtime descriptor/golden không đổi. [C3B3](../../docs/development/ota-archive-catalog-ipc.md#c3b3-executable-và-typed-reader) bật executable opt-in qua cùng Client time/Manager binding/updater required-archive; không đổi schema/wire của C3B2.

Time-policy C3B4 T3A append CatalogOwner.TIME_POLICY_CONFIG3, reuse tags58/59,
feature riêng/role64/cap4096. [Contract](../../docs/development/ota-time-policy-catalog-ipc.md)
ghi strict inventory/formats/negotiation; chưa nối active owner/reader. Byte-preserving
audit strip duy nhất enum value3 cho lại descriptor1a0bf909…; baseline mới
b6357057614927a4857f542b989b751f03ff1698e5d4387f34eff73de92f00a5.
Runtime descriptor và literal golden cũ giữ nguyên; không regenerate baseline ngoài audit.

C4C2 bổ sung feature-gated actual storage inventory: optional bool field3 của
GetConfigCatalog và optional summary field11 của ConfigCatalog, hai message
ConfigStorageInventory/ConfigStorageFormat. [Contract](../../docs/development/ota-inventory-ipc.md)
quy định strict ranges/known absence/correlation/budget4096 và composite time gate.
Manager descriptor mới b659e94a0766ee76ab07ad3c6c70a8971ad17252eed7ce097c64b0f3b9b1baf6;
strip đúng hai field/hai message cùng synthetic optional oneofs trả lại SHA
b6357057… ở mốc trước. Runtime descriptor và literal old payload tests giữ nguyên.
