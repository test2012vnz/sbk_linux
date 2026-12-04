# Manager prepare và registry COW

Source theo [kế hoạch](ota-config-cow-manager-plan.md). CP1 native đã đạt ngày
03/12/2026, ghi bàn giao04/12:183 test trực tiếp và110 kết quả reuse được phân
tách cuối tài liệu. Ở mốc đó chưa có IPC, updater, protected selection hoặc QEMU
của COW; IPC native đã nối ở checkpoint tiếp theo bên dưới.

Sau mốc CP1 này, [branch IPC stage2](config-branch-ipc.md#stage2--worker-bridge)
đã nối adapter vào worker, đạt CP1 riêng143/143. Result actual branch có producer,
sample worker, store_outcome và final in-process admission lease cho boundary
reply; không serialize lease hoặc biến nó thành install authority. Updater/
protected selection/production floor vẫn mở; kết quả CP1 lịch sử không tự là
evidence của IPC mới.

## Format và ownership

`sbk.config.branch-registry` v1 là JSON closed mặc định ở private root riêng, ngoài store
config cũ. Root chỉ owner.lock/registry.json và tối đa8temporary owner-minted.
Record tối đa256KiB, depth16/event32768, tối đa4job; duplicate/unknown/type/
version/BOM/NUL bị reject. Golden initial record có trong
`tests/fixtures/storage/config-branch-registry-v1.json`. Canonical encode sort
job theo operation và target version theo binding ID; revision/reset generation
là chuỗi decimal uint64, không float/leading-zero/overflow.

Native [source maintenance](config-source-maintenance.md) bổ sung closed v2
chỉ khi trusted hold được duyệt, với new-hold registry revision CAS và durable
release receipt. v1 golden byte encoding không đổi, v2 không downgrade sau
release/reset. Old reader không đọc v2; production reader-first/provider còn
mở. Latest maintenance CP1 rerun registry24/Owner149/publisher14/bootstrap10
đạt, không đổi nghĩa các checkpoint lịch sử bên dưới.

Registry pin identity/epoch riêng và source branch/version anchor do composition
cấp. Job giữ full canonical plan/context/reset epoch+generation và optional
prepared receipt. Receipt chỉ được ghi từ actual import: plan SHA, inventory
SHA thực, target versions, reserved bytes và bounded limits/capacity. Nó không
là source lease, signature, reader-floor proof hoặc quyền install/select.
Receipt có bool `recovered` bắt buộc trong development v1; provenance recovery
được ghi từ actual existing-file reservation, không phục hồi lease cũ qua reboot.

Receipt lưu plan SHA riêng. Query còn so manifest operation/request/context với
canonical plan hash và actor/trace thực: đổi plan/job/release và cập nhật riêng
receipt SHA không thể tái gán actual branch của operation cũ. Chỉ kiểm receipt
và inventory fingerprint mà bỏ binding này là không đủ.

`ConfigBranchRegistry` là serial owner của durable root; `ConfigBranchPrepare`
giữ registry và factory mapping BranchId→private root. Factory là dependency
composition, không có path trong request. Current worker source branch phải
đúng branch ID đã cấp; registry ID từ disk phải khớp composition. Source store
namespace/graph được kiểm trước begin; target IDs không được dùng lại. Default
composition không cấp `OwnerOptions.branches`, nên đường mới không tự bật.

## Worker, quyền và RAM

OwnerAction thêm prepare_branch/query_branch/reconcile_branches, chưa expose
qua wire cũ. Submit chỉ mượn plan trong call; accepted job giữ copy bounded16KiB
và trừ vào payload budget512KiB/mutation queue4/completion16 hiện có. Prepare
và query có max window2phút; action cũ vẫn admission5s/apply30s. Worker không
làm I/O trong state mutex. Stop/reset request/lease được kiểm xuyên scan/copy/
registry writes, không tự gia hạn source observation500ms thành lease.

`BranchPreparationLease` là interface trusted in-memory: valid, registry writer
floor và permits(plan). Không có implementation production hoặc caller boolean
để bật writer trong batch này. Test dùng explicit Lab proof; actual retained
ELF/image/reset/maintenance evidence còn phải nối ở updater/reader rollout.
Ordinary write/read authority không đủ prepare. Query kiểm actor/audit trước
khi mở target và authorize lại trước trả actual proof.

Result aliases có **8credit riêng**: client giữ `OwnerResult.branch` thì credit
còn giữ dù operation handle đã hủy; hết credit trả BUSY trước target I/O. Alias
giữ immutable job/snapshot cùng lifetime độc lập owner, destructor chỉ trả credit,
không gọi worker đã dừng. Plan/queue/registry/results có giới hạn; chưa đo peak
RAM256MiB cho các additions này.

## Durability và phục hồi

Begin ghi preparing trước create/copy target. Atomic publication dùng fresh
nonce temporary, full file write+sync, replace và root sync. Lỗi từ replace trở
đi trả indeterminate, bỏ cached view; open phải đọc record thật và sync root.
Temporary không được promote tự động. Metadata ENOSPC/close/sync không trả
prepared; complete target có thể còn trên disk nhưng vẫn unselected.

Sau physical import/readback mới persist prepared receipt. Duplicate completed
operation kiểm actual target thay vì chỉ dùng receipt cached. Restart query
dùng `inspect_prepared_branch` read-only có deadline: strict store2/empty ledger/
namespace/snapshot/inventory và receipt versions/hash. Không gọi open/reconcile
để chữa target. Data bị đổi thì proof fail. An unresolved preparing job không
copy/replay lại vào partial root. Explicit `recover_branch` cho complete target
đã nối qua cùng worker/lease theo [technical recovery](config-branch-recovery.md);
partial copy/cleanup còn mở. Không báo preparing là completed hoặc tự tạo
operation mới. Existing factory không tạo lại missing root/owner.lock.

Registry atomic metadata hiện xử lý ENOSPC fail closed; coordinated preallocation
cho receipt/selection cùng toàn job chưa có. Recovery byte-floor của physical
copy không được gọi là reservation cho registry root khác. Phải giải quyết tại
đợt install/selection tích hợp trước chốt full reservation gate.

## Factory reset

Khi opted-in, trước source purge phải persist barrier pin operation/expected/
actor/trace/branch. Nó chặn prepare, làm mọi job ineligible và giữ readiness
maintenance. Chỉ actual verified backend reset completed đúng context/expected/
target mới tiến reset epoch và monotonic reset generation. Dùng lại một mã
epoch không hồi sinh job cũ vì generation khác; audit không bị xóa.

Nếu source reset hoàn tất nhưng lease hết hoặc registry ack lỗi, source factory
data đã được giữ nhưng owner còn maintenance. Reconcile_branches với grant mới
kiểm actual completed reset rồi ack; ordinary reconcile không được xóa fence.
Restart đọc registry, không trả ready khi barrier/source namespace không hợp lệ.
Đây mới xử lý source và các **prepared/unselected** jobs. Toàn bộ retained/
selected branch purge, protected startup enforcing barrier và GC còn mở; không
gọi native barrier này là reset end-to-end qua slot đã nghiệm thu.

## Checkpoint của batch

Incremental nhóm registry/owner/storage/model một lượt rồi test nhóm bị ảnh
hưởng; reuse platform23 không đổi. Regression native filesystem: prepare/query
restart, metadata uncertainty/temporary, permissions/lease/stop, quotas/snapshot
lifetime, target tamper, reset barrier/generation và legacy owner. Sau đó mới
đóng nhóm concurrency bằng TSan subset ở CP2 của luồng worker/IPC/selection.
Không chạy full matrix/ARM cho từng file; không nhận R9 artifact cũ là code này.

Guard6GiB của cohort lớn đã chặn lần gọi đầu trước compile vì C còn4,66GiB.
Native-only batch không tạo image/QEMU: sau retire staging R9, cho512MiB growth
budget và giữ margin4GiB, đo mỗi2s; vượt budget sẽ dừng đúng process group của
build/test. Đây không phải nới điều kiện chạy QEMU hoặc báo Windows đã reclaim
allocation ext4. Disk facts/log tại evidence cùng checkpoint.

## CP1 đã đạt

Initial build92,979s đạt; registry14/14, Owner95/96. Một ca mới gọi helper view
trong thời điểm reset cố ý khóa view, gây fixture failure; đã chờ qua observable
peer purge/factory version thay vì yêu cầu authoritative view khi đang reset.
Rà kèm phát hiện thiếu binding giữa stored plan và target manifest; đã thêm
plan SHA vào receipt và read-only verify operation/request/context trên actual
target. Coherent plan swap regression đã đạt.

Attempt1 incremental85,778s, registry **14/14**, Manager COW **10/10**,
storage **146/146**, model **13/13**: **183 trực tiếp**. Dùng lại87 legacy Owner
đã đạt trong lượt đầu và23 platform không đổi; không gọi293 là full suite mới.
Source hashes tại mốc CP1 khớp checkpoint. Evidence/log/XML/cache/SHA tại
`build/evidence/config-branch/manager-cp1/` và `attempt1/checkpoint.json`.
Disk guard không dừng build/test; C cuối4.985.708.544B, không có image/QEMU mới.

Đã kiểm actual filesystem: prepare→durable receipt→restart/query, uncertain
publication không lặp copy, stop/revoke giữa copy, target tamper/plan swap,
permission trước target I/O, result credits8, pending reset và ack bằng fresh
lease; barrier/counter qua restart và dùng lại epoch không hồi sinh job cũ.
No production writer-floor implementation, no IPC/boot/QEMU mới; partial
preparing root chưa có reconcile an toàn, coordinated receipt reservation,
selected/retained branch reset/GC còn mở. Chưa commit/push/CI mới.
