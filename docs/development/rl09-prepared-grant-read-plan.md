# RL09 — giảm đọc lặp sau khi ghi plan

Trạng thái 07/12/2026: Admin Coordinator đã duyệt triển khai r14 trong phạm vi read phase và timing theo ủy quyền người dùng. [Bằng chứng r13](../../build/evidence/rl09-vmware-r13-20261207/summary.md).

## Mục tiêu

R13 đã qua boot, cài ảnh ký, activation và bootstrap health. Trong request 1.000 ms, Root vào sau 24 ms, ghi intent tại 451,683 ms và plan tại 848,190 ms tính từ lúc vào. Lần kiểm prepared grant bắt đầu tại 856,876 ms, kiểm reader xong tại 888,148 ms và unwind tại 988,758 ms. Serial chưa phân biệt chính xác bước kiểm capacity, channel hoặc native health sau reader. Offline readback cho thấy head revision 4 có đúng một admission, intent và plan, chưa có receipt, outcome hay last-good. NOR còn `B_LEFT=0` và chưa có marker. Không khởi động lại cohort này.

## Phạm vi và cách thực hiện

1. `tests/lab/rauc_health_owner_lab.cpp`, `tests/lab/rauc_effect_instance.hpp`, `tests/lab/boot_effect_support.hpp`: bổ sung timing hữu hạn cho các bước đọc capacity, channel, refresh native health, Main identity, gửi grant và NOR readback. Trace dùng phase, thời gian và trạng thái deadline/stop, không in payload hoặc credentials. Ghi riêng kết quả preflight và prepared grant. Giữ lại lúc tạo request, deadline Main, freshness, pidfd, stop, authenticated transport và thứ tự kiểm.
2. `tests/lab/rauc_health_window.hpp`, `tests/lab/rauc_health_native.hpp`, `tests/lab/rauc_health_owner_lab.cpp`: chỉ trong rolling foreground, dùng một read phase nội bộ sau khi plan đã durable để tính reader facts và kiểm operation/capacity từ cùng selected head. Phase do publisher tạo dưới owner lock và operation gốc. Giữ revision, digest và immutable verified snapshot, không nhận snapshot từ caller, không dùng lại preflight hoặc cache qua mutation/scope. Đối chiếu exact operation, intent, plan, slot, revision và khả năng ghi receipt/last-good; nếu plan thiếu/sai hoặc có terminal thì từ chối. Xác minh lại inode/extent, active head và bank digest ở cut cuối trước cấp grant, cùng protected source, reader floor, native health, boot/pair, policy, preimage, Main/pidfd và deadline gốc. Lỗi hay hết hạn thì fail closed. Loại những lần đọc lại đúng bank trong cùng phase khi đang dùng cùng view dưới cùng owner lock. Publisher, API và semantics của Profile3, compaction và fallback giữ nguyên.
3. Cùng phạm vi, đo `publish()` và `prepare_native()` để xác định các cặp gọi `logical_records()`/`snapshot()` hoặc inventory/capacity đọc cùng head. Chỉ hợp nhất khi toàn bộ điều kiện trên dữ liệu vẫn được đánh giá, phase không vượt qua write, và full authorization/source ở pre-stage và pre-exchange vẫn còn. Không lấy cache thay kiểm preimage/binding/candidate ngay exchange. Không gộp hoặc đổi format hai record durable intent và plan.
4. Cả effect và đường thành công hiện tại vẫn chịu cùng deadline. Nếu biên đo thực tế không đủ ghi receipt/last-good, ghi lại mốc grant, whole-sector readback và xem kết quả reconcile. Thiết kế quyền ghi hậu kỳ riêng sẽ cần kế hoạch và duyệt bổ sung. Chưa đổi thời hạn, semantics dispatch, chính sách retry, nguồn health, schema hoặc migration.

## Kiểm thử và điều kiện nghiệm thu

- CP0 đo số lần đọc/capture cùng revision và timing của từng bước sau plan. CP1 Ubuntu VMware x86_64/ext4 kiểm đường dương đọc và cấp quyền dưới original window, plan thiếu, intent/plan sai operation, terminal có sẵn, đổi head hoặc bank trong read phase, reader/policy/binding bị đổi, requester chết và expiry/stop ngay trước grant. Các ca lỗi phải có 0 dispatch và giữ NOR preimage. Native cũng chạy lại đường indeterminate sau effect, reopen và không replay, cùng append/compaction và Profile3.
- Đối chiếu source closure Windows/native/ARM trước ký r14. Fresh cohort chạy tuần tự startup → signed install → slot B confirm. Chỉ tính đạt khi có intent+plan durable trước grant, đúng whole-sector NOR readback, receipt, Main `receipt_verified`, last-good và source release. Xong mới chạy cold reopen và fallback. Lưu serial, status, hash và readback trước dọn từng checkpoint.
- RL09 còn cần xác minh dữ liệu service đã ghi trước OTA qua confirm/rollback, tương thích reader và vòng signed job 5 với rollover/quota/GC trên môi trường boot. Native đã có bằng chứng riêng cho Manager rollover và bảo toàn phiên bản; không dùng để thay bằng chứng A/B.

