# RL09 — Root job owner và dung lượng cho record tương lai

Ngày04/12/2026, phạm vi P0 tự triển khai đã được ủy quyền. Tiếp sau
[R/W executables](activation-writer-variants.md), không tự commit/push. Giữ
QEMU256MiB/haiWAN-LAN; tunnel/board sau. Không thu hẹp RL09 thành một API pass.

## Thiếu gì và các bước nối thật

Root activation lease hiện default-deny; test lease chưa là actual job issuer.
Root publisher reserve đúng inode của context/selection nhưng chỉ tại thời
điểm biết đủ bytes; journal/health còn record xuất hiện sau reboot. Không dùng
space(), một file ballast, hoặc unlink một reserve rồi hy vọng tạo file khác
để tuyên bố whole-job reservation. Cần giữ chính inode/extents sẽ được ghi.

A. Bổ sung native ReservedRecords: reserve capacity thật, fsync files+parents
trước thành công; giữ owner/root lock, immutable inventory root/lock/parent/file
inode IDs và capacity. Reopen chỉ exact protected untouched zero-filled inode,
không create/truncate/overwrite payload cũ. Ghi một record bounded vào inode
đã giữ, truncate xuống payload thực rồi fsync/checked close/sync parent. Failure
latch; destructor chỉ close, không cleanup. Inventory là DTO về tài nguyên,
không là no-grant, install/job/signature hoặc quyền activation. Legacy exact-
size ReservedFiles/confirm-existing giữ nguyên, không biến confirmation thành
write permission. Bước A là nhóm source của checkpoint hiện tại.

B. Root job owner persist inventory với actual install/generation/job/boot/
reset/reader set dưới global lease; reserve từng filesystem, journal namespace
và metadata path theo closed layout. Nối consumption/recovery/CAS, source hold,
prepared branch và real ConfigBranchActivationLease; publisher/journal dùng
chính inode của job. Actual native reader/signature/cold-boot evidence không
được thay bằng serialized inventory hoặc caller boolean. Chưa bật COW CLI nếu
phần này chưa nối; cancellation/new-attempt qua reboot là lineage riêng.

C. Nối privileged foreground và signed R→W images, nghiệm thu failure cuts/
cold boot/fallback/install tiếp trên QEMU rồi mới chốt RL09. Native/process
model không thay actual power-cut/HIL; giữ image headroom gate6GiB.

Kết quả A đã đạt48 native/ASan/UID. [B1](ota-root-metadata-job-plan.md) đã nối
actual context/selection job ledger/reserved inode/publisher recovery, đạt84
native/ASan/UID riêng. [B2a dispatch capacity](dispatch-capacity.md) đã đạt252
native/163UID và install contract1/1, giữ cùng inode/extent trước grant/receipt.
B2b.1 [consumed resource recovery](dispatch-capacity.md) đã đạt271native/193UID
và contract1/1, reopen actual inode/finish full staged bytes mà không regrant.
B2b.2 [health resources](health-capacity.md) đã đạt305native/227UID và5host
contracts: actual bank6inodes/session trước activation, binding sau boot và
original-inode health/last-good publication/recovery. Storage proof không là
native Parent authority. B chưa hoàn tất: global native job preprovisioning,
source/readers/reset/actual install lease và pre-manifest cancellation còn B2;
không đánh đồng private metadata resource proof với install/NOR authority.

Bổ sung [health preinstall](ota-health-preinstall-plan.md): cùng bank được
cấp trước disarm/install, kể cả inode final manifest, native generation
installer sử dụng và seal sau actual installed receipt. Technical và checkpoint
tại [health-preinstall-capacity](health-preinstall-capacity.md). Đây là tiến
triển một phần của B; chưa global issuer hoặc full-job namespace/metadata
floors/source/reset/readers và QEMU rollout.

[Native health foreground mode5](native-health-capacity.md) đã nối required
preinstalled bank vào actual Root code path, original-inode intent/plan/receipt/
last-good/recovery, preserve stage và completion recheck sát grant. CP1 host
334/256UID +5contracts; chưa actual ARM/guest positive. COW whole-job authority/
capability vẫn default-deny/chưa advertise; không dùng host resolver/publisher
pass để nhận native boot/images/readers/source/reset lease đã nghiệm thu.

## Phạm vi bước A và cách triển khai

Files: platform/include/sbk_edge/platform/durable_files.hpp; Linux adapter header/
durable_files.cpp; tests/unit/platform/durable_files_test.cpp; technical và
SESSION. Không thêm executable lớn, dependency hoặc schema/wire IPC. Public
interface thêm methods default unsupported ở cuối class; consumer cũ không bị
âm thầm nâng capability. C++ rebuild cùng source khi release, không công bố
binary-plugin ABI. Native implementation dùng lại allocator/check/lease hiện
có; new mode tách legacy write/confirmation. Resume scan zero theo buffer64KiB,
quota tối đa128 record, capacity mỗi record64KiB, không load cả job vào RAM.

Kiểm actual inode/extents và durability trước bytes; seal variable size/same
inode, restart/process death; fail partial/nonzero/wrong inode/root/lock/parent/
size/hardlink/mode; reserve/scan/write/truncate/fsync/close/cancel cuts và nhóm
legacy. Không auto overwrite partial payload; recovery owner phải quyết định.
Gom toàn bộ code/test/docs rồi một CP1 incremental target durable-files-tests,
UID65534 subset. Floor native3,75GiB, growth64MiB; chưa full matrix/ARM/QEMU.
Chỉ mở rộng khi kết quả hoặc thay đổi mới cần; không tạo thêm fake lease để
làm test positive của Gate. Sau A tiếp tục B/C, RL09/P0 vẫn mở.

Sau native đầu qua, review bổ sung kiểm path/capacity trước copy inventory để
bound allocation của strict resume. Cùng batch kiểm ASan/UBSan riêng target
durable-files-tests cho interface ownership mới/multiple-base handle và buffer
scan; không full sanitizer matrix hoặc TSan (không thêm threads). UID65534 chạy
sau source ổn định; giữ disk floor và growth64MiB cho từng native/sanitizer job.

Review sau45 cases phát hiện thiếu admission check giữa truncate và file sync;
thêm guard/regression revoke tại đó, revoke trong reserve sync và actual root/
owner-lock replacement giữa hai lifetime. Chạy incremental nhóm native/ASan
và UID lại vì source boundary vừa đổi; không mở rộng sang target lớn khác.
