# VP03.4 CP0.3D — Runtime status PUB/SUB ở topology tối đa

Ngày lập: 29/11/2026

Trạng thái: hoàn thành trong ủy quyền tự động CP0.3; phạm vi test-only, không đổi production policy.

## 1. Mục tiêu

CP0.3C đã đo Runtime RPC tới 32 DEALER route. Runtime status feed có envelope riêng: một PUB, tối đa 32 SUB theo topology 8 principal × 4 client session, HWM 2 ở hai phía và frame tối đa 256 KiB. Checkpoint này đo tình huống 31 subscriber không đọc cùng một subscriber nhanh liên tục đọc, đồng thời kiểm tra queue/drop behavior của PUB.

## 2. Phạm vi

- Sửa `tests/unit/ipc/status_transport_test.cpp`:
  - Giữ scenario 8 connection với 2 principal × 4 subscriber để có baseline policy-consistent.
  - Thêm scenario 32 connection với 8 principal × 4 subscriber; ZAP cho phép tối đa 8 principal như production policy.
  - Dùng CURVE/ZAP, `ReadListeners` PUB HWM2, SUB SND/RCVHWM2 và status frame 256 KiB.
  - Một SUB đọc trong lúc pressure; 31 SUB chờ, rồi drain để đếm frame/byte đã xếp hàng theo subscriber.
  - Dùng `ByteBudget` backing như publication production; ghi publication/drop, ledger peak, per-route pending, RSS, FD và cleanup.
- Cập nhật Manager IPC technical, IPC contract, CP0.3 memory envelope, CP0.3D plan và `SESSION.md`.
- Không đổi production source, endpoint/auth semantics, HWM, cap, API/wire/schema, dependency hoặc CMake target.

## 3. Kiểm thử

- Incremental Debug build `sbk-edge-ipc-status-tests`.
- Chạy PUB pressure mới một lần, lặp 10 lần và chạy focused status/Manager pressure regressions.
- Pass nếu 32 socket được auth/kết nối, fast subscriber nhận tiến triển trong lúc slow cohort chưa đọc, số unread được ghi riêng và giới hạn quan sát được, app ledger/FD giải phóng về baseline, không có lỗi listener/ZAP.
- Các số HWM/RSS chỉ là host observation; PUB có thể drop bản tin ở slow peer. Không suy ra hard byte cap, session admission cho PUB hoặc xác nhận board/QEMU.

## 4. Giới hạn cần giữ rõ

- PUB/SUB không có per-peer consume ACK; publisher send thành công không đồng nghĩa mọi subscriber đã nhận.
- ZAP xác thực principal nhưng không admission-count session cho PUB. Scenario 32 là profile tải tham chiếu, không phải giới hạn connection cưỡng chế đối với client được xác thực. Việc cưỡng chế cap subscriber là quyết định thiết kế riêng nếu production yêu cầu hard topology cap.
- `/proc` RSS/FD và unread queue do drain quan sát được không phải kernel/socket hard bound; WSL cgroup scope nếu có sẽ bao gồm môi trường dùng chung.

## 5. Kết quả CP0.3D

Debug build `sbk-edge-ipc-status-tests` đạt. `IpcStatusTransport.FullSizePubPressureAtEightAndThirtyTwoSubscribers` đạt **10/10**; toàn bộ status IPC target đạt **38/38**.

Với 32 SUB (8 principal × 4), một fast subscriber đọc xuyên suốt và 31 slow subscriber không đọc, mỗi lượt gửi 16 status frame cỡ 256 KiB. Cả 10 lượt đều có 0 publisher drop, fast subscriber nhận 16/16; slow cohort giữ 62–63 unread frame, tương đương **16,252,928–16,515,072 byte**. Mỗi route giữ ít nhất 2 frame; có một route giữ 3 ở một lượt, phù hợp với việc HWM message-based có thể có message đang truyền. App-ledger peak **1,310,720 byte**. RSS `smaps_rollup` delta theo từng lượt **30,844–32,652 KiB**. FD baseline 20, peak 116, final 20. Con số RSS thuộc process test có cả CURVE/ZAP và 32 client socket; không phải RSS Runtime production riêng.

Scenario 8 SUB làm baseline: 14–15 unread frame tổng, **3,670,016–3,932,160 byte**, fast peer vẫn nhận đủ và FD được dọn. 32 là workload tham chiếu, không phải cap cưỡng chế: ZAP cho phép 8 principal nhưng hiện PUB endpoint không đếm số SUB/socket hoạt động. Client hợp lệ ngoài profile 32 có thể làm tăng tài nguyên nếu được phép kết nối vào Unix socket. Cần chốt deployment trust boundary hoặc policy admission riêng trước khi gọi đây là hard topology limit.
