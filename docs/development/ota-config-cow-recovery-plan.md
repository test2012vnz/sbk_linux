# COW — recovery cho preparing có complete target

Trong ủy quyền tự động đang active. Sau [Manager CP1](config-branch-manager.md),
job preparing không tự replay. Batch này bổ sung explicit recovery trên cùng
worker/plan/context, không đổi nó thành copy lại hoặc activation authority.

## Phạm vi và trình tự

- Platform DurableFiles/Linux adapter: confirm/reserve existing regular files
  đúng inode/size, allocate trên chính file đó rồi sync/checked close. Không
  truncate, create, append payload hoặc discard existing files. Unsupported
  phải fail closed; kiểm deadline/cancel/root/lock/name/parent và floor như copy.
- Storage: shared prepare implementation có mode fresh/recover. Recover chỉ
  fresh owner của unselected root, source expected+inventory đúng và target
  readonly verify khớp namespace, hardware/content, operation/request/context.
  Rebuild exact metadata từ source/plan rồi so bytes **trước** allocate/sync.
  Partial/malformed/conflict không tạo thêm file hoặc sửa dữ liệu. Recheck
  source/target sau sync; actual reservation mới và result ghi provenance recovery.
- Registry receipt lưu provenance recovery; v1 đang trong development chưa
  phát hành, codec/golden/negative vectors đồng bộ. Không migration record
  production hoặc sửa baseline R9. Current default composition vẫn disabled.
- Manager: OwnerAction recover_branch riêng, bounded owned plan, cùng writer
  lease/maintenance/reader/reset/source-CAS checks. Persisted job phải preparing,
  eligible, cùng plan/context; prepared job dùng readonly verify idempotent.
  Chỉ factory existing; không gọi create/re-copy. Query không tự recovery.
- Technical docs và SESSION cùng checkpoint. IPC/updater/boot/global retained
  branch reset/GC/reservation toàn job không thuộc phần đã hoàn tất này.

API/components dự kiến: platform durable_files.hpp/Linux implementation/seam;
storage file_config_store.hpp/.cpp và config_branch/result/registry codecs;
Manager authority/action/worker/prepare; platform/storage/Manager regression.
Không source path từ RPC, không thêm count phần cứng hoặc SDK hãng.

## Checkpoint

Gom code/test/docs rồi một incremental nhóm native; không full matrix hay ARM
mỗi API. Fault case: complete copy nhưng receipt chưa commit→restart→recover
không payload write/create, new actual reserve+sync→receipt; partial/corrupt/
coherent mismatched metadata/source changed/lease revoked/reset epoch→reject;
floor/ENOSPC/name replacement/unsupported; existing group discard phải bị cấm.
Giữ source bytes/namespace, original job và target logical bytes, actual readback
metadata; query sau recovery/restart và duplicate recovery không lặp copy.
Không gọi component pass là boot/OTA pass; QEMU256MiB/hai WAN-LAN NIC sau IPC/
actual reader/protected selection đã nối. Không tunnel, host block device hoặc
board thật, không tự commit/push.

## Bổ sung sau CP1: mở existing không tạo lock

Checkpoint native đầu đã đạt301/301 (platform25, registry14, Owner101,
storage148, model13). Rà soát boundary phát hiện factory test mở existing bằng
`open_durable_files`, API này có thể tạo owner.lock bị thiếu trước verify.
Trong cùng phạm vi recovery, bổ sung `open_existing_durable_files` Linux:
root và owner.lock phải tồn tại, pin/check inode/regular0600/euid/nlink1 rồi
flock như hiện tại; tuyệt đối không O_CREAT. API tạo mới giữ tương thích.
Factory contract existing cấm tạo root/lock; fixture dùng strict API. Regression
kiểm missing root/lock, unsafe lock, exclusivity và preparing thiếu owner.lock
không bị sửa hoặc có receipt. Cập nhật technical/SESSION và incremental hai
target platform/Owner, test trực tiếp; reuse nhóm storage/registry/model nếu
source liên quan không đổi, không chạy full matrix/QEMU cho sửa này.

Đã đạt checkpoint bổ sung: Debug incremental42,952s, platform27/27 và
Manager BranchOwner16/16. Evidence `recovery-lock-cp0/checkpoint.json` dưới
`build/evidence/config-branch/`. Không cộng thành full-suite305 hoặc344;
301 trước sửa và43 trực tiếp sau sửa là hai checkpoint khác revision.
