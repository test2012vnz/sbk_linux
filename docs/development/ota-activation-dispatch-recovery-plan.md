# RL09 — dispatch witness và phục hồi activation

Ngày04/12/2026, scope tự động P0/OTA đã ủy quyền. Không tự commit/push.
Sau [source gate](config-source-activation.md), Root còn chặn mọi existing
activation intent. Không được đổi thành regrant chỉ vì NOR còn preimage: intent
v1 không ghi việc Parent đã gửi grant hay chưa, và old log không là authority.

## Mục tiêu và triển khai theo một nhóm

1. Activation intent v2 khai báo dispatch protocol; v1 byte/schema giữ nguyên.
   Trước Parent send, Root phải tạo/fsync dispatch witness ở receipt.next và
   sync directory. Absence witness chỉ chứng minh no-grant cho intent v2. Có
   witness (kể cả partial) thì không tự regrant; chỉ observe/reconcile.
2. Receipt v2-flow dùng presence-preserving staging: sau dispatch không unlink
   witness trước terminal receipt. Ghi lại cùng staging inode, fsync rồi rename
   no-replace sang receipt.json. Crash mọi điểm giữ witness hoặc committed
   receipt; không có khoảng trống giả no-grant. Committed records không overwrite.
3. Root decision phân biệt fresh, same-boot v2 intent-only/no-witness retry,
   observe-only và terminal. Reuse exact intent/operation khi retry, không mint
   identity để che pending. V1 existing intent luôn observe-only. Reboot hoặc
   changed NOR không tự dùng old preimage để grant; observe/cancel/new-attempt
   lineage còn cần Root job controller, không công bố fully retry-across-boot.
4. Nối actual activate/inspect path và pre-send callback; fresh intent fsync
   không đủ quyền dispatch protocol2 nếu witness publication thất bại. Reuse
   protected same-operation log khi retry có no-grant proof, giữ size bound;
   old log bytes không quyết định grant. Source/readers/native image/lease và
   deadline vẫn kiểm trước actual send.
5. Reader bridge hỗ trợ intent1/2 nhưng default writer1. Actual inventory phải
   báo range thật, không hard-code1. Protocol2 writer chỉ được dùng khi actual
   current/candidate declarations đọc2 và current writer declaration cho phép2;
   default lab CLI không âm thầm trở thành writer2. Reader-first W composition
   và QEMU rollout vẫn gate riêng, không dùng code parser thay actual executable.

Files/components: rauc_activation_record.hpp, rauc_install_journal.hpp,
rauc_activation_guard.hpp/recovery helper, rauc_install_guard.hpp,
rauc_journal_readers.hpp/rauc_reader_inventory.hpp, unit update journal/reader
tests; technical/runbook/SESSION. CMake chỉ đổi nếu cần explicit writer variant.
Không sửa boot counters host hoặc block device thật, không overwrite frozen R9.

## Compatibility và kiểm thử

Giữ v1 golden/legacy behavior; decoder2 và read declaration đi cùng. Note family/
format list giữ riêng observed/read/write ranges. Hành vi actual writer2 không
được under-declare hoặc bật từ caller boolean không qua actual image floor.

Gom native Root journal/reader tests +Root helper compile/host-refusal ở CP1.
Golden v1/v2, forged/bad witness, no-grant selection, grant-before-send cuts và
receipt overwrite/truncate/rename cuts trước/sau, restart/UID65534/actual inventory
mixed ranges; bảo toàn old source/target direction. Không full matrix từng file.
Source38/186 checkpoint không là test của journal mới. ARM/QEMU256MiB/haiWAN-LAN
và deliberate process/power-cut cần CP2 sau composition, disk gate6GiB giữ.
Root actual job/reader/reservation provider/foreground còn mở; RL09/P0 chưa chốt.

CP1 phát hiện target root-reader-source-tests thiếu dependency activation khi
compile header actual actor (các executable trial đã link đúng). Bổ sung link
sbk::edge::config_branch_activation cho test target, kiểm inventory staged2 và
range1..2 qua hai generation trong cùng nhóm; incremental retry, không clean
hoặc full matrix. Đây là sửa wiring test, không bật writer2 trên image.
