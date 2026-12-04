# RL09 — CP2 post-confirm fallback R8

Ngày 03/12/2026, worktree trên `f3f402c5f8a584bb51671a10890039d17b21ad18`.
Đây là kết quả QEMU/LAB đã chạy, chưa là nghiệm thu board/HIL hoặc toàn bộ RL09.

Kết quả với exact Owner sau pre-confirm fix nằm ở
[R9](ota-post-confirm-fallback-r9-qemu-checkpoint.md); R8 này giữ nguyên binary/
source/evidence lịch sử của nó.

## Kết quả thực tế

R8 natural exit0 sau **1872,426s**, đủ **11 boot U-Boot thật**, RAM256MiB,
hai Ethernet WAN/LAN. Ba signed install B1→A2→A3, bảy native confirmation,
ba startup fault khai báo trước gateway. Actual NOR tự tiêu thụ A2→A1→A0,
boot source B1; source health/cold boot rồi install/activate A3 và confirm.
Không sửa counter trên host hoặc thay image A2 để giả lỗi.

Host raw-audit đủ index0–10: CRC/sector/hash/counters, boot UUID/root/kernel,
install/activation/health plan/receipt/last-good và fallback observation g2.
Giữ đúng original job/image/history; final root A3/B1, NOR order A B,
A3/B3 attempt và generation3. Config/profile/time-policy/archive branch/
identity được so cùng persistent_pair qua cả tám boot chạy gateway.

Đã freeze **452 artifact**, **13 disk hashes**, **83 source inputs**;
source/harness/signature closure giữ nguyên. Evidence authoritative:

- `build/evidence/ota-post-confirm-fallback/qemu-r8/checkpoint.json`
- `build/evidence/ota-post-confirm-fallback/qemu-r8/artifacts/`
- `build/evidence/ota-post-confirm-fallback/qemu-r8/archive-audit.json`
- `build/evidence/ota-post-confirm-fallback/qemu-r8/transport-audit.json`

Source manifest SHA `87315c77b4a610629beeb351a2e43e9508aa78b4e20584236e42ad797cf0baf2`,
source ZIP SHA `f6ce358f36894fa8fc9602b619e7d53c646532d4ca86e1f1dada872e902b4598`.
Giữ package R7 SHA `33738792379dee4556debc406c4f9723659a4716a233acb4aeb7fe255b558a94`
và Owner SHA `f17cc37a3fc71f2460d435dba8da0eecbeae08565ad2508db55f3c4bc764d61c`.
ARM all-application/helper dry-run no-work; không rebuild/matrix lại.

## Archive và RAM

Audit trên disposable copy của journal, fsck exit0; quick_check SQLite ok.
DB cuối **1342/4096record**, **32/128page**, 131072byte; còn2754record và96page.
Đã vượt quota cũ1024 mà giữ rate200ms/flush100ms/retention10ngày. Sequence1–1342,
cursor0/expired0, lineage khớp persistent_pair và config identity giữ nguyên.
Không có history replay consumer trong cohort này: không gọi live GI hoặc
telemetry là history ACK. Test CP1 riêng đã kiểm saturation4096, ACK không
xóa history, retention giải phóng quota và cursor/reopen.

Không có service-health incident được ghi nhận. Tám boot khỏe có sampled
MemAvailable thấp nhất126912KiB, all-process PSS lớn nhất82125KiB. Đây là
sampled values, **không phải peak hoặc RAM reservation production**. Private
disk/DB copies đã xóa; mọi original image/NOR/journal vẫn khớp checksum.
Windows C sau cohort còn khoảng7,02GiB; chưa compact hoặc dọn image nghiệm thu.

## Một lần khôi phục kênh ở A3

Boot A3 có **một transport recovery**, khác với service-health incidents=0.
Native confirm g3r1 đã dispatch đúng một lần, đọc lại NOR và có durable
receipt/last-good. Kênh được phục hồi bằng cùng operation
`05f18502dd73e47f69d77bb5b08c406b`, updater208→239; event health_resume có
physical_dispatches_this_process0, transport recovery có physical_regrant=false.
Host verifier đối chiếu raw intent/receipt/plan/good/operation, không chỉ tin
event. Không nhận đây là ca deliberate lost-reply fault injection.
Auditor ban đầu đọc nhầm native_admission_sha256 từ health_resume, schema
event đó không có field này. Đã sửa lấy từ hai Owner-start event/confirmed
event và raw context, kiểm cùng digest rồi chạy đạt; không thay cohort data.

Timing diagnostic A3 total1065,532ms gồm finalization; trace bị cap16, stage
receipt_durable994,602ms. Final pre-effect health check vẫn dùng original
window1000ms; last-good publication sau mark_scoped không cấp physical grant
mới. Không suy total return latency là đã nới deadline. Return vượt window
và recovery cho thấy headroom cần theo dõi ở cohort nhiều generation/record,
không là cam kết mọi callback/response luôn về trong1000ms. Không tăng bound
hoặc bỏ reader/health gate để lấy pass. Các confirmation trước lần lượt
370,263/454,545/590,164/655,636/793,065/923,111ms, đều không unwind.
Main208 exit4, Root ghi main health pipe closed; backend catch-all fence chưa
ghi reason code riêng. Return sau window là quan sát thật, nhưng chưa dùng
trace này để loại trừ mọi clock/namespace/channel failure hoặc kết luận một
root cause chi tiết chưa instrument. Recovery/readback đã kiểm được riêng.

## Giới hạn và bước tiếp

R8 dùng hai slot có Owner notev6/chín format từ đầu. Chưa chứng minh old O
executable phục hồi hoặc rollout reader-first, COW/migration Manager, generation
GC/high-water, physical reservation, deliberate lost-reply/power-cut matrix,
production startup/OTA platform, board/HIL hoặc tunnel. Native/helper vẫn LAB.
RL09/P0 giữ mở; chưa commit/push/CI cho scope mới.

Gate tiếp theo: actual old executable/recovery spike trong
[reader-first plan](ota-reader-first-rollout-plan.md), trước codec bridge.
Không coi parse note thành công là đã phục hồi được source cũ. Cấu hình vẫn
file JSON, RAM256MiB/hai WAN-LAN NIC; chỉ mở rộng test theo checkpoint thay đổi.
