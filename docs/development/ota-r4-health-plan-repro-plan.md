# RL09 — tái hiện native health-plan của R4 trên host

Trạng thái: probe model đã chạy; R5 xác nhận lỗi nối proposal/stamp và đã
triển khai policy fallback có điều kiện theo ủy quyền tự động. CP1 đang chạy,
chưa có kết quả QEMU cho bản sửa. Các phần diagnostic dưới lưu thứ tự scope.
Đọc [audit R4](ota-install-generation-journal.md#r4-negative-và-audit-sau-compact)
và `rauc_health_plan_journal.hpp`/record/native caller trước khi làm.

Mục tiêu: dùng đúng raw journal đã freeze để gọi `prepare_native`, phân biệt
schema/reference failure với original-window trước khi tốn một cohort QEMU
mới. Không đổi health/reader gate, cap deadline/quota hoặc regrant operation.

Phạm vi đầu tiên là probe C++ và runner trong
`build/evidence/ota-post-confirm-fallback/r4-repro/`. Dùng compiler/flags/link
closure của target `sbk-edge-root-reader-source-tests` trong Debug cache đã
xác minh, không sửa CMake/dependency và không rebuild toàn suite. Probe chạy
trên bản sao root JSON bảo vệ/lease riêng trong `/var/tmp`; chỉ đọc actual
regular NOR image để lấy preimage, không mở MTD/block host hoặc đổi R4 image.

Expected after stamp là **đề xuất**, không physical readback: raw after hash
lấy từ durable intent, canonical stable hash/counter/order/health marker tính
độc lập từ actual before và action. Output phải ghi không có physical effect.
Đối chiếu pending intent trước hash; mọi file/reference được journal parser
hiện có kiểm như native caller. Ghi kết quả/error cụ thể của snapshot,
model make và prepare, cùng CPU/wall time host nhưng không coi đó là timing
QEMU/board. Probe có thể tạo plan trên bản sao, không có grant/RAUC dispatch.

Nếu model fail: thêm regression tổng quát vào unit target và sửa đúng helper
liên quan, technical đi cùng. Nếu model pass: instrument bounded diagnostics
cho các bước native capture/reader gate/intent/plan trong original window và
chọn tối ưu từ phép đo. Mỗi scope source bổ sung phải được nêu trước khi sửa;
standing autonomous approval áp dụng. Không quyết định tăng thời hạn hoặc
nới archive health chỉ từ host probe pass.

Tương thích: giai đoạn diagnostic không đổi API/schema/wire/data. Không thay
nguồn/binary của frozen R4. CP0 compile/run probe + source/record hashes; dùng
lại C++ checkpoint trước vì product source chưa đổi. Chỉ chạy regression/
sanitizer bị ảnh hưởng sau khi có sửa source. Cập nhật technical/SESSION tại
checkpoint, giữ RL09 mở và không tự commit/push.

## Kết quả probe và scope tiếp theo

Probe Debug đã make/publish/load plan đúng từ **35 raw record** R4 trên bản
sao có lease riêng. Hash NOR và source records không đổi. Host elapsed toàn
probe 108,734 ms; đây không là timing QEMU hoặc bằng chứng physical effect.
Evidence `build/evidence/ota-post-confirm-fallback/r4-repro/`.

Scope source bổ sung theo ủy quyền tự động, trước khi chỉnh sửa:

1. `tests/lab/rauc_health_plan_journal.hpp`: `prepare_native` dùng lại một fresh
   history snapshot cho make/binding/revision trước mutation, qua private
   overload. Public `prepare` vẫn tự capture mới; không nhận snapshot authority
   từ caller, không cache qua operation hoặc bỏ raw file/reference checks.
2. `tests/lab/rauc_health_owner_lab.cpp`: trace tối đa 16 mốc bằng in-memory
   monotonic stamps cho reader gate/refresh/intent/plan/final grant. Chỉ emit
   một diagnostic bounded sau khi call thành công hoặc unwind, tránh log I/O
   trong original operation window. Giữ request issued/deadline và operation
   ID để thấy nơi hết thời gian; diagnostic không có authority hoặc secret.
3. Cập nhật technical/SESSION cùng code. Không API/schema/wire/dependency hoặc
   journal format/migration mới. Chưa sửa policy quota hoặc readiness archive.

CP0/CP1: incremental Debug/ASan đúng source tests và Owner; chạy existing
197 source/journal case, Owner contract và raw probe, đối chiếu plan/record
bytes không đổi. Cross-build Owner bị ảnh hưởng; chỉ refresh helper nào có
dependency thực sự pending. Không full project matrix/TSan khi không đổi
concurrency. Sau checkpoint và phép đo mới mới quyết định cohort QEMU kế;
không coi optimization hoặc host pass là fallback QEMU đã đạt.

Sau component checkpoint đạt, chạy cohort R5 mới theo nguyên 11 boot/256 MiB/
hai NIC và package R3. Chỉ Owner/helper có dependency thật được rebuild/đo lại;
kiểm no-pending cả nhóm trước đóng gói. Freeze source và mọi artifact theo R4,
không đổi deadline, archive fixture hoặc readiness. Đọc timing event ở boot
fallback nếu lỗi lặp; dừng phân tích ở actual terminal result, không resume
R4 hoặc tự nhận thành công vì host pass. Giữ tối thiểu 6 GiB ổ C trước chạy.

## Scope sửa thứ tự boot sau xác nhận R5

R5 có timing unwind tại prepare_health, trước plan durable. Audit proposal R4
đã khôi phục đúng hash `intent.after` bằng semantics fw_setenv chuyển key bị
đổi xuống cuối: thứ tự vẫn A B. healthy_boot_state mặc định cố ý giữ order,
nhưng stamp(after,{B}) đòi B A. Probe trước chỉ kiểm journal với canonical
after tự giả định B A; không đại diện proposal thật. Giữ kết quả đó như
model-only evidence và bổ sung đính chính, không coi nó là phủ kín native path.

Kết thúc có kiểm soát R5 đang pending để không đợi timeout/quota thứ cấp:
verify exact launcher/child/cohort PID trước SIGTERM vào launcher; freeze
actual terminal status, source/archive/images và record nguyên nhân early-stop.
Không gọi cohort pass hoặc natural-timeout, không sửa image hoặc resume R5.

Sau freeze mới sửa source, theo standing autonomous approval:

1. `rauc_confirmation_scope.hpp`: enum policy đóng, mặc định preserve. Nhánh
   promote-exhausted-fallback chỉ đưa current slot lên đầu nếu peer counter=0;
   reset current counter=3, giữ mọi biến/counter khác. Legacy/pending trial
   vẫn giữ boot order như contract trước.
2. `rauc_health_native.hpp`: chọn policy từ current-boot native fallback
   observation đã kiểm, không từ request boolean. Dùng policy cho expected
   proposal. `rauc_effect_instance.hpp` nhận policy cùng mark_scoped; Owner
   truyền policy native để guard và stamper dùng cùng trạng thái được phép.
3. Unit scope + source/journal regression cho cả A/B, peer chưa exhausted,
   unchanged unrelated vars và chuỗi helper→actual NOR stamp; bản cũ phải
   tái hiện primary-scope failure, policy fallback mới tạo stamp hợp lệ.
4. Timing diagnostic thêm total elapsed/entry monotonic độc lập cap16 để
   phân biệt request-queue delay và độ dài call; không quyết định grant.
   Technical/SESSION đính chính probe và ghi actual evidence cùng cohort.

Không đổi record/schema/note, deadline, health/quota, file format hoặc migration;
chỉ scope order của confirmed fallback có exhausted peer. CP0/CP1 gom Debug/
ASan source + confirmation scope targets và Owner/effect contract theo closure;
ARM gom các helper có header dependency pending. Sau pass chạy fresh R6 đủ
11 boot, 256 MiB/hai NIC, package giữ nguyên, không regrant old R4/R5 intent.
