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
