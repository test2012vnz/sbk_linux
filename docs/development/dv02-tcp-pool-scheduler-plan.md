# DV02 Modbus TCP pool và scheduler

## Mục tiêu

Nối tiếp transport DV01 bằng southbound TCP đọc thanh ghi qua các endpoint lab. Một peer nhận kết nối nhưng không trả lời không được giữ toàn bộ worker hoặc chặn các peer đang khỏe. Mỗi lần đọc có deadline monotonic chung cho chờ hàng đợi, connect và nhận dữ liệu. Đích checkpoint dùng QEMU ARM64 256 MiB, hai Ethernet WAN/LAN và giữ IPsec tunnel cho mốc riêng.

## Phạm vi triển khai

1. **DV02.1 kết nối TCP.** Bổ sung transport TCP trong `libs/protocols/modbus/` dùng libmodbus đã pin cho target lab. Nhận danh sách endpoint tường minh trong fixture với ID, địa chỉ số và port. Giới hạn endpoint từ cấu hình của composition. Mỗi ID giữ tối đa một socket/context và một giao dịch đồng thời. Kết nối nonblocking theo deadline, kiểm kết quả connect trước khi truyền ADU. Tái sử dụng socket khi giao dịch xác định. Timeout hoặc lỗi luồng TCP phải đóng socket, để lần đọc sau kết nối lại theo backoff. Tái dùng `ResourceOperation` cho deadline và status đọc, giữ buffer kết quả cho tới khi phản hồi kiểm tra thành công.
2. **DV02.2 scheduler có giới hạn.** Đặt contract xếp lịch và ngân sách tài nguyên ở `libs/transport/`, tách khỏi backend Modbus. Dùng một số worker dùng chung nhỏ và hàng đợi hữu hạn theo profile lab. Một endpoint không thể chiếm hơn một worker. Hàng đợi đầy trả `busy`; thao tác hết hạn trước dispatch không mở socket. Shutdown hủy việc chờ và thu hồi worker trước khi giải phóng pool. Contract mang deadline để sau này nối qua Runtime arbitration. Chức năng ghi thiết bị sẽ đi cùng các mốc control, readback và fail-safe đã chốt.
3. **CP1/CP2.** Native kiểm reuse/reconnect, full queue, hết hạn khi đang chờ, hai endpoint song song khi một peer im lặng và shutdown sau I/O. ARM64 chạy fixture TCP healthy/blackhole trong mạng lab. Ghép bài đọc RTU, tải IPC và chu kỳ mất/khôi phục WAN của DV01. Ghi kết quả từng peer và `MemAvailable` thấp nhất, giữ ít nhất 25% `MemTotal`, swap 0 và không OOM.

Sửa target opt-in và fixture dưới `tests/` cùng runner QEMU khi đến CP2. Profile thiết bị lâu dài sẽ chứa endpoint thật, lấy ID ổn định và giới hạn theo ngân sách sản phẩm. Lát đầu không thay hardware schema, file cấu hình đang dùng, API ZeroMQ hay package production. Mapping point và quality thuộc DV03. [DV01](dv01-rs485-transport-plan.md) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## Quyết định cho DV02.1

- `TcpPool` giữ owner theo ID endpoint, với TCP IPv4 dạng số và port lấy từ fixture. Constructor từ chối trùng ID, trùng địa chỉ/cổng và danh sách vượt ngân sách. Socket được mở lười trong lần đọc đầu tiên. FC03 cùng giới hạn vùng thanh ghi của RTU, giữ nguyên buffer khi thất bại.
- Mỗi lần đọc dùng deadline của caller. Connect dùng socket nonblocking và `poll` theo lát tối đa 10 ms để nhận cancellation, sau đó kiểm `SO_ERROR`. Giao dịch libmodbus dùng thời gian còn lại. Đường I/O đồng bộ kiểm cancellation khi trả về. Một lệnh đang chạy trên cùng peer làm lệnh thứ hai nhận `busy`.
- Khi connect hoặc I/O thất bại, giải phóng socket và đặt thời điểm retry monotonic từ policy của pool. Lần đọc mới trong thời gian chờ nhận `backoff`. Khi đủ thời gian, connect lại một lần theo deadline mới. Exception Modbus đủ frame giữ stream cho lần đọc kế tiếp. Mỗi read không tự retry.
- Dùng lại build tree và hai gói libmodbus của DV01. Chạy native fixture với một peer khỏe và một peer chấp nhận giao dịch rồi im lặng, kiểm số lần connect, backoff, phục hồi và output khi timeout. Scheduler và kịch bản QEMU đồng thời thuộc DV02.2 và CP2.

