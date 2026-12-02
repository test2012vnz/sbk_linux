# C4C1 — đọc kiểm inventory cấu hình từ disk

Đã chốt CP1 Debug ngày01/12/2026 theo [kế hoạch](ota-config-inventory-plan.md).
API này là contributor cho OTA; C4C2 đã có [owner/IPC handoff](ota-inventory-ipc.md),
chưa qua production admission hoặc chứng minh complete catalog/installed software/
physical pins/boot A/B. CP1 trong tài liệu này thuộc snapshot C4C1.

## API, ownership và dữ liệu

`FileConfigStore::inspect_storage(expected, operation)` trả `ConfigInventoryResult`;
consumer include `<sbk_edge/storage/storage_inventory.hpp>`. Dùng đúng serial owner
và DurableFiles/root lock hiện hữu. Expected là full active ConfigVersion; mismatch
trả conflict trước I/O. Chỉ ready và không pending reset được đọc. Không initialize,
open/reconcile, verify_current, GC, sync, rewrite hoặc đổi revision trong inspect.

Inventory sở hữu metadata của store/operations/reset, mọi binding và **mọi**
generation đang có, gồm active/confirmed/pin và generation không còn tham chiếu.
Mỗi generation có format thực, manifest raw SHA, hardware/content hash và danh
sách document name/schema/version. Binding có format1 đã decode strict, raw SHA
và full refs; store/operations/reset có schema ID/actual version/raw SHA riêng.
Store3 thêm reset_protocol1 đã kiểm từ control. Không trả document bytes/audit
actor/trace hoặc raw control body. Config vẫn được lưu bằng file hiện hữu.

`inventory_sha256` hash canonical metadata fingerprint version1 gồm store/epoch/
selected binding, raw store/operations/reset hashes và sorted binding/manifest
hashes. Đây là fingerprint quan sát, không record format mới, chữ ký, stable
branch lineage hoặc durable pin. Raw file identity dùng SHA của đúng bytes vừa
đọc; whitespace có thể đổi fingerprint mà typed config/revision không đổi.

## Kiểm integrity và giới hạn

Root closed set phải có empty owner.lock, store/operations, bindings/generations/
staging; reset-state tùy trạng thái. Unknown/unsafe/missing gây unavailable/fence;
known atomic temps hoặc staging chưa rỗng yêu cầu explicit maintenance/recovery,
không bị inspect xóa/promote. Reset codec/linkage phải khớp owner cache; pending
reset trả maintenance và không thử mở thêm store. Journal decode thuần phải khớp
entries owner; không publish journal cache khi inspect.

Lock là reserved path, không dùng read(owner.lock): DurableFiles cố ý chặn API
dữ liệu với tên này. check_root xác minh pinned lock identity; directory metadata
trước/sau phải là file private size0. Không nới path policy để đọc lock.

Mọi binding được decode/kiểm full references; cùng generation không được gắn hai
revision/manifest khác nhau. Mọi referenced generation phải tồn tại. Snapshot
loader hiện hữu kiểm exact raw manifest hash, shape/version/identity, payload
size/hash/canonical JSON/content digest và directory closed set. Journal identities
và current cached snapshot được kiểm chéo; không dùng cache thay read thực. Bản
không còn ref cũng phải hợp lệ, không được bỏ khỏi inventory chỉ vì có thể GC.

Generic store giữ trần hiện hữu8 bindings/8 generations/8 documents mỗi generation;
giới hạn configured nhỏ hơn vẫn được áp dụng, Manager deployment cap4 không tăng.
Chỉ một generation scratch có payload tại một thời điểm, result chỉ giữ metadata.
Không nhân payload theo số bản giữ. Operations1 có thể tồn tại trong store2/3 và
retained manifest1 có thể tồn tại khi active2: report phản ánh actual versions,
không suy từ writer version hoặc chỉ kiểm active.

Trước return, re-read hashes của mọi file và re-list các directory đã quan sát,
check root lại để phát hiện thay đổi trong capture. Đây là quan sát dưới single
owner/lock trong trusted storage, không atomic filesystem transaction hoặc chống
root attacker/ABA. Effect sau này vẫn phải maintenance/pin và revalidate lifetime/
CAS; successful read không cấp permission install.

