# RL09 — budget lịch sử cho cohort fallback 11 boot

Trạng thái: scope bổ sung theo ủy quyền tự động; CP1 và QEMU R8 CP2 đã đạt.
R7 đã natural exit1/1492,210s; chín boot qua raw audit, cold source B1 cũng
có native health g2r4 nhưng dừng trước install A3 hoàn tất. Frozen337artifact,
13diskhash/source82; không còn QEMU sống của cohort.

## Chẩn đoán và mục tiêu

Native fallback thành công trong776,322ms/full1000ms, cold source926,784ms;
plan/receipt/last-good đã commit. Lỗi kế là Connector archive_ready false quá
6s. Quiescent audit: DB quick_check ok,1024/1024sample,26/128page,cursor0,
expired0, không pending health. ACK chỉ cập nhật cursor; archive giữ cả bản
đã ACK tới cutoff retention. Không dùng ACK để giả đã giải phóng quota.

Fixture cũ cấp1024record ở capture200ms (204,8s), retention10ngày. Budget đó
được dùng từ bài5boot, không đủ cohort11boot với8gateway boot/3install. Không
phải DB corruption hoặc lý do bỏ health gate; không sửa production quota,
health producer, cumulative faults hoặc behavior retention/ACK để nhận pass.

Budget riêng cho exact fallback scenario:8gateway boot×45s +3install×60s
+60s margin =600s active ingestion; 600000/200=3000sample +64seed ≤4096.
Đây là planned healthy-scenario budget, không thay hard timeout/trial limit;
vượt quota/page cap vẫn phải fail. Giữ max_db_pages128 (512KiB), cache/batch,
capture200ms/flush100ms và retention864000000ms. Phải chứng minh4096record
với payload thật nằm trong page cap trước chạy QEMU, không tự tăng page/RAM.

## Phạm vi, tương thích và kiểm thử

1. `gateway_generation_fallback.py` khai báo constant/budget và getter chỉ
   nhận exact marker v2; `gateway_image_boot.py` chọn4096 sau native fixture
   scope đã kiểm read-only root/payload. Legacy generation/recovery giữ1024,
   ordinary giữ512. Không fallback ngầm nếu marker/type sai.
2. `tests/unit/protocols/iec104_archive_store_test.cpp`: real store fill4096
   trong128page, record kế bị quota, ACK không xóa history, retention mới thu
   hồi chỗ, reopen giữ cursor/sequence/count. Đo page_count/file size thật.
   Python contract kiểm budget/rate và strict marker, không chỉ mirror4096.
3. Technical/SESSION ghi riêng lỗi fixture và bằng chứng capacity. Không đổi
   store/worker/Connector production logic, schema/wire hoặc Root deadline.
   C++247/4contracts full-window giữ kết quả vì production code/dependency
   không đổi. CP1 chỉ incremental archive test target Debug+ASan/UBSan và
   Python generation/monitor contracts; không full matrix/TSan hoặc rebuild
   ARM apps khi không pending.
4. Fresh R8 đủ11boot256MiB/hai WAN-LAN NIC, cùng package R7/helper hashes,
   same200ms ingestion và128page cap, khác fixture capacity đã khai báo.
   Không resume R7 hoặc nâng quota của image đã đo. Kiểm cuối records/pages,
   quota chưa chạm,health/cursor/config/profile/identity/raw NOR/last-good;
   targeted test vẫn chứng minh saturation reject ở chính4096.

Nếu4096 không nằm trong128page thì dừng chọn capacity từ bằng chứng, không
nới page/RAM hoặc health. R7 chỉ chứng minh fallback/source health, không là
11boot pass hoặc RL09/P0 hoàn tất. Board/tunnel/reader-first/COW/GC giữ gate riêng.

## CP1 đã kiểm chứng

Đã triển khai đúng bốn file test/fixture trong phạm vi trên. Getter từ chối
marker v1/type sai/field thừa hoặc cadence/page/retention khác; native scope
vẫn kiểm immutable schedule/read-only mounts. Contract đọc rate/page/retention
từ AST của shared polling fixture, tránh pass nhờ bản sao cấu hình trong test.

Debug và ASan/UBSan mỗi variant đạt18/18 C++ archive case. Test mới ghi đủ
4096record thật, đo **88page/360448byte**, quota từ chối record4097; ACK1
không xóa history và reopen vẫn quota. Sau cutoff thu hồi đúng một record,
append được sequence4097; reopen giữ4096record/cursor1/expired1/head2.
Python generation/health-monitor đạt35/35. Debug attempt đầu bị -Wconversion
ở index test; đổi sang size_t, chạy lại cả hai variant trên source cuối.
Evidence `build/evidence/ota-post-confirm-fallback/archive-budget/checkpoint.json`.

Production sources và dependency không đổi: dùng lại full-window247 C++/
4contract groups mỗi variant theo checksum, không full matrix/TSan. R8 dùng
cùng R7 ELF/package và source test mới; phải kiểm đủ11boot rồi audit DB cuối
và raw lineage. Đây là trạng thái ở CP1, trước kết quả R8 bên dưới.

## CP2 QEMU đã đạt

R8 natural exit0/1872,426s, đủ11boot256MiB/hai WAN-LAN NIC; ba signed install,
bảy native confirmation, fallback/cold source/install A3 đều raw-audit đạt.
DB cuối1342/4096record,32/128page/131072byte, quick_checkok, cursor0/expired0,
lineage/identity giữ nguyên. Vượt quota cũ1024, còn2754record và96page; rate,
flush,retention/health không đổi. Không có history replay ACK trong cohort.
Không có service-health incident; A3 có một transport recovery đọc receipt
cùng operation, không physical regrant. Xem
[checkpoint đầy đủ](ota-post-confirm-fallback-qemu-checkpoint.md). R8 không
đóng reader-first/COW/GC/reservation hoặc RL09/P0.
