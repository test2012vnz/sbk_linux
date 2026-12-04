# RL09 — adapter journal trên fixed slots

Ngày 04/12/2026. Thuộc ủy quyền tự động P0 đã duyệt. Kế hoạch này nối
consumer/writer native vào `RootJobRecordSession`; chưa cấp global grant,
chưa bật CLI/capability hoặc thay thế mode5 đã đo trên QEMU R2.

## Phạm vi và cách triển khai

- Thêm bounded readonly capture vào application store: một lần kiểm header
  trước/sau, đọc từng inode/envelope, không sync/fallocate. Tổng payload khai
  báo tối đa 1 MiB cho capture; giữ single-active-session hiện tại.
- Thêm optional logical-record view vào `rauc_record_publication::Publisher`.
  Default publisher/legacy giữ nguyên. Install/health/fallback journals và
  readonly inventory hợp nhất logical records với named files, từ chối tên
  trùng ngay cả khi cùng nội dung; không fallback khi adapter lỗi.
- Adapter native mới dùng pool có số slot cấu hình, tối đa126, cùng một binding
  slot. Payload chứa tên logical có độ dài và raw record tối đa4096byte; tên
  vật lý/manifest/inode không đổi sau reserve. Binding giữ actual journal
  root/owner-lock identities và UID/GID, không nhận DTO làm quyền effect.
- Validate candidate view bằng codecs/history inventory hiện có trước ghi,
  ràng buộc generation/job/release/source/target với session. Không dùng tên
  slot vật lý làm identity nghiệp vụ. Exact retry chỉ confirm cùng bytes.
- Đường protocol2 dispatch cần raw witness FD/Parent proof thật: adapter mới
  từ chối trước tạo/sửa file cho tới khi có composition riêng. Không giả lập
  witness bằng envelope, không xóa stage legacy khi dùng mapped backend.
- Ngưỡng completion kiểm actual unused extents và số slot còn trống, không
  lấy free-space count hoặc capture bytes thay capacity proof.

Files: `root_job_records.{hpp,cpp}`, publisher/native journals/inventory trong
`tests/lab`, adapter mới và regression trong target native hiện có (dùng chung
fixtures codec) cùng dependency của target trong `tests/CMakeLists.txt`;
technical component và SESSION cập nhật cùng đợt. Không migration dữ liệu
cũ tự động, không sửa R1/R2/R9 artifacts hoặc quảng bá hỗ trợ production.

## Kiểm thử và điều kiện hoàn thành checkpoint

CP0 incremental target mới; CP1 tests native install/disarm/activation1 và
health/last-good/reopen, mixed legacy, scope/duplicate/namespace/partial,
quota/capacity/lost owner và protocol2 deny-before-write. Store capture tests
kiểm bound/no-sync/revocation. Chạy UID không đặc quyền và sanitizer theo
boundary thay đổi; reuse platform strict-allocation tests nếu không sửa.
Không chạy full matrix. ARM/QEMU toàn luồng chỉ sau global native owner đã
nối đủ tài nguyên. Passing component không đóng RL09 hoặc chứng minh A/B.