## Lifetime và lỗi

Deadline steady-clock là min original operation.deadline và began+500ms. Kiểm
cancel/admission/deadline giữa I/O và trước return, không renew sau đọc. Callback
cuối gây stop cũng không được publish. Caller OTA phải kiểm outer boot cùng
MONOTONIC/BOOTTIME/suspend policy; storage API không tự tạo boottime proof và
không hứa ngắt kernel I/O đang treo. Result ghi began/sample/valid_until riêng.

Conflict/cancel/maintenance hoặc allocation failure không fence store khỏe;
integrity/unsafe/unsupported/I/O fault chuyển ready sang recovery_required, không
trả partial inventory. cached current có thể vẫn tồn tại để diagnostics nhưng
retention view không authoritative khi state không ready; owner phải tôn trọng
state. Inspect không tự phục hồi hoặc migration sau lỗi.

## Tương thích, checkpoint và phần còn mở

API C++ additive; consumer build lại. Refactor decode binding/journal thuần dùng
lại cùng checks trong open/reconcile; load_snapshot thêm internal raw manifest
view để inventory không đọc/copy lại manifest trước validation. Persisted bytes,
dependency/proto/descriptor/role/limits không đổi. Updater cùng đợt bỏ parse startup
inventory ở mode file-only và reuse validated context khi unified parse thành
công; legacy/error vẫn dùng service_context, không đổi health/output contract.

Viết source/tests/technical cả nhóm trước incremental Debug build. Lượt đầu build
86,223s đạt, file-store128 cases có15 lỗi mới cùng fail sớm vì read reserved lock;
giữ logs/snapshot, sửa inspector dùng root/list metadata và thêm nonempty-lock
regression, không nới adapter. Rebuild affected targets14,690s đạt. [Final verification](../../build/evidence/ota-c4c1-config-inventory/verification.json)
khóa561 inputs SHA`3642ab88afcae9058276811b1f280451e4fcccbc72eed2c44458c017abb9c415`:
**129 file-store/reset/inventory cases (28 inventory) và12 source cases** đạt.
Ba process tests đạt: file-store1,286s (5 Python cases), updater10,063s (9 Python
cases), gateway100,920s. Collector kiểm source trước/sau, binary SHA/ELF, C++20/
Werror/no-sanitize và hai IPC descriptors giữ nguyên. Mọi job/collector terminal.

Gateway xác minh regression codec/storage và tối ưu parse trên binary mới với
existing five-owner capture, UID21005/groups[21001]/cap0/NNP, shared one-client,
permission denials7, archive fault0/quota=false và lost ACK86/resume zero dispatch.
Inventory API mới chỉ được gọi trực tiếp trong storage fixtures, **chưa được
Manager/IPC dispatch**; gateway không chứng minh whole physical inventory handoff.
Sampled updater native PSS11553KiB, không RAM reservation/QEMU256MiB/board proof.
Không ASan/TSan/full Debug/Release/ARM/QEMU guest/HIL/CI mới ở nhóm này; gom CP2
sau owner/wire integration theo [checkpoint](testing-checkpoints.md).

C4C2 đã triển khai [feature-gated owner/IPC handoff](ota-inventory-ipc.md) với
sample/credits/deadline và cap4096, không đổi API persistent của C4C1. Các kết quả
CP1 phía trên chỉ thuộc snapshot C4C1; kết quả source nối IPC được ghi riêng.
Typed projection phải giữ mọi actual format/version của cả kho.
Một contract có thể có nhiều version đồng thời hoặc đã kiểm là chưa có instance
(ví dụ reset-state chưa từng tạo); không dùng single active version hoặc giả1
thay cho hai trạng thái này. Reader assessment phải phân biệt observed ranges,
known absence và missing proof, đồng thời vẫn kiểm toàn writer floors ba phía.
Required policy, persisted startup, protected target/signed installed current và
fallback, retention/read floors/pins/maintenance/prepare và U3D vẫn còn mở.
