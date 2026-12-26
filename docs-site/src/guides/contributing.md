# Quy trình đóng góp

::: info Sau khi đọc
Bạn sẽ biết cách chuẩn bị một thay đổi để người khác kiểm được scope, lệnh chạy và bằng chứng. Quy trình dưới đây theo `AGENTS.md` ở root checkout.
:::

1. Đọc mục roadmap, source hiện tại, tài liệu component và checkpoint gần nhất. Xem `AGENTS.md` bổ sung trong vùng mình định sửa nếu có.
2. Ghi mục tiêu, file và phạm vi, tương thích/migration và cách kiểm thử. Chờ người dùng xác nhận **duyệt** đúng phạm vi trước khi sửa source, test, schema, script hay file build liên quan.
3. Thực hiện trong vùng đã duyệt, giữ một owner cho mỗi trạng thái hay tài nguyên. Chọn fixture nhỏ tái hiện đúng hành vi thay đổi.
4. Chạy checkpoint phù hợp, từ build tăng dần và test mục tiêu đến tích hợp hoặc ma trận chất lượng. Ghi lệnh, source/input, kết quả và phần còn mở theo từng môi trường.
5. Đồng bộ tài liệu kỹ thuật và cập nhật `SESSION.md` ngay khi xong mỗi bước hoặc phát sinh vướng mắc. Nếu giao việc có quy định về file bàn giao riêng để tránh xung đột, ghi tại nơi được giao.
6. Giữ bằng chứng và cache còn dùng. Xác minh đường dẫn rồi dọn file tạm, output bỏ dở do lượt chạy tạo. Khi commit trong checkout chia sẻ, chỉ stage file thuộc phạm vi công việc.

**Ví dụ.** Khi sửa scanner, bắt đầu ở nhóm test `sbk-edge-commissioning-tests` trong `tests/CMakeLists.txt` và tài liệu `docs/development/op06-mx01-commissioning.md`. Giữ số ca và loại môi trường đã kiểm trong báo cáo.

## Đọc tiếp

Dùng [danh mục tài liệu gốc](./docs-catalog.md) để tìm contract hoặc biên bản theo chủ đề.
