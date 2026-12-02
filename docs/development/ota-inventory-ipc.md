# C4C2 — actual inventory trên Manager IPC

Đã kiểm CP1 theo phạm vi ngày01/12/2026 theo [kế hoạch](ota-inventory-ipc-plan.md).
Gate độ ổn định phục hồi CP2 còn mở sau một lỗi chưa xác định nguyên nhân. Không
là production admission hoặc boot A/B, không thay goal P0/OTA.

## Actual scan và compact summary

FileConfigStore [read-only inventory](ota-config-inventory.md) đọc kiểm mọi control/
binding/generation thật. summarize_config_inventory chiếu metadata thành inventory
hash, counts và sorted tối đa16 contracts. Mỗi contract có observed contiguous
min/max hoặc known absence đã scan. Không suy retained version từ active. Mọi
document schema/version của mọi generation được giữ trong requirements; ID không
representable, schema version không phải canonical integer1..65535, reserved ID
alias hoặc quá budget làm unavailable, không truncate/filter.

Sáu contracts control là binding/generation/operations/store/reset/reset-protocol.
Hai reset contracts có thể known-absent khi chưa reset; store3 bắt buộc completed
reset record/protocol1. Absence khác missing proof và không phải version0/1. Root
fingerprint version1 giữ đúng C4C1 raw file identity; summary không thêm pin hoặc
format persistent. Payload từng generation scratch được thả trước sample publish.

## Worker ownership, budget và lifecycle

OwnerRequest.storage_inventory chỉ dùng cùng inspect_storage; polling/time thêm
argument opt-in defaultfalse. Old capture vẫn metadata-only, không tự đọc disk.
Actual mode đi qua đúng queue/worker/lease/reset/CAS/deadline hiện hữu. Filesystem
I/O không nằm trên socket thread hoặc state/queue lock. Hard storage failure làm
owner bỏ authoritative view/readiness đúng; cancel/deadline không phá store khỏe.

ConfigCatalogSample thêm optional compact summary, dùng chung pool8 credits,
producer sequence và immutable lifetime với old samples; không thêm pool/thread/
connection. Sampled_at giữ observation time của actual scan, inventory giữ began/
original expiry≤500ms. Final lease/stop/reset/deadline/expiry kiểm trước publish.
Adapter giữ begin/sample/expiry, không refresh khi socket poll lại. Caller vẫn
phải maintenance/pin/revalidate trước effect; sample không durable retention pin.

## Capability và wire

Feature `manager.config.storage-inventory.v1`, client offer/server enable default
false và role catalog_reader64. Actual query dùng optional bool tag3 của
GetConfigCatalog58; reply dùng optional inventory tag11 của ConfigCatalog59. Khi
false/absent encoder không phát extension, literal old tags/owner numbers/variant
indices/golden bytes giữ. Server không dispatch query thiếu feature; client kiểm
trước send, server còn kiểm độc lập cho raw peer. Reply có inventory đòi feature
mới, request flag và response presence phải khớp. Managed time feature vẫn cần
cho time owner; raw time không thành managed storage.

Query/reply có cả inventory và owner time-policy phải chọn **cả hai** inventory
và time-policy capabilities. Server kiểm ở trước dispatch và trước send, kể cả
raw peer bỏ qua preflight C++ hoặc handler trả nhầm owner. Role64 vẫn giữ riêng;
feature negotiation không thay quyền. Review bổ sung sửa composite gate từng chỉ
kiểm một capability trên server; client đã kiểm hai nhưng không là boundary đủ.

Inventory wire có raw fingerprint32 bytes, binding/generation counts1..8,
began_mono_ns/valid_until_mono_ns và1..16 format rows (thực tế ít nhất6 controls).
Mỗi row id≤64/present bắt buộc; present yêu cầu min/max1..65535 có thứ tự, absent
cấm cả min/max. Sorted unique IDs, strict unknown/duplicates, nested pre-scan
count/string/whole-frame cap trước protobuf allocation. Catalog envelope vẫn
4096bytes, regular low-memory limits/HWM/session unchanged. Valid combination quá
encoded byte budget trả resource_limit, không partial hoặc âm thầm tăng cap.

Correlation giữ original request deadline/boot/time namespace/producer và owner/
full CAS; inventory began phải sau request sample, expiry còn live và không vượt
original deadline. Clock/suspend guard của transport và updater giữ nguyên.
Descriptor Manager mới `b659e94a0766ee76ab07ad3c6c70a8971ad17252eed7ce097c64b0f3b9b1baf6`,
Runtime descriptor không đổi. Protoc36.2 đã kiểm version từ binary build hiện hữu,
descriptor-only generation trước build. Final collector strip đúng hai field,
hai message và hai synthetic proto3-optional oneofs tái tạo chính xác descriptor
trước đó SHA`b6357057614927a4857f542b989b751f03ff1698e5d4387f34eff73de92f00a5`.
Attempt collector đầu chưa loại synthetic oneofs nên không khớp; sửa evidence
parser, không thay product/schema để ép hash. Literal payload tests cũ vẫn đạt.

