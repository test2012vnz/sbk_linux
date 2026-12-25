# Observability

## OP02 trên Linux host

Component gồm `EventJournal` và `AlarmFilter`. [Gói xuất chẩn đoán offline](../../tools/diagnostics/README.md)
là entry point riêng. Hai thư viện đã được tích hợp opt-in vào Manager lab;
[contract của owner](../../apps/manager/observability/README.md) quy định nguồn
sự kiện, private directory, worker, UTC và reset lifecycle. Default vẫn OFF.

### EventJournal

Một owner gọi API tuần tự từ ngoài control loop. Truyền đường dẫn tuyệt đối nằm
trong thư mục riêng của owner. `create_new` yêu cầu file chưa tồn tại và tạo với
quyền `0600`. `open_existing` yêu cầu DB có sẵn. File phải là file thường. DB v1
dùng application ID `SBOJ`, `user_version=1`, bảng `STRICT`, SQLite WAL và
`synchronous=FULL`. Schema của DB khác hoặc phiên bản chưa hỗ trợ bị từ chối.
Lỗi tạo kho có thể để lại file của lần tạo chưa hoàn thành. Kiểm nguyên nhân
trước khi bỏ đúng file đó và tạo lại.

`append` nhận từ 1 đến 64 event và không vượt cấu hình retention. Bản ghi lưu
source, code, severity, millisecond UTC không âm và revision/generation dương
tùy chọn. Bản ghi raise/clear giữ mã điều kiện cảnh báo để phân biệt các điều
kiện từ cùng một nguồn. Các kiểu này có danh sách giá trị hữu hạn. API và DB
không có cột nội dung tùy ý. Revision/generation lưu BLOB 8 byte theo thứ tự
byte lớn trước và đọc lại đủ miền `uint64_t` cho giá trị có mặt.

Ghi batch và xóa phần lịch sử vượt hạn diễn ra trong một transaction. Giữ tối
đa 4.096 event theo sequence tăng dần, kể cả khi UTC lùi. `read_after` trả tối
đa 128 event, không gồm cursor đã truyền. `first_available_sequence`,
`truncated_before` và `has_more` cho phép phát hiện lịch sử bị cắt và đọc trang
tiếp. Receipt chỉ điền sau commit thành công. `commit_unknown` đóng handle để
caller mở lại và đối soát. Caller không tự gửi lại batch khi chưa biết commit
trước đã xảy ra hay chưa.

Cap tối đa 1.024 page × 4.096 byte áp dụng cho DB chính. Fixture dùng locking
mode exclusive, một connection và checkpoint WAL mỗi 64 frame. `journal_size_limit`
256 KiB là mục tiêu thu gọn sau khi WAL được reset. Các cap này không phải
hard quota tổng DB/WAL/SHM. Fixture tích hợp đã kiểm filesystem ext4 riêng,
hết block và mở lại trên host/ARM-QEMU; layout/quota production thuộc cấu hình
triển khai riêng, xem contract Manager.

### AlarmFilter

Caller tuần tự cung cấp timestamp monotonic millisecond từ cùng clock. Điều
kiện active/clear cần quan sát xác nhận lặp lại sau thời gian debounce. Quan sát
`unavailable` hủy candidate, giữ trạng thái ổn định đã xác nhận và không tự clear.
Timestamp lùi trả lỗi, giữ nguyên candidate. Mặc định lab là debounce 250 ms và
khoảng xuất tối thiểu 100 ms. Có thể truyền cấu hình khác cho fixture.

Tối đa 15 khóa cố định từ tổ hợp source và điều kiện. Mỗi khóa giữ tối đa một
trạng thái chờ mới nhất và `drain` lấy tối đa một transition mỗi khoảng xuất,
theo vòng giữa các khóa. `coalesced_transitions()` đếm lần trạng thái chờ bị thay
trước khi xuất. Không có queue tăng theo số event. `drain` giao transition cho
caller. Chính sách giữ và đối soát transition khi journal ghi lỗi thuộc owner
tích hợp. Baseline này không cài đặt acknowledgment, escalation hoặc suppression
của MX05.

