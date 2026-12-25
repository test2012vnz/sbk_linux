# Khóa cấu hình nguồn cho OTA

Triển khai native theo [plan](ota-config-source-maintenance-plan.md), bổ sung
[activation gate](config-branch-activation.md). Chưa bật production COW mode.

## Ownership và persistence

ConfigOwner serial worker sở hữu hold/release trong ConfigBranchRegistry.
Registry format1 encoding/golden giữ nguyên. Native hold nâng registry lên2,
thêm một record maintenance gồm prepare operation/job, canonical plan SHA256,
source branch/full ConfigVersion, ChangeContext và reset epoch/generation.
Release có operation/ChangeContext riêng; giữ cùng actor/source, trace riêng.
Không lưu raw config hoặc credential trong record này.

New hold dùng expected registry revision, không chỉ expected config version.
Exact active retry dùng lại revision ban đầu và context ban đầu. Một hold active
chặn hold/prepare khác, và reset toàn registry. Hold không tạo job hoặc copy
target; prepare cùng plan/context mới tạo job. Release exact retry idempotent;
hold đã release không tự hồi sinh. Khi hold mới thay receipt cũ, revision fence
chặn original request cũ tới muộn; đây không phải history journal vô hạn.
Format2 không downgrade sau release/reset. Registry CAS/temporary replace,
directory sync và main-file readback trước successful publication. Lỗi quanh
replace là indeterminate, không promote orphan temp thành active record.

## Native Owner API và lifecycle

OwnerAction hold_branch_source/release_branch_source/query_branch_maintenance
chỉ ở in-process API. Hold/release nhận borrowed plan được copy bounded khi
submit; hold có branch_registry_revision khác0. Release operation khác prepare
operation; expected là actual active Owner version (có thể là child version).
Kết quả có immutable-by-value maintenance record, registry revision, worker
producer/sample và final admission lease; các giá trị này không tự cấp quyền.

Trusted BranchPreparationLease phải opt in source_maintenance_allowed hoặc
source_release_allowed, mặc định false. Reader floor2/Root job authority phải
được provider chứng minh; không có permissive production implementation.
Query chỉ trả context cho actor/source sở hữu hoặc auditor được cấp quyền.

Source hold chặn save/provision/upgrade/confirm/reconcile/recover_network,
factory reset/start_apply và take_apply. Snapshot/version/bundle và actual
storage inventory vẫn đọc được. Hold bị từ chối khi apply đang in flight;
completed outbound queue được clear, không dùng hold để hủy apply đã dispatch.
Runtime quiescence toàn hệ thống vẫn thuộc Root maintenance provider.

Timeout/revoke/stop không release. Restart nạp actual main registry; source
expected version lệch chuyển recovery. Khi commit uncertain, Owner giữ fence
đến khi query/retry/restart nạp và sync actual registry. Release đã commit nhưng
lost reply được nhận lại bằng operation/context cũ, không ghi release mới.
Registry không đọc được cũng hủy outbound apply còn trong queue, đánh dấu
apply đang chạy failed/cancelled; không báo đã hủy effect mà participant đã lấy.

Hold của A chỉ khóa store A. B boot hợp lệ vẫn save/restart bình thường. Trusted
Root có thể release A từ B bằng registry-only operation; không mở A data store.
Global reset còn bị registry hold chặn dù active Owner là B. Đây chưa là global
retained-branch reset/GC implementation.

### Release source hold sau health của slot đích

Root trial W dùng policy `sbk.edge.rauc-config-branch-writer` version 1
với `scope.operation = release_source`. Lệnh có operation ID và trace ID
riêng. Registry scope giữ actor, canonical plan, reset lineage, revision
đang quan sát và version đang chạy của branch đích. Signed trust ở phase
này trỏ `current` về slot đích và `fallback` về slot nguồn còn giữ.

Root lấy global journal lock và đo toàn bộ hai image trước khi báo readiness
để Manager bắt đầu bootstrap. Khi Manager đã nhả khóa metadata, Root mở
lại đúng ledger và session Profile3. Release cần metadata đã commit và
install/activation readback đã bind với đúng job, generation, bundle và
slot. Last-good phải cùng boot mới và slot đích đang chạy, cùng install
intent, activation intent và đúng NOR sector có marker trial/health.
Bằng chứng health trước reboot, proof từ slot fallback, candidate ghi dở
và fallback pending đều bị chặn.

Root phát proof riêng giữ binding của ba đối tượng đang mở gồm metadata
reservation, Profile3 session và native boot. Broker xác minh proof trước
khi cấp writer lease. Root đọc lại journal và NOR ngay trước khi gửi lệnh
release cho Manager. Manager vẫn kiểm CAS theo active version và registry
fence. Mode hold, prepare và recover giữ phạm vi đã có. Release qua lệnh
Root native này chỉ áp dụng cho target đã confirm. Đường này giữ nguyên
format registry và wire protocol.

