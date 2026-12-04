# CP2 phục hồi source trước confirmation — R1

Ngày 03/12/2026, worktree trên `f3f402c5f8a584bb51671a10890039d17b21ad18`.
QEMU/LAB đã đạt; chưa là release production, board/HIL hoặc toàn bộ RL09.

## Kết quả đã kiểm

Natural exit0 sau **929,086s** (launcher 929,342s), đủ **5 boot U-Boot thật**,
RAM **256 MiB**, hai Ethernet WAN/LAN. Hai signed install B1/B2 và ba native
confirmation. Candidate B1 fault trước gateway/Owner; source A0 phục hồi,
cold boot rồi cài/activate B2 và boot B2 thành công.

| Boot | Slot/release | Bằng chứng | Counters lúc boot A/B |
| --- | --- | --- | --- |
| 0 | A/A0 | Signed install/activate g1 B1 | 2/0 |
| 1 | B/B1 | Một fault trước service/Owner; Root journal không đổi | 2/0 |
| 2 | A/A0 | Native source confirm g1r1; B giữ0, order A B | 1/0 |
| 3 | A/A0 | Cold confirm g1r2, install/activate g2 B2 | 2/0 |
| 4 | B/B2 | Native confirm g2r1; final A3/B3, order B A | 3/0 |

Boot0 dùng bootstrap/initial-last-good fixture, không tính nó là native
confirmation. Ba proof thật là g1r1/g1r2/g2r1. Host audit raw intent/receipt/
plan/good, kernel/slot/boot UUID, full image hash và NOR trước/sau. Install2
pin đúng source A0 và raw g1r2, không suy source từ parity của generation.
Snapshot trước action ở boot3 tách proof g1r2 khỏi NOR đã activate g2.

## Dữ liệu, RAM và thời hạn

Config/network/polling/time-policy, hardware/profile, archive branch và
identity digest giữ cùng persistent_pair qua bốn boot có gateway. Private
copy journal fsck exit0; SQLite quick_check ok: **676/1024 record**, seq1–676,
**19/128 page**, 77.824 byte, cursor0/expired0. Branch
`ece4034fa52b28b3d4afae3d2e94644f` khớp report. Còn348 record/109 page trong
fixture, giữ capture200ms/flush100ms/retention10ngày. Không có history replay
consumer/ACK trong cohort này; không nhận live GI/telemetry là history ACK.

Không ghi nhận service-health incident hoặc transport recovery. Sampled
MemAvailable thấp nhất **121.980 KiB**, all-process PSS cao nhất **81.676 KiB**;
không phải peak hoặc production RAM reservation. Native trace ba confirmation
có total379,844/436,548/541,775ms, receipt durable332,609/390,697/486,466ms,
unwindingfalse. Đây là instruction-clock functional trace, không benchmark
board; trace cap16/truncated và policy deadline1000ms vẫn giữ nguyên.

## Provenance và kiểm thử

Đã freeze **153 artifact, 12 owned disk hashes, 157 source inputs**. Owner ELF
thực trong image SHA `9dc15240f2fdb7ee5d283bbbb5e59fa04e77ea8ce291662a40c4f50a60ea6151`,
reader notev6/chín format. Gateway package R7 và bốn app giữ nguyên so R8,
SHA package `33738792379dee4556debc406c4f9723659a4716a233acb4aeb7fe255b558a94`.

Source manifest SHA `7bb430caf53e1633902fa3545759b56c2b631e903c9cc578818f058c51352812`;
source ZIP SHA `1f22b8ae2b28b531f8a44e0b233606e0770a46267db3bfcc13f8730105c725cc`.
Journal SHA `066a44b3949910e20e6836b0e0a99d412b94b0494280613b037435703fc38209`.
Original image/NOR/journal giữ nguyên sau audit; private copies đã xóa.

Evidence authoritative trong `build/evidence/ota-pre-confirm-source/qemu-r1/`:
checkpoint.json, artifacts/, archive-audit.json, argv/status/stdout/stderr.
Source thay đổi sau checkpoint phải dùng frozen ZIP/image/log, không chạy lại
collector cũ rồi giả đó là source của cohort đã hoàn tất.

Native Debug206/206 (8regression mới), Owner process contract1/1; Python9unit
mới +35generation +17bootstrap, CTest4/4group/default process và shell syntax
đạt. ARM Owner build/ELF note đã kiểm trước cohort. Không build lại full
Debug/Release/ASan/TSan hoặc app trong vòng Python/harness. Chưa commit/push/CI.

## Giới hạn và bước kế

R1 chứng minh pre-confirm source/cold/next install với exact Owner mới. R8
post-confirm là cohort của Owner trước sửa; không đổi nhãn nó thành kết quả
ELF mới. Gate baseline cuối theo [quyết định](ota-supported-baseline-decision.md)
vẫn cần đối chiếu/kiểm post-confirm cho artifact cuối. O v5 legacy không được
sửa bởi kết quả này; post-R2 negative và pre-R3 incomplete vẫn giữ nguyên.

Chưa reader-first/COW, reset trên branches, GC/high-water/reservation, deliberate
reply-loss/power-cut hoặc board/HIL/tunnel. RL09/P0 vẫn mở. C sau cohort khoảng
7,26GiB. Sau freeze đã dọn9staging directory, giữ nguyên79top-level file và
12image hashes; source/helper có thể lấy từ frozen image/ZIP và ARM artifact,
không còn tại stages/A. [Lifecycle artifact/dọn dẹp](../operations/ota-image-dedup-cleanup-2026-12-03.md)
ghi riêng các duplicate legacy đã bỏ bằng exact reference. Chưa compact VHDX.
