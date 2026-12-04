# RL09 — fixed-slot Root job record store

Ngày04/12/2026, triển khai theo ủy quyền tự động P0 và
[global composition](ota-global-root-owner-composition-plan.md). Đây là storage
component của global owner, chưa cấp ConfigBranchActivationLease hoặc bật COW.

Mục tiêu: thay nhu cầu tạo tên record sau grant bằng physical slots đã tạo,
allocate/sync trước effects. Root container private/provisioned giữ exclusive
lock; mỗi job là child root đã khóa, manifest immutable bind scope, key/capacity,
actual container/root/lock/parent/file IDs. Scope là resource DTO, không install
authority. Chỉ trusted serial coordinator gọi API; không thêm RPC.

Files: apps/update-agent/include/sbk_edge/update/root_job_records.hpp,
root_job_records.cpp, CMake target riêng; tests/unit/update/root_job_records_test.cpp
và tests/CMakeLists.txt; technical/SESSION. Không đổi mode5/native reader notes,
wire IPC hoặc legacy journal; profile mới chưa enable trên image R2.

Thiết kế: tối đa127data slots+manifest (primitive128), capacity mỗi file<=64KiB;
keys bounded/canonical sorted ánh xạ r000.bin..r126.bin, không là path do caller
chọn. Manifest JSON closed/version1<=64KiB, duplicate/depth/keys/type/ID checks.
Record envelope80byte gồm magic/version, index, length, manifestSHA và payloadSHA.
EOF phải bằng header+payload; partial write/padded tail/hash mismatch không là
complete. Envelope cũng cho phép payload binary/zero, không nhầm unused file.
Unused phải exact zero/capacity/inode/extent; consumed giữ original inode.

Prepare reserve theo nhóm<=16 để bound peak FDs; giữ root/owner locks và immutable
inventory, không giữ hàng trăm fileFD suốt process. Put chỉ reopen đúng unused
slot, write/truncate/sync/close cùng inode. Reopen scan một record<=64KiB/lần,
không giữ tất cả payload trong RAM. Complete bytes là trạng thái storage, không
chứng minh hiệu ứng/grant; idempotent put cần exact expected envelope và native
confirmation/sync. Partial/foreign/unknown namespace giữ recovery_required,
không truncate/overwrite/cleanup. Error I/O/cancel latches session tới reopen.

Container bound mặc định4/hard32 retained/partial jobs, không automatic GC.
Như global plan, GC/rollover phải nối trước production; không công bố sản phẩm
chỉ update/boot bốn lần. Stop invalidates handles và đóng resources; mọi I/O
serial, immutable scope/inventory đọc được trong lifetime handle, valid() không
I/O. Check capacity tại admission là bounded operation, không poll/fsync vòng
lặp nền. Global reset/readers/source/floor/cancellation vẫn phải compose sau.

Gom implementation/tests/docs trước một CP1 incremental target. Kiểm native
actual inode/extent/reopen/locks, no allocation tên mới sau prepare, partial/hash/
alias/namespace/manifest tamper, exact request, quota, stop, admission/cancel,
write/sync/close cuts, process death và idempotent/recovery. UID65534 riêng;
ASan/UBSan cùng target khi native ổn định. Không full matrix hoặc ARM/QEMU cho
storage-only API chưa nối foreground; reuse R2 chỉ cho exact frozen code cũ.
Giữ C floor6GiB/growth hợp lý, không ghi block device/board hoặc commit/push.

Rà CP1: native/UID/ASan28 đạt; native2 thêm slot compatibility và hole-punch
test,29/30đạt. Case EOF/identity giữ nguyên nhưng extent đã mất cho thấy
resume_unused_records cũ allocate lại rồi thành công. Không hạ assertion hoặc
nhận restored allocation là capacity đã giữ xuyên job.

Bổ sung đúng platform boundary: verify_unused_records chỉ đọc, strict
open_unused_records giữ file handles nhưng không allocate/truncate/write để
repair; old resume giữ semantics hiện có. Linux dùng bounded FIEMAP coverage
cho range, không chỉ st_blocks vì allocation ngoài EOF có thể che hole trong
range. Reject unsupported/unknown/shared/delalloc mapping, missing range, wrong
IDs/zero/size; map không FIEMAP_FLAG_SYNC. Thêm syscall seam cho fault tests,
native primitive tests/strict caller forwarding, docs và checkpoint. Public
methods default unsupported, static C++ consumers rebuild, không wire/format
migration. Put/open/check của store chuyển sang đường strict; ordinary read
vẫn không sync. Native/UID focused group và ASan sau source ổn định.
