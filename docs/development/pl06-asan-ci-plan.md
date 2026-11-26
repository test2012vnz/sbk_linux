# PL06 — Kế hoạch chẩn đoán lỗi ASan/UBSan trên GitHub Actions

Ngày 26/11/2026. [Run Native Linux 45744564133](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133) trên source `42382c2` có 43 lỗi ở job ASan/UBSan, gồm 40 ca C++ segfault và 3 bài tích hợp IPC thất bại. Ba job còn lại đạt. [Báo cáo publication](../releases/pl06-github.md) ghi số liệu từng job và kết quả đối chiếu trên WSL.

## Mục tiêu và phạm vi đã duyệt

Người dùng duyệt bước chẩn đoán ASan/UBSan ngày 26/11/2026.

Thu được backtrace lỗi trên Ubuntu 24.04 GitHub runner và định vị frame lỗi đầu tiên. Nhóm bị ảnh hưởng chạy qua Manager IPC, Runtime query hoặc Runtime status. Các bài codec và hai golden descriptor trên cùng job vẫn đạt. Log hiện tại không có stack trace của tiến trình segfault. Năm ca đại diện chạy đạt trên build ASan WSL hiện có. Cần bằng chứng từ môi trường CI trước khi quyết định sửa transport, build hoặc fixture.

- **File dự kiến** là `.github/workflows/native.yml` để thêm bước thu chẩn đoán sau khi test ASan/UBSan thất bại, cùng tài liệu này, báo cáo publication và `SESSION.md`. Push workflow thử lên nhánh riêng tạo từ `42382c2` trong repo private. Trên nhánh thử chỉ chạy job ASan/UBSan và nhóm IPC liên quan. Giữ kết luận của lượt CTest trên nhánh thử. Ma trận chuẩn trên `main` giữ nguyên.
- **Cách thực hiện** là lấy metadata compiler, kernel và binary cần thiết, rồi chạy lại có giới hạn một ca Manager transport và một ca Runtime query đã segfault. Ưu tiên stack trace của sanitizer. Nếu không có, dùng debugger trên đúng executable đã build để lấy backtrace khi bắt tín hiệu và phân biệt crash trong tiến trình test, worker hoặc teardown. Giữ log chẩn đoán giới hạn; dùng key lab tạm của fixture và chỉ ghi stack, không thu memory dump hay file key.
- **Tương thích** giữ wire IPC, schema, dependency pin, preset và cờ sanitizer. Phạm vi chẩn đoán không có thay đổi production binary hay dữ liệu trên đĩa. Bước chẩn đoán chạy khi job sanitizer thử nghiệm thất bại.
- **Kiểm thử** kiểm YAML và lệnh của bước chẩn đoán trước khi push, rồi dùng một run GitHub để lấy evidence trên runner. Chạy các ca liên quan khi chẩn đoán. Sau khi biết thành phần lỗi, trình phần sửa source theo file cụ thể và chỉ chạy CP0/CP1 bên liên quan trước. CP3 chốt khi Debug, Release, ASan/UBSan và TSan đều đạt trên commit sửa cuối.

Điều kiện hoàn thành bước chẩn đoán là có backtrace hoặc bằng chứng phân biệt được lỗi ở transport/dependency với điều kiện của runner, đủ để lập kế hoạch sửa. NT02 giữ ở giai đoạn thiết kế trong lúc PL06 còn lỗi CI.

## Workflow chẩn đoán

Workflow trên nhánh `codex/pl06-asan-diagnosis` chạy một job Ubuntu 24.04. `linux-asan` build các target test và lab của Manager IPC, Runtime query và Runtime status. CTest lọc ba nhóm transport và ba bài tích hợp. Khi CTest lỗi, workflow chạy lại hai ca đại diện với symbolization rồi dùng GDB lấy stack giới hạn. GDB tắt leak detection riêng cho tiến trình được debug do LeakSanitizer không hỗ trợ ptrace. Kết quả CTest dùng đầy đủ sanitizer của preset. Workflow tắt core dump và không lưu file key.

Lượt đầu [45749246715](https://github.com/test2012vnz/sbk_linux/actions/runs/45749246715) dừng trước configure do runner từ chối đọc `vm.mmap_rnd_bits`. Đây là metadata tùy chọn. Workflow ghi nhận trường này không đọc được và tiếp tục configure, build và CTest.
