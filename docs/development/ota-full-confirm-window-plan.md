# RL09 — chờ đủ window trước confirmation

Trạng thái: scope bổ sung theo ủy quyền tự động, trình trước sửa source.
R6 đã terminal exit1 sau 1.211,511 s, tám boot qua raw audit. Source79,
293 artifact và 13 disk hash đã freeze; không còn QEMU sống của R6.

## Bằng chứng và mục tiêu

Order fix đã đi qua native hook và tạo durable plan. Nhưng Main gửi request
issued34014/deadline34452, chỉ 438 ms vì health gate Main còn dùng proof cũ.
Root vào ở34015 (còn437ms), plan durable ở +457,420ms, unwind +466,193ms.
Quiescent audit thấy plan có, receipt không có, actual NOR=before và không
khớp after. DB quick_check ok, 897/1024 sample: quota chưa đầy, không là nguyên
nhân của failure này. Giữ negative cohort, không resume/regrant old operation.

Mục tiêu: generation confirmation chỉ dispatch khi health proof còn đủ toàn
bộ operation_budget đã cấu hình. Chờ proof mới **trước dispatch**, không tăng
max1000ms, gia hạn request đã phát hành hoặc bỏ freshness/Root grant checks.

## Phạm vi và cách triển khai

1. Public `ConfirmationOptions` trong `libs/update/include/.../confirmation_owner.hpp`
   thêm `require_full_confirm_window=false` ở cuối. Default giữ clip theo
   health expiry như trước. Trong `confirmation_owner.cpp`, sau durable intent
   và fresh backend inspect, tạo window như cũ rồi kiểm deadline-issued bằng
   configured budget nếu opt-in. Thiếu thì waiting_health/health_wait, không
   action_time, tăng confirm_calls hoặc gọi backend. Giữ cùng durable operation;
   proof mới không cần lặp probation nếu continuity vẫn hợp lệ. Pending/receipt
   được xử lý trước gate, không phát lại operation đã dispatch.
2. Native CLI `apps/update-agent/lab_main.cpp` nhận exact flag
   `--require-full-confirm-window`, duplicate/unknown bị reject; tối đa ba
   native options (enroll/budget/full). Root `updater_role` chỉ thêm literal flag
   cho generation mode có fixed budget1000. Các mode/legacy CLI khác giữ default.
   Không để request client chọn Root policy hoặc đổi original window.
3. Unit owner có slow inspect và intent I/O vẫn eligible nhưng thiếu full
   budget; no dispatch, sau fresh proof giữ operation/probation và dispatch đúng
   full budget. Có default clipped-compat và pending không regrant. Process
   confirmation channel kiểm opt-in cùng slow-valid reply và parser flags.
4. Technical/SESSION đồng bộ. Sau CP1 tạo package ARM mới thay updater đúng
   byte/hash; đo actual Owner và helper closure, không gán binary mới vào package
   cũ. Fresh R7 đủ11boot256MiB/hai WAN-LAN NIC, không resume R6.

Tương thích: append field giữ source aggregate defaults, nhưng struct C++ ABI
thay đổi nên rebuild/link toàn bộ consumer liên quan trong cùng release.
Không trộn object cũ. IPC/record/reader-note/schema persistent không đổi; không
migration hoặc đổi Root permit deadline. Thời gian chờ bị bound bởi trial
deadline/cancel/freshness hiện hữu. Policy cần report cadence/age/gap đủ chứa
full budget, không giữ proof cũ khi input mất hoặc hạ readiness.

CP0/CP1 gom một incremental build mỗi variant cho owner tests, updater và
Root helpers bị ảnh hưởng; Debug+ASan/UBSan tests/confirmation process/file
backend/Owner contract; ARM consumer/helper group + application no-pending.
Reuse source/journal198 và scope11 khi source/flags liên quan không đổi,
không full matrix/TSan vì không đổi concurrency. Chỉ source thật sự pending
mới rebuild. Ghi kết quả actual trước R7, không coi component pass là target
confirmation/replay hoặc RL09 đã chốt. Tunnel/board/HIL vẫn để sau.

Kiểm no-pending sau CP1 phát hiện đúng hai test consumer source/scope cần
link lại do static Core dependency đổi, nên reuse gate không đạt. Chạy lại
hai component198+11 mỗi Debug/ASan sau incremental link (không compile nguồn
không đổi), giữ kết quả38owner/4contracts đã đạt. Evidence
`full-window/*-linked-build.log` và `*-linked-*`; không full matrix.
