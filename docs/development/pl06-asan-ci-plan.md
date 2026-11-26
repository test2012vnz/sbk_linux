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

## Kết quả chẩn đoán

[Run 45749486081](https://github.com/test2012vnz/sbk_linux/actions/runs/45749486081) chạy commit `b47e71a` trên Ubuntu 24.04 x86-64, GCC 13.3.0, Linux `7.0.0-1017-azure`, CPU AMD EPYC 9V74 có AVX-512F. Configure và build đạt. CTest chạy 49 ca theo preset gốc trong 40,63 giây, 6 đạt và 43 lỗi. Tập ca lỗi trùng run `42382c2`. Hai ca đại diện chạy trực tiếp kết thúc với status 139.

Trong cả hai ca, GDB bắt SIGSEGV ở luồng `ZMQbg/IO/0` khi ZeroMQ tạo CURVE HELLO. Stack đi qua `crypto_box`, `stream_avx512_xor_ic` rồi `salsa20_encrypt_bytes` tại `xmm6int/u0.h:8` của libsodium đã pin. Backtrace xác định đường thực thi gây crash. Lệnh máy và điều kiện gây SIGSEGV ở frame cuối chưa được xác minh độc lập. Phiên GDB chỉ ghi stack và tắt leak detection cho hai tiến trình được debug. CTest vẫn chạy sanitizer theo preset gốc.

Log job `139673557352` ở `build/evidence/pl06-asan-diagnosis/`, SHA-256 `e783332c575c28f197cf6e80f59235a6abdcb8d971d4304f684292c54159a886`.

## Bản sửa đã duyệt

Người dùng đã **duyệt** phần sửa và xác minh ngày 26/11/2026.

**Mục tiêu.** Giữ đầy đủ ASan/UBSan và CURVE, đồng thời tránh nhánh AVX-512 gây crash trong bản libsodium được GCC instrument trên x86-64.

**Phạm vi.** Sửa `cmake/ZeroMqDependencies.cmake` và cập nhật trang này, `docs/development/manager-config-ipc.md`, `docs/releases/pl06-github.md`, `SESSION.md`. Giới hạn ở build ASan/UBSan bằng GCC x86-64 và lệnh configure của libsodium đã pin. Cache `ax_cv_check_cflags___mavx512f=no` chặn thêm `-mavx512f` từ probe cờ. Thêm `-UHAVE_AVX512FINTRIN_H` vào CFLAGS riêng của libsodium để vô hiệu hóa định nghĩa mà probe có pragma vẫn sinh ra. Kiểm archive để xác nhận Salsa20 AVX-512 vắng mặt và AVX2 còn hiện diện.

**Tương thích.** Wire, khóa, thuật toán, schema và dependency pin giữ nguyên. Phạm vi ảnh hưởng là tối ưu CPU của riêng libsodium trong preset GCC ASan/UBSan x86-64. Không thêm migration. Debug, Release, TSan và bản production tiếp tục dùng cấu hình hiện tại.

**Kiểm thử.** CP0 kiểm cờ configure và symbol của libsodium trong build sạch, rồi chạy hai ca tái hiện. CP1 chạy 49 ca IPC trên nhánh chẩn đoán. Ghi CPU runner và kiểm có AVX-512F để phép thử phân biệt với lượt WSL đã đạt. Nếu đạt, đưa thay đổi build và tài liệu vào commit sửa trên `main` và chạy một checkpoint GitHub đầy đủ. PL06 chỉ chốt khi ma trận của commit đó đạt. Nếu nhóm 49 ca còn lỗi, lấy lại stack để điều chỉnh phạm vi sửa.

Nhánh thử kiểm CPU có AVX-512F, xác minh `config.log` đã nhận cache override và đối chiếu symbol Salsa20 của archive đã build. Hai ca tái hiện nằm trong cùng lượt 49 ca CTest nên chỉ thực thi một lần khi lượt này đạt.

[Lượt xác minh đầu 45752928320](https://github.com/test2012vnz/sbk_linux/actions/runs/45752928320) build thành công. Cache `no` được áp dụng nhưng probe có pragma vẫn nhận diện AVX-512F và archive còn chứa symbol cần loại. Bước kiểm archive dừng trước CTest. Phép kiểm preprocessor riêng trước đó đã không đại diện đầy đủ cho đường compile/link của Autoconf. Bản sửa bổ sung `-UHAVE_AVX512FINTRIN_H` ở vị trí CFLAGS đứng sau `DEFS` trong Makefile của libsodium.

CP0 WSL dùng archive đúng SHA-256 trong lock và thư mục build sạch với GCC 13.3. Sau khi bổ sung `-U`, configure và build libsodium đạt. `nm` xác nhận symbol Salsa20 AVX2 còn, Salsa20 AVX-512 vắng mặt. CP0 này kiểm artifact dependency. Chạy IPC trên runner có AVX-512F ở CP1.

## Kiểm CP1 trên GitHub

[Run 45756348110](https://github.com/test2012vnz/sbk_linux/actions/runs/45756348110) trên commit `c2a5525`. Lượt 1 được cấp runner chỉ công bố AVX2 nên dừng trước configure. Lượt 2 chạy trên Intel Xeon 6975P-C có AVX-512F, kiểm đúng CFLAGS và cache, xác nhận AVX2 còn và AVX-512 vắng trong archive. **49/49 ca IPC đạt trong 45,26 giây**, gồm hai ca từng bị SIGSEGV và cả ba bài tích hợp. SHA-256 log job `139696149059` là `4aa656e78a20fa3ebe9eca68b182effe059be8afbcece31e169c26006a570b8b`.

Bản sửa trên `main` dùng đúng nội dung `cmake/ZeroMqDependencies.cmake` đã kiểm ở `c2a5525`. Workflow chỉ chạy nhóm IPC được giữ trên nhánh thử. Checkpoint PL06 chạy bốn job chuẩn trên `main`.

## Chốt checkpoint PL06

[Run 45758444875](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875) trên `cd7133c` đạt toàn bộ. ASan/UBSan, Debug và Release mỗi preset đạt 645 bài và skip một probe tùy chọn. TSan đạt 292/292. Debug có một lỗi timing ở lượt đầu và đạt khi chạy lại riêng job, dùng cùng CMake, source và fixture. [Báo cáo publication](../releases/pl06-github.md) ghi log từng job và phạm vi native/lab.