## CP1 sau cold reopen r22 — kiểm capacity cùng bước append plan

R22 đã khôi phục `archive_ready`, boot B và gửi yêu cầu confirm. Plan mất
417 ms từ lúc vào đến khi durable. Trong đó bước ghi từ trước khi gọi store
đến directory sync mất 176 ms. Lần kiểm foreground cuối hết hạn ở
`boot_capture` khi quá deadline 35 ms. Cả `selected_revalidated` và `sent`
đều vắng, và ảnh offline cho thấy NOR chỉ đổi boot counter. R21 target có
`selected_revalidated` ở 948 ms và một lần `sent` ở 951 ms. Hai trace dùng
cùng cửa sổ Main 1.000 ms. [Terminal r22](../../build/evidence/rl09-vmware-release-proof-20261207/r22-terminal-evidence.tar),
[target r21](../../build/evidence/rl09-vmware-release-proof-20261207/r21-target-health-evidence.tar).

CP0 đo thử kiểm 1.024.000 byte padding. Native VMware giảm trung vị từ
204 xuống 12 µs mỗi lần. ARM64 Cortex-A53 user-mode giảm từ 1,31 xuống
0,55 ms. Kết quả chỉ đo phép so byte, chưa đo guest và chưa đủ giải thích
khoảng chênh 103 ms tại plan durable giữa r21 và r22. Giữ nguyên code
padding. [Bằng chứng CP0](../../build/evidence/rl09-vmware-release-proof-20261207/padding-cp0-evidence.tar).

`Journal::prepare` hiện gọi `check_health_completion_capacity` rồi mới
`publish`. Rolling Publisher kiểm selected snapshot và full foreground
authorization ở lệnh capacity, sau đó lặp lại tại đầu `publish`. Đề xuất
thêm phương thức nội bộ ở LAB nối hai thao tác cho plan mới. Các tệp dự kiến
gồm `rauc_health_plan_journal.hpp`, `rauc_record_publication.hpp`,
`rauc_health_window.hpp` và regression `rauc_install_record_test.cpp`.
Publisher kiểm capacity từ cùng `Verified` mà nó dùng để tạo successor.
`publish_guarded` vẫn kiểm expected head trước stage, exact head/bank, root,
inode/extents và binding ngay trước exchange. Full foreground authorization
trước stage và ngay trước exchange vẫn kiểm readers, policy, metadata,
activation, boot/NOR, signed slot pair và original window. Kiểm chính xác
source, requester và preimage trước RAUC grant giữ nguyên. Mỗi write kết thúc
read phase. Plan vẫn là record durable riêng sau intent. Đường đã có plan,
Profile3, fallback và settlement giữ đường hiện tại. Nếu không chứng minh
được same-head capacity tại lần append thì giữ kiểm cũ.

CP0 đo số lần đọc selected và thời gian của capacity, stage, exchange và
grant trong cùng request. CP1 kiểm đường dương cùng matched intent/plan,
capacity cạn, plan trùng và sai bytes, đổi head/bank/metadata/readers, stop
hoặc expiry ở trước stage và ở cut bank/head-stage. Mỗi ca bị chặn giữ head
và NOR preimage, 0 dispatch. Giữ ca after-exchange indeterminate và reopen
để chứng minh receipt/last-good không replay. Đối chiếu byte format và chạy
lại đường Profile3, fallback và settlement. Nếu signed helper đổi, đối chiếu
native/ARM64 rồi ký cohort mới. Nghiệm thu chỉ khi cold reopen thực vượt qua
grant, durable receipt và source release trong budget gốc.

Người dùng duyệt phạm vi ngày 08/12/2026. Rolling Publisher dùng cùng
snapshot `Verified` để kiểm chỗ trống và soạn record plan mới. Native CP1
trên Ubuntu VMware đạt 110/110. Hồi quy xác nhận append plan còn hai lần
kiểm quyền đầy đủ, tại trước stage và trước exchange, thay cho ba lần trước
đó. Ca lỗi ở hai điểm sync của plan giữ nguyên head đã chọn. CP1 cũng build
lại Root health helper và chạy các hồi quy fixed-health, prepared grant và
settlement. Tốc độ và kết quả cold reopen thực vẫn cần xác nhận trên một
cohort mới. [Bằng chứng CP1](../../build/evidence/rl09-vmware-release-proof-20261207/r22-cold-plan-native-cp1-evidence.tar).

R25 đã qua signed install, target confirmation và cold reopen B1 trên fork
riêng. Main ghi `receipt_verified` sau một confirm trong lượt cold, Root
đối chiếu source release, và readback xác nhận bốn hàng IEC104 cùng polling,
time và credential. Kết quả lưu theo đúng report và serial của cohort.
[Cold reopen r25](../../build/evidence/rl09-vmware-release-proof-20261207/r25-cold-evidence.tar).
