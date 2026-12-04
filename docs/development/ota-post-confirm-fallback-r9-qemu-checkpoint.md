# RL09 — post-confirm fallback R9 với exact Owner hiện tại

Ngày03/12/2026, worktree trên `f3f402c5f8a584bb51671a10890039d17b21ad18`.
QEMU/LAB đã đạt CP2. Không đóng RL09/P0 hoặc nghiệm thu board/HIL.

## Luồng và artifact đã chạy

Launcher natural exit0 sau **2082,139s**; report driver **2078,080s**.
Đủ **11 boot U-Boot thật, 3 signed install, 7 native confirmation** trên
QEMU ARM64 RAM256MiB, hai Ethernet WAN/LAN. A0→B1→A2, ba startup fault làm
U-Boot tiêu thụ hết attempt của A2, tự fallback B1; source native confirm/cold
boot rồi cài/activate A3, boot A3 và native confirm g3r1. Không sửa counters
hoặc thay image bằng host để giả fallback. Audit raw index0–10 đối chiếu actual
image/kernel/boot UUID/NOR, install/activation/health intent/plan/receipt/good.
Cuối A3/B1, order A B và cả hai counters3.

Owner SHA **`9dc15240f2fdb7ee5d283bbbb5e59fa04e77ea8ce291662a40c4f50a60ea6151`**
trong stage và actual reader/image closure, cùng exact Owner của
[pre-confirm R1](ota-pre-confirm-source-qemu-checkpoint.md). Package ứng dụng
R7 SHA `33738792379dee4556debc406c4f9723659a4716a233acb4aeb7fe255b558a94`;
không rebuild app/ARM hoặc full matrix cho cohort này. R8 trên Owner cũ giữ
[kết quả riêng](ota-post-confirm-fallback-qemu-checkpoint.md), không đổi nhãn.

## Source đóng băng và bằng chứng

Executor chạy isolated Python từ
`/var/tmp/sbk-edge-generation-fallback-r9/source-tree`, seal **391file** trước
boot. Frozen source/tree/ZIP/inputs và QEMU/firmware được kiểm lại sau cohort.
Collector đối chiếu chính frozen tree/ZIP với prepared signed harness và
actual binaries, không so live worktree đã có model COW viết thêm. Các thay đổi
model không có trong cohort và không nhận là đã được QEMU kiểm.

Freeze **455artifact, 13disk hashes**, giữ original image/NOR/journal. Source
manifest SHA `e8a9783d148a38fca1797bd58395d7a6091fb6ae204658e80cef2c625a8c2fcb`;
ZIP SHA `7c1cd2680b7290f04f354a55c3f25037171d526093e54fcaf83b41186852f607`.
Journal SHA `c8e47fab0c9a41cb8074067e22af83fb179d3a030a59898796821a36b98c1f2d`.
Evidence authoritative dưới `build/evidence/ota-post-confirm-fallback/qemu-r9/`:
`status.json`, `checkpoint.json`, `artifacts/`, `archive-audit.json`,
`transport-audit.json`, source ZIP/manifest và build-context/seal.

## Archive, dữ liệu và RAM

Audit disposable journal copy fsck exit0, SQLite quick_check ok. DB cuối
**1374/4096record, 33/128page**,135168byte, sequence1–1374, cursor0/expired0.
Còn2722record/95page; giữ rate200ms/flush100ms/retention policy10ngày.
Lineage `460098d3f603b965632a68421861258f` khớp persistent_pair; config/network/
polling/time policy/hardware/profile/identity digest giữ qua tám boot gateway.
Không có history replay consumer/ACK trong cohort này; không nhận telemetry/GI
là history ACK hoặc gọi policy10ngày là đã chạy10ngày. Không gọi factory reset.

Sampled MemAvailable thấp nhất **127008KiB**, all-process PSS lớn nhất
**82608KiB**. Service-health incidents được ghi nhận0; transport recovery1.
Số RAM chỉ là samples, không phải peak hoặc reservation production. Sau audit,
original13images/NOR/journal vẫn đúng checksum; private disk/DB copies đã xóa.

## Transport recovery ở boot cuối

Native A3 operation `309bc02aa7c38b17f6b88e6686285522` dispatch đúng1 lần.
Kênh phục hồi cùng operation; resumed process physical dispatch0,
physical_regrant=false. Auditor đối chiếu raw intent/receipt/plan/last-good,
admission/PID/boot/readback, không chỉ đếm event. Không chủ động inject lost
reply trong cohort nên không gọi đây là fault-injection coverage.

Original grant window vẫn **1000ms**. Diagnostic total1052,129ms gồm
finalization; receipt_durable979,690ms. Trace cap16/truncated, unwindingfalse.
Native final health/reader gate dùng window ban đầu; recovery chỉ đọc receipt/
good, không gia hạn hoặc cấp grant mới. Timing dùng instruction-clock QEMU,
không suy thành wall-time/realtime guarantee trên board.

## Kết luận trong phạm vi

Exact Owner hiện tại đã qua cả pre-confirm R1 và post-confirm R9 trên cùng
package R7. Gate phục hồi của baseline LAB đạt; reader-first cho COW tương lai,
physical reservation/import/selection/reset branches/GC/storage-fault matrix
vẫn cần triển khai và bằng chứng riêng. Không commit/push/CI mới, không kiểm
tunnel/board/HIL hoặc tuyên bố release production.
