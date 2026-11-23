# File input an toàn và sửa lỗi review G0.2

Ngày cập nhật: 23/11/2026. Phạm vi R1–R4 đã được duyệt trong [kế hoạch review](g0.2-precommit-review.md). Source đã triển khai; kết quả cuối ở [nghiệm thu review](../releases/g0.2-review-native.md).

## 1 Contract đọc file

[file_input.hpp](../../platform/include/sbk_edge/platform/file_input.hpp) cung cấp read_regular_file(path, max_bytes), trả FileInputResult gồm owned bytes hoặc FileInputError. Thành công có thể là file rỗng; lỗi không trả partial bytes. Limit phải dương, có thể cộng thêm một byte để phát hiện quá giới hạn. Caller config truyền max_config_bytes=1 MiB; adapter không biết JSON/schema/hardware.

Implementation Linux ở [file_input.cpp](../../platform/linux/src/file_input.cpp), được chọn trong target platform chung. Config private-link platform; core vẫn không link target resource backend platform_linux/mock. Root CMake khai báo domain → platform → config → runtime, không tạo cycle. Không thêm dependency, SDK hoặc API Linux vào public domain/config header.

Flow Linux:

1. Reject path rỗng/embedded NUL và limit không hợp lệ.
2. Pin object bằng O_PATH/CLOEXEC; fstat descriptor và chặn mọi nonregular object trước readable open.
3. Mở chính pinned object qua /proc/self/fd, kiểm lại regular type cùng st_dev/st_ino; không mở lại pathname ban đầu và không fallback khi descriptor/procfs không dùng được.
4. Reserve theo size hint đã chặn, đọc chunk 4096 byte tới EOF hoặc limit+1; size metadata không được xem như EOF, kể cả procfs báo size 0. File tăng/quá lớn không vượt giới hạn buffer.
5. Close cả hai descriptor bằng RAII; không retry close sau EINTR trên Linux để tránh đóng nhầm fd đã được tái sử dụng. Open/fstat/read retry EINTR có giới hạn; mọi lỗi I/O trả lỗi, không chuyển sang dữ liệu mặc định.

O_PATH giữ tham chiếu filesystem mà không mở FIFO/device để I/O; xem [open(2)](https://man7.org/linux/man-pages/man2/open.2.html). Quy tắc không retry close theo semantics Linux được mô tả tại [close(2)](https://man7.org/linux/man-pages/man2/close.2.html). Hai descriptor chỉ sống trong một synchronous call, đều CLOEXEC; không có handle trong profile/snapshot.

Linux cần O_PATH/fstat và procfs descriptor access. Symlink tới regular file vẫn được hỗ trợ; FIFO/directory/special file và symlink tới chúng bị chặn trước readable open. Không test block device/watchdog thật; /dev/null trong unit test chỉ được pin/type-check. Thiếu permission/capability là I/O failure, không fallback unsafe. Adapter không cung cấp deadline cứng cho regular storage/NFS/kernel I/O; fix này loại race pathname/FIFO trên local input.

Loader map too_large thành input_too_large/exit 4; lỗi mở/type/read thành input_io_error/exit 3. Byte buffer đọc được là nguồn validate/hash như trước; không stat rồi reopen pathname lần hai. Không đổi schema, logical ID hoặc cơ chế apply/revision persistent.

## 2 Canonical selector và hash error

Loader hiện reject trailing slash cho selector device/device-tree, đồng nhất với adapter. Dot/dotdot, slash lặp, relative path vẫn bị chặn. Không tự bỏ slash rồi chọn một resource khác. Ví dụ /dev/sbk-edge/lab-rs485-1/ hiện bị cả validation và run-lab chặn với noncanonical_device_path/exit 4; trước đó validation valid nhưng runtime resolution_failed/exit 6.

ProfileLoadResult.internal_error không bị gộp vào invalid input. Hash/provider failure được RuntimeCore map sang RuntimeError::internal_error đã có, CLI exit 5, không publish registry và không tạo profile hash giả. Không thêm hoặc renumber enum, không đổi JSONL format_version. Input I/O/schema vẫn exit 3/4; provider/exception text không được echo.

Process regression dùng OPENSSL_CONF riêng trong child, không đổi config hệ thống hoặc tắt verification. Existing hasher unit tests tiếp tục kiểm digest/hash failure; runtime regression kiểm propagation tới process status.

## 3 Tối ưu không đổi ownership

Sau bootstrap, worker collection không còn được thêm/sửa trong lifetime instance. First-progress/collect iterate collection đó trực tiếp; diagnostics đang có thể chạy đồng thời startup vẫn copy dưới lock. Không thêm mutable cache, hot-reload hoặc identity theo index. Lifecycle/error handling giữ nguyên.

initial_status reserve vector theo immutable registry size trước khi thêm entry. File reader không cấp phát và zero-fill sẵn hơn 1 MiB cho một config nhỏ. Các thay đổi giảm allocation/copy theo cấu trúc; hiệu năng CPU cụ thể chỉ ghi từ phép đo native trước/sau, không suy thành hiệu năng target.

## 4 Kiểm thử và trạng thái

[File input tests](../../tests/unit/platform/file_input_test.cpp) kiểm empty/exact/oversize, FIFO/directory/symlink/special-file, missing/dangling/NUL/limit, FD cleanup và metadata size 0. [Config tests](../../tests/unit/config/hardware_loader_test.cpp) kiểm trailing selector cho serial, Ethernet OF path, RTC/watchdog. [CLI tests](../../tests/config_cli_test.py) kiểm hai mode thống nhất exit 4; [process tests](../../tests/integration/runtime_lab_test.py) kiểm regular/FIFO replacement có giới hạn và crypto-provider failure exit 5.

Giữ regression lifecycle/queue/snapshot/signals/build variant của G0.2. Các kết quả 218/215 trong báo cáo cũ là source lịch sử; source sau review có manifest/artifact riêng. Native/nonroot/CI/QEMU/board được ghi tách; không đổi board/network/OTA hoặc mở triển khai IPC G0.3 trong đợt này.