## Thiết kế DV02.2

- `libs/transport/` sở hữu scheduler cho một tập endpoint ID ổn định. Policy giới hạn số worker, số việc đang chờ và thời gian mỗi việc tính từ lúc nhận. Một endpoint chỉ có một việc đang chạy. Worker chọn việc đủ điều kiện đầu tiên theo thứ tự nhận, giữ FIFO trong một endpoint và có thể phục vụ endpoint khác khi phần đầu hàng đợi đang bận.
- Phân biệt từ chối nhận do `busy` hoặc input không hợp lệ với kết quả đã nhận việc. Việc đã nhận có kết quả hoàn tất, hết hạn, hủy hoặc lỗi thực thi. Worker kiểm thời hạn và cancellation trước khi gọi adapter, dùng cùng domain clock. Hàng đợi giữ callable và dữ liệu sở hữu bởi caller. Caller chờ completion trước khi giải phóng các tham chiếu của operation.
- Chỉ giữ state lock khi chuyển quyền sở hữu việc. Callback, cleanup payload và completion chạy ngoài lock. Khi shutdown, ngừng nhận việc, hủy queue, yêu cầu dừng toàn bộ worker, rồi join trước khi giải phóng `TcpPool`. Callback đồng bộ cần tuân deadline, với cancellation kết hợp từ caller và worker.
- Kiểm endpoint đang bận trong khi endpoint khác được dispatch, queue đầy, queued deadline, lỗi callback và shutdown. Sau native, mở runner QEMU opt-in cho TCP và đo cùng DV01.

## Kết quả DV02.1 CP0 native (30/11/2026)

Debug build đạt. Peer khỏe giữ **1 kết nối** qua các lần đọc và exception, tiếp tục trả lời khi peer kia im lặng. Peer im lặng hết deadline, phía client đóng stream, backoff chặn lần thử ngay sau đó, rồi đọc được qua kết nối thứ **2**. Kiểm output nguyên vẹn khi timeout, một giao dịch mỗi endpoint, giới hạn endpoint và từ chối trùng địa chỉ/cổng. Sau thay đổi build graph và tách enum dùng chung, RTU Debug kiểm lại **1/1** với hai bus. [`debug.log`](../../build/evidence/dv02-tcp-native/debug.log).

## Kết quả DV02.2 CP1 và CP2 (30/11/2026)

- **Native CP1.** Debug, ASan/UBSan và TSan Clang 19 đạt scheduler **1/1** mỗi bản. Kiểm hai worker xử lý độc lập, queue đầy, hết hạn và hủy trước dispatch, callback lỗi, shutdown khi đang có việc và từ chối việc tiếp theo. Cả ba bản cũng qua fixture TCP `check` và dừng sạch sau `serve`. Chỉ chạy các target liên quan. [Log native](../../build/evidence/dv02-tcp-native/).
- **ARM64 CP2.** Release cross-build, kiểm ABI và guest **1/1** trên QEMU 256 MiB với hai NIC virtio. Guest qua scheduler test, RTU hai bus, kiểm timeout/reconnect TCP, rồi chạy tải đồng thời. Peer TCP khỏe đọc **88** lần và peer im lặng có **33** timeout. Trong pha trước mất lease, mất lease và khôi phục, số đọc TCP lần lượt **7 → 11 → 23**, số timeout **2 → 4 → 8**. Mỗi bus RTU đọc **82** lần. IPC Runtime **40/40**, Manager **40/40**, LAN ping **3/3**; WAN lấy lại lease.
- **Ngân sách RAM.** `MemAvailable` thấp nhất **115.260 KiB** trên **208.332 KiB** (**55,3%**), qua 100 mẫu. PSS cao nhất của tiến trình gồm cả TCP client, scheduler và peer simulator **900 KiB**. Swap 0, không OOM. TCP dùng hai peer loopback bên trong namespace guest. Evidence và checksum trong [thư mục QEMU DV02](../../build/evidence/qemu-arm64-dv02-256mib/).

Phạm vi này đọc FC03 lab, với các mốc tiếp theo dành cho [DV03 canonical point và snapshot](dv03-canonical-point-plan.md), thiết bị thật và lệnh điều khiển qua Runtime.