## Updater, assessment và tương thích

CatalogRequirements.storage_inventory opt-in. Unified --catalog-config mode bắt
buộc inventory ở primary/polling/time qua cùng bốn remote captures (archive giữ
source hiện hữu), một Client/session/original total window≤500ms. Không query old
metadata rồi mở thêm session để scan lần hai. Captured validity lấy min mọi actual
inventory expiry/archive/startup/journal/backend và original deadline.

Pure source projection vẫn nhận legacy metadata nhưng không gắn complete physical
proof. Collector mới chỉ thành công khi đủ ba actual config summaries. Report
control_and_retained_inventory chỉ nói config control/retained facts đã có;
catalog_complete/persisted_startup_verified/install_authority vẫn false. Diagnostic
in kèm inventory hashes/counts/ranges để harness đối chiếu file roots độc lập,
không payload/secret.

StoredFormat C++ giữ old exact version; thêm observed_range hoặc known_absent,
ba dạng exclusive. Assessment kiểm cả endpoints range (reader ranges contiguous);
absence chỉ bỏ actual-instance version check, vẫn cần contract/reader declaration
và toàn writer floors candidate/current/fallback. Missing contract không được
đánh đồng absence. Observed cap16; signed storage_support v1 vẫn cap8 formats/owner,
source có nhiều contracts hơn vẫn blocked nếu release không khai đủ. C++ consumers
rebuild, không migration/dependency hoặc đổi persisted config format.

## Checkpoint và gate còn mở

Source/test/technical cả nhóm được viết trước build Debug; chỉ rebuild/rerun
affected targets sau lỗi cụ thể. [Final verification](../../build/evidence/ota-c4c2-inventory-ipc/verification.json)
khóa562 inputs SHA`09a8b26471fd3e8d502b26e2687bcca111938497b4beaac0dd29ecbcdfc4ea01`.
**449 unit theo mười nhóm liên quan đạt**: store133/readers31/source13/primary87/
time26 dùng snapshot r1 còn nguyên exercised component code; wire94/client24 dùng
r4 với final composite server gate; polling11/primary-polling bridge11/time bridge19
đã relink final server và chạy lại ở r5. Không phải full current-tree CTest matrix.

Sáu process results từ r2 (trước composite gate) được giữ riêng: time-policy,
manager-catalog, archive-catalog, updater, schema contract, file-store. Composite
gate chỉ đổi inventory+time query/reply branch; final raw-peer tests và gateway
kiểm nhánh mới, không gán nhãn sáu kết quả cũ là run mới. Gateway r5 **101,990s**
đạt với final binaries: độc lập đọc raw store/binding/manifest/reset/operations
hashes và actual ranges của cả ba config stores ở enrolled/process_resumed;
one-client/role/denials7, UID21005/groups[21001]/cap0/NNP, archivefault0/quota=false,
lost ACK86/resume zero confirm dispatch. Sampled native updater PSS12702KiB không
là QEMU256MiB/board reservation hoặc simultaneous peak.

Giữ failure history: r1 unknown-field fixture dùng tag3 nay hợp lệ→đổi unused4/12;
r3 positive raw-peer fixture thử renegotiate immutable session→fresh session.
Composite query/reply gate đã sửa và regression negative/positive đạt. R4 gateway
dừng ở catalog unavailable sau Connector SIGCONT (healthy window8s), **root cause
chưa được chứng minh**. R5 chỉ thêm failure-only health/archive diagnostic, same
application binaries/timeout/assert và pass; không coi thêm log hoặc rerun pass là
sửa publisher/clock. Reliability/recovery investigation vẫn mở cho CP2, không
claim không còn lỗi hoặc nghiệm thu production.

Collector audit source/binary SHA/ELF/C++20/Werror/no-sanitize và descriptor khớp;
jobs/collectors đã terminal, freeze nhả. Không ASan/TSan/Release/ARM/full Debug/
QEMU guest/HIL/CI hoặc signed bundle mới ở nhóm này. Gom CP2 theo
[checkpoint](testing-checkpoints.md), không chạy matrix mỗi component con.

Required protected platform/actual ABI/layout/boot, signed installed current và
fallback/conformance, persisted startup policy, retention/pins/maintenance/prepare/
admission và U3D inactive install/trial/rollback vẫn cần hoàn thiện. Actual config
scan pass không đóng toàn catalog hoặc OTA; direct-kernel QEMU chưa là A/B.
