# Kế hoạch OP02: journal sự kiện và cảnh báo trên host

Trạng thái: admin đã duyệt theo ủy quyền của người dùng. CP1 và CP2 fixture đã
đạt trên Ubuntu VMware. Source và fixture ở
[component Observability](../../libs/observability/README.md). [CP1 xuất chẩn đoán offline](../../tools/diagnostics/README.md)
đã có kết quả kiểm thử riêng. Phạm vi dưới đây bổ sung phần còn lại của OP02 có thể
làm độc lập với Manager, RL09 và PL10. Căn cứ backlog OP02 và chính sách SQLite,
quota và owner tại mục 8.2 và 19.3 của [roadmap](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## 1. Journal độc lập

- Thêm public header `libs/observability/include/sbk_edge/observability/event_journal.hpp`,
  `libs/observability/src/event_journal.cpp` và test trong `libs/observability/tests/`.
  API gồm mở kho, append batch và đọc trang theo sequence. Dùng C++20, một owner
  gọi tuần tự một SQLite connection. Manager sẽ sở hữu kho khi tích hợp.
- Chỉ nhận mã `source`, `event`, `severity` và mã điều kiện đối với raise/clear,
  thời gian UTC tính bằng millisecond và revision/generation tùy chọn. Kiểm kiểu và giá trị
  cả lúc ghi lẫn lúc đọc. Dữ liệu không có chỗ cho chuỗi tùy ý, payload, log thô
  hoặc credential. Dùng BLOB 8 byte theo thứ tự byte lớn trước cho revision và
  generation để giữ cả miền `uint64_t`. Sequence dùng số nguyên SQLite dương,
  tăng theo commit và không cấp lại sau retention.
- Kho SQLite riêng với application ID `0x53424F4A` (`SBOJ`) và `user_version=1`.
  Từ chối DB khác, schema phiên bản tương lai và dữ liệu không đúng kiểu. Chỉ khởi
  tạo DB mới do owner chỉ định. Xác nhận danh tính schema trước khi đặt WAL hoặc
  chạy DDL trên DB đã có. Bật WAL và `synchronous=FULL` cho fixture Linux.
- Batch tối đa 64 event, trang truy vấn tối đa 128 event. Giữ tối đa 4.096 event
  theo mặc định, có cấu hình thấp hơn để thử. Dùng sequence để bỏ event cũ, tránh
  phụ thuộc vào UTC có thể nhảy. Insert và retention cùng một transaction. Trả
  sequence nhỏ nhất còn giữ để caller nhận ra đã mất lịch sử trước cursor. Trả
  lỗi rõ cho vượt giới hạn, kho đầy, busy và lỗi I/O. Trường hợp chưa xác định
  được kết quả commit phải được phân biệt để caller đối soát trước khi retry.
- Khóa số page của DB chính theo cấu hình lab. Đặt chính sách checkpoint WAL và
  theo dõi dung lượng sidecar ở ca stress. Page cap chỉ áp dụng DB chính. Khi có
  reader ghim snapshot, SQLite có thể giữ WAL dài hơn ngưỡng checkpoint. Quota
  tổng theo volume và hành vi mất điện thuộc checkpoint tích hợp/target.

## 2. Cảnh báo baseline

- Thêm `libs/observability/include/sbk_edge/observability/alarm_filter.hpp`,
  `libs/observability/src/alarm_filter.cpp` và test trong cùng component sau khi
  journal đạt CP1. Nhận quan sát active/clear có kiểu, với tập source và điều kiện
  hữu hạn. Thời gian lấy từ monotonic clock có thể giả lập. Chỉ xác nhận chuyển
  trạng thái khi một quan sát tiếp theo xác nhận đã qua debounce. Kiểm timestamp
  lùi và giữ phân biệt quan sát thiếu với clear.
- Áp rate limit trên đường xuất chuyển trạng thái. Giữ tối đa một trạng thái chờ
  cho mỗi khóa điều kiện và số lần gộp; không tăng queue theo số đầu vào. Lần đọc
  tiếp theo có giới hạn số kết quả. Kiểm chuyển trạng thái cuối cùng còn chờ sau
  khi hết cửa sổ rate limit. Kiểm riêng burst trên một khóa và nhiều khóa.
- Tích hợp trong fixture host qua event có kiểu của journal. Acknowledgment,
  escalation, maintenance suppression và rule quyền điều khiển thuộc các phạm vi
  sau, trong đó lifecycle nâng cao theo MX05.

## 3. Build, tương thích và bằng chứng

Thêm `libs/observability/CMakeLists.txt` chạy độc lập để build thư viện và test
component. Dùng bản amalgamation SQLite 3.54.1 đã pin cho lab trong
`dependencies.lock.json`. Kiểm SHA-256 của archive trước khi giải nén, sau đó
kiểm version và source ID. Gắn SQLite vào target thử của observability, không
kéo theo thư viện IEC104 và không thay dependency lock hay CMake/CTest cấp repo.
Lệnh dự kiến khi đã có source component và thư mục input đã xác minh:

```sh
cmake -S libs/observability -B "$op02_build" \
  -DSBK_EDGE_SQLITE_AMALGAMATION_DIR="$op02_sqlite"
cmake --build "$op02_build"
ctest --test-dir "$op02_build" --output-on-failure
```

CP1 journal kiểm reopen và pagination, cơ chế retention dưới burst, revision và
generation ở biên, input enum/timestamp không hợp lệ, DB khác loại giữ nguyên byte,
và rollback khi DB chạm page cap. CP1 filter kiểm debounce, mất quan sát, clock
lùi, rate limit và bộ nhớ hữu hạn. CP2 fixture nối filter → journal → reopen.
Lưu log ngắn, commit nguồn, hash input SQLite và kết quả. Dọn đúng thư mục build,
DB, WAL/SHM và output tạm của OP02 sau khi giữ được bằng chứng.

DB v1 là kho mới, không migration hoặc đổi contract của config, OTA, IEC104,
outbox và diagnostic export. Khi có kế hoạch tích hợp Manager, cần chốt owner,
đường dẫn kho, budget và chính sách quota theo target trước khi thay các file
Manager dùng chung. CP1/CP2 fixture không thay gate đó. Cập nhật README kỹ thuật
component và thêm checkpoint riêng vào `SESSION.md` cùng lượt triển khai.
