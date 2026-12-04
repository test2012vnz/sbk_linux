# Root metadata publication cho COW

Theo [kế hoạch](ota-config-cow-root-publication-plan.md). Đợt này triển khai codec
chung và publisher, chưa nối producer/provider vào actual NOR activation hoặc
privileged Manager foreground. Metadata complete không phải activation grant.

[Root metadata jobs](root-metadata-jobs.md) bổ sung constructor3roots, durable
reserve_job và consumption/recovery đúng inode, CP1 platform51/publisher33 +
ASan/UID riêng. Constructor2roots và checkpoint cũ bên dưới giữ legacy contract.
Job mode không tự fallback khi thiếu reservation; global native owner/journal/
whole-job lease và foreground vẫn chưa nối.

## Codec và ownership

Storage cung cấp `ConfigInstallContext`/`ConfigInstalledSlot`, parse/encode chung
cho native Manager issuer và updater publisher. Giữ nguyên JSON v1
`sbk.update.committed-install-context`, ≤16KiB/8slot/canonical string uint64,
closed keys/types/duplicates/depth. Encoder sort slot, parser giữ input order;
parsed content không xác thực Root/boot/install. `RootInstalledSlot` của native
issuer là alias; không cần migration file. Core Owner không link Linux verifier.

`sbk::edge::config_branch_publication` thuộc update-agent, nhận hai private
DurableFiles roots đã provision/lock theo context→selection. Không dùng path từ
request, không tạo anchors hoặc repair record missing. Root composition dùng
strict Linux opener và UID0; native issuer chỉ tin actual Root-owned pinned
context. Publisher là owner-only API, không có RPC JSON write endpoint.

Request pin source slot, expected context/selection revision và full target row
gồm actual install generation/op/job/release, branch/initial ConfigVersion/reset
epoch/gen/prepared operation/plan SHA. Root caller phải lấy dữ liệu từ actual
journal/Manager query/readers, không lấy caller claim làm proof. Install operation
khác prepare operation. Target khác source và namespace retained khác; generation
mới phải lớn hơn retained mappings. Publish chỉ thêm/thay target row, giữ tất cả
source/fallback rows. Request retry giữ nguyên counters/operation đã chọn.

## Reservation và durability

Namespace mỗi root đóng: owner.lock, main JSON và tối đa8 nonce temp. Kiểm root
identity khác nhau, ownership/type qua platform adapter, payload ≤16KiB. Không
GC/promote temp ngầm lúc inspect. Trước đổi file active, reserve **actual temp
inodes/extents của cả hai root**, free floor mặc định64KiB mỗi filesystem; shared
filesystem tính allocation thứ nhất trước allocation thứ hai. Không fallback
write_new khi allocation unsupported/ENOSPC. Hai encoded metadata ≤32KiB, không
copy config payload hoặc retained history vào RAM.

Sau cả hai reservation mới append/finish-sync, sync directory, đọc lại exact
staged bytes và CAS actual old raw. Replace context→sync→recheck→replace selection→
sync→exact readback. FileOperation deadline/stop/admission kiểm xuyên các boundary.
Lỗi từ trước replace syscall trả commit_indeterminate; không báo complete. Failed
reserve/write có thể để lại unselected temp đã cấp phát; giới hạn8 và recovery
quản lý riêng, không xóa file lạ hoặc chạy payload lại để dọn chỗ.

Đây là coordinated reservation **của hai Root metadata files**. Registry/Manager
job metadata, bundle/image và recovery reserve của toàn OTA job chưa được tích
hợp; không dùng result để bỏ qua whole-job gate hoặc actual reader floor.

## Retry và trạng thái

Inspect đọc actual files mỗi lần; coherent maps trả loaded/complete, lệch maps
trả maintenance/incomplete cùng immutable snapshots cho chẩn đoán. Cả hai đều
không cấp boot quyền. Request-specific publish chấp nhận base revisions hoặc
exact target operation tại next revisions. Context-only prefix có thể resume;
selection-ahead, mixed operation hoặc counter khác phải conflict.

Recovery tìm bounded existing nonce temp có exact desired bytes, confirm actual
allocation/sync qua `confirm_existing_files`, không append lại payload. Context
đã publish hoặc complete idempotent files cũng được confirm allocation/sync và
raw recheck. Full completion trả loaded; completion mới trả saved; phase complete
chỉ mô tả metadata và `resumed_context_only` ghi rõ prefix recovery.

Root caller vẫn phải giữ target disabled, revalidate actual branch/reset/reader/
journal/window và durable activation intent trước NOR effect. Publisher/provider
ở callback trước effect, privileged entry, reader rollout, retained reset/GC và
QEMU COW còn mở; không nhận native fault tests là NOR power-cut acceptance.

## Kiểm thử

Native publisher tests dùng actual roots/preallocation, two-root ordering, CAS,
idempotence, rename-before/after uncertainty, cancellation, context-only recovery
không recopy, free floor/unsupported/quota/missing factory state, staging tamper.
Manager startup scenario nối Root publisher→selected B→save/restart→fallback A;
bootstrap regression dùng codec chung và actual Root pinned files. Kết quả ghi
SESSION/evidence; chưa ARM/QEMU/sanitizer/new CI cho batch này.

CP1 ngày04/12/2026:71/71 native (publisher14, bootstrap10, branch Owner40,
selection7). Rename fault4 variants, append/finish8 variants và directory sync4
variants nằm trong test cases, không cộng thành distinct test count riêng.
Rerun24 execution UID65534 đạt; metadata-owner nonroot pass không biến thành
trusted Root provenance, native issuer vẫn từ chối nonroot. Initial test compile
SCOPED_TRACE trùng dòng đã sửa; intermediate69 pass giữ evidence riêng. Final
incremental8,132s, tests1,368s/0,070s/10,516s/0,232s. Source17 SHA/cache/ELF/XML/
log/nonroot tại `build/evidence/config-branch/root-publication-cp1/attempt2/`.
Native guard floor3,75GiB/growth64MiB không dừng, C cuối4.235.739.136B. Chưa
actual NOR provider/gate/foreground, whole-job reserve, ARM/QEMU/sanitizer/new
CI/Git; không nhận checkpoint này là chốt RL09.

Đợt [activation coordinator](config-branch-activation.md) bổ sung read-back raw
sau sync trong load và `inspect(..., RootMetadataRead::read_only)` cho final
equality check. Default reconcile vẫn sync directories; read_only không xác nhận
durability và không được dùng để tự cấp permit từ metadata. Gate chỉ observe
read-only sau successful durable publish đã pin snapshots, tránh fsync lại trong
short proof window. Publisher14 được chạy lại ở activation checkpoint riêng.
