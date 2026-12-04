# Confirmation admission với full window

Đã triển khai opt-in trong `ConfirmationOwner`, native update CLI và Root
generation launcher. Chưa có QEMU pass của thay đổi này; R6 là negative
evidence dẫn tới scope, không dùng lại old operation để thử bản sửa.

## Contract và ownership

`ConfirmationOptions.require_full_confirm_window` mặc định false, giữ hành vi
clip operation window theo expiry của health proof. Khi true, owner vẫn ghi
intent và kiểm backend binding/receipt/pending như trước. Sau các I/O đó,
owner tạo `UpdateWindow` từ clock mới và health.valid_until; chỉ dispatch
confirm nếu deadline-issued đủ `operation_budget_ms`. Thiếu thì trả
waiting_health/health_wait dù proof vẫn eligible; không tăng confirm_calls,
đặt effect backoff hoặc gọi backend. Probation/operation đã lưu không reset;
proof mới được kiểm sequence/clock/gap/age/continuity như trước.

Pending hoặc receipt từ backend được xử lý trước gate này. Không tạo operation
mới hoặc gia hạn request đã dispatch. Cancel, trial deadline, lost input và
rollback tiếp tục policy hiện hữu. Full budget chỉ là điều kiện admission,
không phải đảm bảo CPU/I/O hoặc bỏ native checks; Root/guard vẫn kiểm original
deadline trước physical grant/erase. Không giảm readiness hoặc dùng proof cũ
qua lỗi transport. Cadence/max-age/max-gap phải đủ chứa budget để policy có
thể tiến triển; nếu không, trial/cancel vẫn bound thời gian chờ.

Native CLI nhận exact `--require-full-confirm-window`, có thể đi cùng
`--operation-budget-ms=N` và `--enroll`; duplicate/valued/unknown option bị
reject. Mặc định không bật. Root generation launcher thêm literal flag cùng
fixed 1000-ms budget khi exec child unprivileged; CLI/request không cho client
đổi Root policy. Mode khác không tự bật flag hoặc thay max1000ms.

Append field giữ source aggregate defaults nhưng đổi struct C++ ABI: build/
link lại mọi consumer liên quan trong cùng release, không trộn object cũ.
IPC confirmation version/keys, Root journal/reader note và persistent schema
không đổi; không migration. Full system artifact phải chứa Root launcher và
updater tương ứng; không gắn updater mới vào metadata/package cũ.

## Bằng chứng R6 và kiểm thử

R6 natural exit1 sau 1211,511s, tám boot raw-audit. Request window438ms,
Root vào còn437ms; plan durable sau457,420ms, unwind466,193ms. Quiescent
private-copy audit: plan có, receipt không, NOR khớp before/không khớp after.
DB ok,897/1024sample. Order fix đã tới durable plan; lần này là window clipped,
không phải bằng chứng erase hoặc lỗi quota. Frozen source79/293artifact/13
disk hash tại `build/evidence/ota-post-confirm-fallback/qemu-r6/`.

Unit mới kiểm slow inspect và intent I/O khi proof vẫn eligible nhưng thiếu
full window; fresh proof giữ cùng operation và không lặp probation. Giữ ca
default cho clipped-live window và pending không regrant. Process channel
kiểm full original budget cùng slow-valid reply600ms và malformed flags.
CP1 Debug và ASan/UBSan đều đạt38 owner/clock case cùng4 process contract
groups. Dependency gate phát hiện hai test consumer cần link lại static Core,
nên đã kiểm lại journal198/scope11 trên binary vừa link, thay vì reuse cũ:
tổng **247 case mỗi variant**. ARM consumer/helper group build/no-pending đạt;
evidence `full-window/checkpoint.json`, không full matrix/TSan.

Đã tạo package R7 riêng, SHA
`33738792379dee4556debc406c4f9723659a4716a233acb4aeb7fe255b558a94`,
updater stripped SHA `78c203bea7653c2ae5e7673714b5e22959d33cd84d9e3a805fc96c7fffa62388`;
ba application và mọi closure file khác giữ nguyên, package R3 không đổi.
Preparation đầu dừng do giả định updater phải nằm trong boot.files; schema
thực đặt executable trong applications/closure, còn boot.files là support
runtime/harness. Đã sửa assertion theo schema và kiểm lại unpublished stage,
install artifact/hash trước publish manifest; không sửa package đã dùng bởi
R6 hoặc dùng incomplete metadata làm input QEMU.

R7 đã live trên fresh images, Owner SHA
`f17cc37a3fc71f2460d435dba8da0eecbeae08565ad2508db55f3c4bc764d61c`,
notev6/chín format giữ nguyên. Source manifest
`69dbe628f3e8df4d75aeb8affdc623b61a4b7bd2aab7288f2234b6fa7e118a34`;
R7 đã natural exit1/1492,210s: fallback source health776,322ms và cold source
926,784ms đều nhận full1000ms, không unwind. Cold source đã commit g2r4;
chín boot raw-audit, chưa đủ11 vì quota archive1024record chạm trần trước
install A3. Đây là lỗi budget fixture riêng, không lý do tăng1000ms hoặc
bỏ native gate. Frozen337artifact/13diskhash/source82 ởqemu-r7. Xem
[budget archive](ota-fallback-archive-budget-plan.md). Chưa nghiệm thu
board/HIL hoặc tunnel, chưa đóng RL09/P0.

## R8 đã xác minh end-to-end

R8 đạt đủ11boot/7native confirmation, full original window giữ1000ms. Fallback
793,065ms/cold source923,111ms; A3 total1065,532ms gồm finalization, receipt
durable ở+994,602ms và tracecap16. Return sau window cùng một bounded transport
recovery đã được ghi nhận, đọc lại cùng receipt/operation, không physical regrant.
Không tăng deadline hoặc dùng fresh last-good window để cấp effect lần hai.
Xem [checkpoint](ota-post-confirm-fallback-qemu-checkpoint.md) để phân biệt
grant deadline, diagnostic return latency và readback recovery. R8/DB audit
đạt không đóng các gate reader-first/COW/GC hoặc toàn bộ RL09.