Root đọc lại maintenance trước khi gửi lệnh. Nếu Manager đã lưu release
cùng operation/trace và scope, Root trả observation đã commit. Registry
khác lineage vẫn bị chặn. [Supervisor sau reboot](ota-supervisor-process.md#supervisor-cow-sau-reboot)
gọi cổng này sau khi health của slot đích xác nhận và các tiến trình phase
health đã dừng.

### Release source hold sau rollback về slot nguồn

Root trial W `--release-config-fallback` nhận policy
`sbk.edge.rauc-config-fallback-release` version 1. Các trường cấu hình có
cùng cấu trúc với policy release cho slot đích. `installed_trust` trỏ
`current` về slot nguồn và `fallback` về ảnh của slot đích cũ. Scope
`release_source` pin `active_branch_id` và toàn bộ `active_version` của
source trong canonical fork plan. Supervisor thêm `broker` và `confirmation`
gồm `boot`, `generation`, `operation` từ health owner vừa dừng.

Root kiểm signed pair, metadata commit, journal Profile3 và hai image dưới
owner lock. Last-good phải của chính boot fallback vừa xác nhận. Health
operation và generation phải khớp handoff. NOR phải còn ở trạng thái đã
confirm slot nguồn và slot đích đã hết lượt. Bằng chứng fallback dựa trên
trial đã hết lượt hoặc fallback observation đã bind với last-good của slot
đích. Root giữ cùng descriptor journal và kiểm lại proof ngay trước khi gửi
IPC. Broker chỉ chấp nhận proof tương ứng với slot và branch trong lease.

Manager dùng lại operation release, kiểm active version, registry revision
và reset lineage trước khi ghi terminal vào registry. Dữ liệu của branch
đích được bảo toàn. Nếu dùng cả hai policy cho một job, dùng chung ID
và trace của lần release để lần chạy sau đọc được exact release đã lưu.
Nếu ID, actor, trace hoặc active version thay đổi, kết quả cũ không được
coi là release của scope mới. Khi đã boot lại về slot nguồn, Root có thể
đọc trạng thái `source_verified` trước lệnh release đầu tiên.
Lượt đọc đó phải khớp plan, actor, branch, version và reset lineage. Nếu
chưa có receipt, Root tiếp tục gửi lệnh qua writer lease đã cấp theo bằng
chứng boot fallback. Chỉ trả kết quả đã commit khi Manager đọc lại receipt
khớp operation và trace. Xem
[Supervisor fallback](ota-supervisor-process.md#supervisor-cow-sau-rollback-về-slot-nguồn).

### Đối chiếu registry Manager trước rollover

`--inspect-config-retention` nhận `manager_startup` tùy chọn. Đó là đường dẫn
đến cấu hình `run-config-cow` Root đã provision cho deployment hiện tại. Root
pin cấu hình, đối chiếu cùng context/selection root và dùng `registry_root`
cùng UID dịch vụ đã khai báo. Trong maintenance, Root lấy `owner.lock` hiện
có bằng exclusive nonblocking lock. Khi Manager còn giữ khóa, trạng thái
`manager_registry_busy` yêu cầu giữ nguyên hàng rào thu hồi.

Root đọc `registry.json` bằng codec hiện hành và giữ khóa tới cuối lần đo.
Nó đối chiếu owner, inode, tên và SHA-256 của nội dung trước khi trả kết quả.
Registry ID, reset epoch/generation và branch phải khớp selection của slot
đang boot đã xác minh. Báo cáo vẫn giữ dấu vết fence khi phát hiện lineage
lệch. Source hold đang active ràng buộc job, plan và metadata reservation.
Reset barrier giữ lý do theo branch và epoch. File staging ghi dở tạo thêm
blocker khi tính khả năng rollover. Luồng này đọc evidence đã có trong
registry, giữ format Manager và không cấp quyền thu hồi inode.

## Kiểm chứng và giới hạn

CP1 ngày04/12/2026 đạt **197/197 native**: registry24/Owner149/publisher14/
bootstrap10. Rerun UID65534 **51/51** (registry24/Owner branch27), là repeated
executions, không cộng vào distinct cases. Source19 SHA/cache/artifact/XML/log
và nonroot tại `build/evidence/config-source-maintenance/attempt2/`; source
không đổi trong lúc đo. Initial build180,451s, final incremental41,040s;
Owner suite50,752s. Native disk guard floor3,75GiB/growth64MiB không dừng,
không thay image/QEMU6GiB gate. Không full matrix hoặc ASan/TSan/ARM trong CP1.

Regression
bao gồm format1 golden, format2 closed keys/reset fence, CAS/principal/plan,
write/replace/sync faults trước/sau hold và release, revoke sau replace,
restart/read-only/inventory/save/apply/reset, B save và A fallback/release.
Native integration giữ actual source hold trong lúc activation gate query qua
ZeroMQ và publish Root metadata; authority phần Root vẫn explicit Lab lease.
Chưa ARM/QEMU hoặc actual privileged Root job lease/broker, reader-first,
whole-job physical reservation và pending activation-intent recovery. Standalone
registry persistence không được công bố là đủ dung lượng cho toàn OTA.
