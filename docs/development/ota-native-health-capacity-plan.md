# RL09 — native health foreground dùng original capacity

Ngày04/12/2026, tiếp tục P0 tự lập kế hoạch/tự sửa code đã được người dùng duyệt.
Mốc trước health-preinstall326native/248UID. Không tự commit/push; QEMU256MiB/
haiWAN-LAN, tunnel/board sau. Không đóng RL09 từ component storage.

## Mục tiêu và phạm vi

Nối actual Bank version2 đã seal trước activation vào NativeSource/Root Owner,
không tạo fake lease hoặc coi config flag là effect authority. Thêm health-owner
config version5: generation mode +preinstalled health storage bắt buộc. Versions
1–4 giữ behavior hiện tại; version5 không nhận missing/post-install version1
bank, không allocate hoặc fallback khi reopen. Chưa advertise native whole-job
capability hay thay image/config rollout mặc định trước integration gate.

Bank thêm existing-only open theo state FD/generation, shared directory naming,
read-only resource revalidation. NativeSource giữ bank lifetime; session scoped
theo actual intent/op, Journal sống ngắn hơn session, session ngắn hơn bank.
Fresh intent bind vào preallocated binding; plan/receipt/last-good và recovery
dùng cùng original role inodes. Native boot/image/process/hardware/health/readers
checks và fresh Parent-grant logic giữ nguyên, storage không cấp effect quyền.

Recovery scan legacy vẫn được discard ungranted stages như cũ. Required storage
dùng preserve policy: không unlink reserved intent.next để lấy inode khác; chưa
cancel lineage thì fail closed. Pending committed intent dùng actual session;
terminal current-bank resources được revalidate trước đọc kết luận. Không tự
adopt legacy health op thiếu bank binding. Completed records của job cũ đọc theo
journal/readers contract; không tìm resource ở một generation suy đoán khác.

Files: rauc_health_capacity.hpp, rauc_install_lab.cpp (shared name only),
rauc_health_plan_journal.hpp, rauc_health_native.hpp, rauc_health_owner_lab.cpp,
unit/integration regressions, technical docs/SESSION. Không dependency mới,
không thay journal wire. Config v5 chỉ dành new generation đã preallocate;
pending v4 không được âm thầm nâng thành reserved. Pair rollout/source/reset/
all-job metadata/fallback/admission reservations còn phải compose trước release.

## Checkpoint

Gom implementation/review/tests rồi CP1 incremental source-tests/default R
trial/install/health-owner và actor contracts, UID65534 subset. Kiểm actual
FS owner/path/lock/inodes, missing/legacy root, data path/recovery/foreign
replacement/preserve-staging; reuse caches, không full matrix. Disk floor3,75GiB/
growth512MiB và image gate6GiB giữ nguyên. CP2 mới gom sanitizer/ARM và QEMU
native positive/cold-boot/fallback, không lấy host file model làm NOR proof.

CP1 đạt334native/256UID(no skip/subset) và5actor contracts, source75hash giữ
nguyên; actual artifact/cache/flags/notes/disk evidence tại technical.
Attempt1 pass333; review thêm pre-grant completion recheck, active session hold
và lost-extent regression, attempt2 pass334. Không dùng kết quả này làm ARM/
QEMU positive. Kế tiếp [QEMU integration](ota-health-capacity-qemu-plan.md).
