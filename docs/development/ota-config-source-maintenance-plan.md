# RL09 — khóa cấu hình nguồn qua restart

Ngày04/12/2026. Thực hiện trong phạm vi P0/OTA đã được người dùng ủy quyền tự
lập kế hoạch, tự triển khai và kiểm thử. RL09 vẫn mở, không tự commit/push.

## Mục tiêu và phạm vi

Manager là owner duy nhất của cấu hình. Giữ nguyên nguồn đã chọn trong lúc
prepare/activate OTA: đọc được snapshot, chặn save/apply/reset cho tới explicit
release có quyền. Lease hết hạn, request timeout hoặc process restart không tự
mở khóa. Child branch đã boot không bị khóa ghi bởi hold của parent.

Gom một đợt: storage registry codec/persistence; ConfigBranchPrepare wrapper;
ConfigOwner admission/worker/startup; regression storage/owner; technical docs
và SESSION. File dự kiến: config_branch_registry.hpp/.cpp,
config_branch_prepare.hpp/.cpp, config_authority.hpp, config_owner.hpp/.cpp,
config_branch_registry_test.cpp và config_branch_prepare_test.cpp. Không đổi
branches.v1 wire hoặc bật production Root provider trong đợt này.

## Cách triển khai

1. Registry format2 thêm một maintenance record bounded: hold operation/job,
   canonical plan SHA, source branch/full version, actor/context và reset epoch/
   generation. New hold có expected registry revision để chặn request cũ tới
   muộn sau khi receipt đã được thay; exact retry giữ revision/context cũ.
   Receipt release có operation/context riêng, exact retry idempotent.
   Hold không tạo preparing job; matching prepare mới tạo job/copy target.
2. Một hold đang active chặn job cạnh tranh và reset. Hold/release dùng actual
   registry CAS, replace/sync/readback. Uncertain commit giữ chặn ghi, phải
   reconcile actual file; không coi timeout là đã release.
3. Native Owner actions hold/release/query với default-deny trusted lease.
   Hold chặn source mutation/start_apply, từ chối khi apply đang in flight.
   Restart nạp lại durable hold; source version lệch chuyển recovery. Release
   parent từ child cho phép metadata-only khi có trusted proof, không mở parent
   store hoặc yêu cầu child version bằng parent. Snapshot readonly vẫn tồn tại.
4. Không thêm auto-expiry hoặc permissive production issuer. Global Root job
   lease, wire/broker, actual reader floor2 và whole-job physical reservation
   phải nối riêng trước production activation.

## Tương thích và kiểm thử

Format1 không hold giữ nguyên encoding/golden vectors. Chỉ hold được duyệt
bởi trusted reader-compatible lease mới nâng lên2; sau release không downgrade.
Old reader không đọc2: chưa bật writer production trước reader-first gate.

Gom incremental Debug build storage/Owner targets một lần ở CP1. Kiểm hold/
release/retry/restart, unknown/malformed format2, competing plan/actor, revoke/
deadline/uncertain replace, factory reset/apply denial và child branch ownership.
Chạy IPC/startup/publisher regression trong cùng checkpoint. Không full matrix
hoặc QEMU cho từng file; source mới cần ARM/QEMU256MiB/haiWAN-LAN ở CP2 sau khi
Root provider nối xong. Host file tests không là boot A/B hoặc board pass.