Observation có thể kèm UTC millisecond và revision/generation dương đã xác minh.
Filter sao chép context của lần quan sát **xác nhận** chuyển trạng thái vào
transition, nên rate limit không lấy nhầm phiên bản ở lần đọc muộn hơn.
`has_pending()` báo trạng thái ổn định chưa drain để owner giữ ngân sách dừng;
gọi `drain` chỉ khi owner có slot giữ transition đến kết quả ghi. Trường context
để trống vẫn được chấp nhận cho các fixture cũ; adapter ghi journal phải có UTC
trusted và version phù hợp. Không đổi schema EventJournal v1.

### Build và test độc lập

Trên Linux, kiểm SHA-256 archive SQLite theo `dependencies.lock.json` trước khi
giải nén. Trỏ CMake vào thư mục chứa `sqlite3.c` và `sqlite3.h` vừa xác minh.
CMake tiếp tục kiểm SQLite version và source ID từ lock file.

```sh
cmake -S libs/observability -B "$op02_build" \
  -DSBK_EDGE_SQLITE_AMALGAMATION_DIR="$op02_sqlite"
cmake --build "$op02_build" -j2
ctest --test-dir "$op02_build" --output-on-failure
```

Khi được thêm vào root build, library và fixture test nhận warning/sanitizer
policy từ `sbk_edge_build_options`. SQLite upstream nhận riêng cờ ASan/UBSan
hoặc TSan khi variant root bật chúng, kèm link runtime cần thiết; không áp
warning policy handwritten lên amalgamation. Standalone vẫn dùng flags
compiler/linker tường minh của caller. Các optional context bỏ trống trong
fixture alarm được khởi tạo `{}` để giữ semantics unavailable/không có
revision và compile với warnings-as-errors; public header/schema không đổi.

Ngày 08/12/2026, OP02 backend baseline đã nghiệm thu native và ARM/QEMU.
Gate TSan bổ sung dùng Clang19.1.1 riêng, đạt 15/15 ca Manager theo hai nhóm
11 + 4; hai process fixture có 14 ca Python được kiểm thêm với nơi lưu
race report nằm ngoài thư mục tạm của fixture. Không có finding trong phạm vi
đã chạy. [Nghiệm thu](../../build/evidence/op02-tsan-20261208-r1/summary.json)
ghi provenance và kết quả Release/ASan/QEMU/diagnostic được dùng lại theo hash.

## Lõi vòng đời cảnh báo MX05

`AlarmLifecycle` là evaluator C++ chạy trong bộ nhớ với một caller tuần
tự. Mỗi rule có ngưỡng cao/thấp, delay riêng cho mở và hết, tuổi mẫu tối
đa và giới hạn gián đoạn. Hai mẫu phân biệt phải thỏa điều kiện qua đủ
delay monotonic. `good` hữu hạn mới được xét ngưỡng. Mẫu trùng, phiên
nguồn cũ, mẫu hết tuổi hoặc gián đoạn có kiểm tra riêng để giữ trạng thái
đã xác nhận. Dải giữa hai ngưỡng giữ occurrence đang mở.

Một evaluator giữ tối đa 16 rule và một occurrence đang mở mỗi rule.
ID tăng trong vòng đời evaluator. ACK nhận actor đã được caller xác
thực/ủy quyền và chỉ áp dụng đúng occurrence còn mở. ACK lặp giữ actor
và thời điểm đầu. Khi clear hoặc thay/xóa rule, event trả về chứa
occurrence và ACK đã có. Event do caller nhận, lõi giữ trạng thái hiện tại.
Maintenance hủy delay và giữ occurrence. ACK hợp lệ vẫn được xử lý.

Target `sbk_edge_alarm_lifecycle` độc lập với SQLite. CP0–CP1 kiểm bằng
đồng hồ và dữ liệu giả lập trên native Ubuntu VMware. Việc chọn schema,
lưu bền, phục hồi sau restart và tích hợp Manager/Runtime thuộc đợt sau.
[Contract và checkpoint MX05](../../docs/development/mx05-alarm-lifecycle-plan.md).
