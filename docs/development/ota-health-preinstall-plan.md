# RL09 — health capacity trước first install effect

Ngày04/12/2026, tiếp tục phạm vi P0 tự lập kế hoạch/tự triển khai đã được người
dùng duyệt. Không tự commit/push; QEMU256MiB/haiWAN-LAN, tunnel/board sau.

## Mục tiêu và triển khai

B2b.2 reserve bank sau installed receipt, trước activation. Bước này đưa chính
bank đó về trước disarm/install: private sources EOF0 + KEEP_SIZE, cả inode
manifest health tương lai cũng được cấp trước. Preallocation ledger immutable
bind request đã kiểm tra, journal/root/lock và original IDs. Đây là bằng chứng
storage, không thay native signature/boot/readers hoặc quyền Parent.

Bank::preallocate yêu cầu next generation sạch trước effects; reopen_preallocated
chỉ đọc/mở exact IDs, không cấp lại. seal_installed kiểm actual installed intent/
receipt thành công, cùng request (NOR stamp thay theo disarm), ghi final manifest
vào chính inode đã reserve; không cấp mới sau install. Sealed bank version2 giữ
SHA ledger và actual installed scope. Version1 B2b.2 vẫn đọc được, không suy ra
version1 đã preallocate trước install. Lỗi/partial giữ evidence và fail closed.

Files: tests/lab/rauc_health_capacity.hpp, rauc_install_lab.cpp và unit journal
regressions; technical health-capacity.md, parent plan, SESSION. Native generation
installer tạo private bank sibling của nor-guard theo generation sau candidate
preflight, trước disarm. Candidate-only không thay durable state. Native chưa
advertise health/whole-job capability; foreground COW admission giữ default-deny.

## Kiểm thử và điều kiện hoàn thành

Gom source + tests rồi CP1 incremental default source-tests/trial/install/health
actors, actual regular-file inode/extent, delayed seal, early/late scope reject,
missing/replacement/partial/cut/reopen, UID65534 subset và host actor contracts.
Reuse caches; không full Debug/Release/ASan/TSan từng edit. Native disk floor
3,75GiB/growth512MiB, image6GiB giữ nguyên. Chưa lấy host pass làm boot/power-cut
pass. Global job issuer/install records/dispatch/metadata floors/source/readers/
reset/cancellation và QEMU mới còn phải ghép; không đóng RL09 từ component này.

CP1 host đạt tại `health-preinstall/attempt3/` và`uid1/`:326native/248UID(no
skip, subset), install1/health-owner4 contracts;75source hashes unchanged.
Technical ghi actual flags/ELF/cache/disk guard và limits. Attempt1 pass323;
attempt2 unit compile lỗi GTest macro cùng dòng, đã sửa và giữ evidence fail.
