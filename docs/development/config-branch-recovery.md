# Recovery COW không replay payload

Triển khai theo [plan](ota-config-cow-recovery-plan.md); native CP1 đầu đã đạt
301/301. Bổ sung strict existing opener đã đạt43/43 riêng, kết quả tách bên dưới.
Đường prepare và query hiện hữu không tự biến preparing thành prepared.
OwnerAction recover_branch là explicit mutation riêng, dùng cùng plan/context/
source expected và writer/reader/maintenance lease như prepare; deadline tối đa
2phút, owned payload bounded16KiB và result pool8 như trước.

## Điều kiện và dữ liệu

Manager chỉ load registry đã có; unknown job không initialize registry/root.
Operation phải eligible, cùng plan/context. Prepared job chỉ readonly verify,
không allocate lại. Preparing job chỉ mở factory existing; không gọi create.
Source còn phải đúng full version và actual inventory fingerprint đã pin.

Factory `existing` không được tạo root hoặc owner.lock. Linux cung cấp
`open_existing_durable_files(root, io)` dùng đúng path/ownership/mode/inode và
exclusive flock như opener cũ nhưng không O_CREAT; thiếu root hoặc lock trả
`missing`, unsafe object trả `unsafe`, owner khác đang giữ trả `locked`. Không
tạo lock thay thế để biến nhánh chưa đầy đủ thành nhánh hợp lệ. Opener tạo mới
`open_durable_files` giữ hành vi cũ; production composition phải chọn API đúng
mode. Không có factory production hoặc quyền reader-floor mặc định được bật.

`FileConfigStore::recover_prepared_branch` dùng shared prepare implementation,
mode recovery riêng. Target phải thuộc fresh owner/unselected và hoàn chỉnh:
verify toàn bộ file/schema/hash/namespace, operation/request/context/hardware/
content, rồi so exact metadata được dựng lại từ source/plan. Thiếu/corrupt/
extra/conflict bị reject trước any allocation hoặc sync phục hồi. Không sửa
journal hoặc dựng lại metadata bị mất từ plan.

Sau đó `confirm_existing_files` pin regular inode/size/owner/link/root/parent,
fallocate trên **chính existing files**, không truncate/create/payload write.
Check floor sau allocate, fsync+checked close mỗi file, directory/root sync,
actual parser readback và source/root recheck rồi mới có actual prepared result.
Group existing cấm append/discard; lỗi không unlink dữ liệu cũ. Adapter không
hỗ trợ phải unsupported, không fallback sang copy hay sparse truncation.

Result và registry receipt có bool `recovered` để phân biệt provenance. Các byte
reserved được xác nhận bằng reservation mới trên actual files, không suy một
reservation cũ còn sống qua reboot. V1 registry đang development, chưa release
hoặc bật ở production; codec field/golden/negative tests đồng bộ trước rollout.
Root node IDs vẫn chỉ là evidence trong operation, không boot-stable identity.

## Giới hạn và checkpoint

Đây là recovery **complete target thiếu receipt**, không resume partial copy.
Query preparing vẫn indeterminate; recover partial không tạo/repair/replay file.
Source đã đổi, reset/lease hết hoặc unsupported/floor/ENOSPC phải fail closed.
Sau recovery receipt bền vững, query/restart/duplicate recovery đọc lại actual
target; không cấp activation hoặc mark_confirmed.

Native checkpoint của cả batch gồm platform/storage/registry/Manager/model,
fault before prepared write, logical owner restart, no payload IO, explicit
recovery/restart/idempotency, partial/source conflict, revoke sau allocation,
missing/size/hardlink/ENOSPC và existing discard protection. Chưa có IPC/updater/
protected selection/actual reader-floor provider hoặc QEMU256MiB/hai WAN-LAN
NIC của code mới. Complete-reference GC và reservation cho toàn OTA job còn mở.

CP1 đầu: incremental Debug95,468s; platform25/25, registry14/14, Owner101/101,
storage148/148, model13/13 — **301 trực tiếp**, không reuse trong con số này.
Log/XML/source SHA/CMake cache và disk guard tại
`build/evidence/config-branch/recovery-cp1/checkpoint.json`.
Đây là kết quả trước sửa strict existing opener. Checkpoint bổ sung chỉ build
hai target platform/Owner và chạy platform cùng `--gtest_filter=BranchOwner.*`;
không cộng các kết quả từ hai revision thành một full-suite pass.

Strict existing opener: incremental42,952s; platform **27/27**, Manager
`BranchOwner.*` **16/16**, tổng **43 trực tiếp** đạt. Regression chứng minh
missing root/lock không được tạo lại; exclusive lock, symlink/FIFO và inode
replacement bị chặn; preparing recovery và prepared query thiếu lock không
repair hoặc trả verified. Evidence/log/XML/source SHA/cache tại
`build/evidence/config-branch/recovery-lock-cp0/checkpoint.json`.
Disk guard4GiB margin/256MiB growth không dừng cả hai checkpoint; không tạo
image/VM. Registry/storage/model/legacy Owner không chạy lại sau sửa opener;
không có ASan/TSan/ARM/QEMU/CI mới của batch này.
