# VP03.4 CP0.3B — pressure Manager/Runtime tách process

Ngày lập: 29/11/2026

Trạng thái: hoàn thành dưới ủy quyền tự động của người dùng cho toàn phạm vi CP0.3; chỉ thay test và technical docs.

## 1. Mục tiêu

Đo topology Manager và Runtime RPC chạy ở hai process riêng, mỗi process có ZeroMQ context và `ByteBudget` riêng. Tạo tải reply lớn với slow readers, giữ một fast peer mỗi service, và ghi số liệu theo từng server process. CP0.3A tiếp tục làm bằng chứng same-process, nơi ledger được dùng chung.

Kết quả native này bổ sung bằng chứng deployment gần thực tế hơn nhưng không phải service end-to-end, cgroup/socket hard limit hoặc xác nhận board.

## 2. Phạm vi

- Sửa `tests/unit/ipc/manager_config_pressure_test.cpp`:
  - Thêm Linux process fixture dùng `fork()` và socketpair điều khiển hai server child độc lập.
  - Mỗi child dựng một `ReadListeners`, ZAP policy, hard-cap reply frame và budget callback-backed riêng; Manager dùng 160 KiB, Runtime RPC dùng 256 KiB.
  - Supervisor mở 7 slow principal + 1 fast principal cho mỗi endpoint (tổng 8 principal/domain), giữ ROUTER SND/RCVHWM=4 và DEALER SND/RCVHWM=1.
  - Dùng `/proc/<pid>/smaps_rollup`, `status` và `fd` lấy RSS, VmHWM, FD theo từng child; ghi app budget/accepted payload/refusal qua kênh điều khiển.
  - Đọc `ss -x -m` nếu lệnh hỗ trợ và socket path hiển thị được; metric optional chỉ là socket snapshot, không gắn thành hard bound.
  - Đọc cgroup `memory.current` nếu truy cập được, gắn nhãn scope và không quy thành memory riêng của process. WSL hiện báo cgroup `/init.scope`, nên số này bao gồm môi trường WSL và chỉ là bối cảnh.
  - Dọn child bằng RAII/timeout; test fail cũng phải kết thúc/reap process, giải phóng listener, budget và file descriptor.
- Cập nhật `docs/development/manager-config-ipc.md`, `docs/architecture/manager-config-ipc-contract.md`, tài liệu CP0.3/CP0.3A, tài liệu này và `SESSION.md` với số đo cùng giới hạn.
- Không đổi production source, HWM, wire/schema, dependency hoặc build target. GTest target Manager IPC hiện có đã Linux-only qua các test `/proc` hiện tại nên không thêm CMake target.

## 3. Cách triển khai

1. Viết control packet cố định, kiểm tra short read/write và lỗi khởi động child; child trả `ready`, sample sau mỗi lệnh pump và trạng thái cuối.
2. Fork xong mới tạo ZeroMQ context ở mỗi process. Đóng các socketpair descriptor thừa ở child mới, và không để child gọi GTest assertion.
3. Warm từng slow client tới khi server xác nhận route và client đọc `ready`; ghi memory baseline sau warm-up.
4. Gửi load xen kẽ cho hai service; sample RSS/FD; khi một server ghi nhận refusal thì gửi fast request cho server đó. Dừng khi mỗi slow principal đã gặp app-budget hoặc HWM refusal và cả hai fast peer phản hồi.
5. Đóng client, gửi child stop, kiểm `ByteBudget.used()==0`, process exit status và descriptor cleanup; in số liệu riêng mỗi process cùng aggregate accepted-but-unread payload.
6. Nếu `ss` hoặc cgroup metric không khả dụng, test vẫn pass và ghi rõ unavailable; không tự cài package hoặc thay quyền host.

## 4. Kiểm thử

- Incremental build Debug target `sbk-edge-manager-config-tests`.
- Chạy test mới một lượt, lặp 10 lần nếu độ ổn định cho phép; chạy focused `ManagerConfigPressure.*` và global credential-slot regression.
- Ghi lệnh thực tế, số lượt, per-process app peak/RSS/VmHWM/FD, socket/cgroup metric nếu đọc được và cleanup.
- Chạy `git diff --check`, kiểm link và tài liệu sau cùng. Không chạy full matrix, QEMU hoặc board khi source chỉ thay test fixture.

## 5. Giới hạn và điều kiện hoàn tất

- Fixture kiểm transport CURVE/ZAP trên Unix IPC; không chạy `Manager::Server`, Runtime `QueryServer` handler, Hello/session admission hoặc pending gate.
- Các phép đo `/proc` là RSS của từng process. `ss -x -m` chỉ báo kernel socket memory mà lệnh quan sát tại thời điểm sample; cgroup value chỉ đại diện scope thực tế. Không cộng lẫn các metric hoặc coi chúng là reservation của board.
- Hai child có ledger riêng nên tổng app budget có thể gần 4 MiB; không kỳ vọng một process ledger chia cho hai service như CP0.3A.
- Test đạt khi cả hai process được khởi tạo và dọn sạch, ledger mỗi process về 0, fast peer hai bên phản hồi, slow peer được phân loại budget/HWM, test lặp không rò process/FD, và số đo được tách đúng per-process/aggregate.
- RAM target, cgroup cô lập, kernel/socket memory target, QEMU và board/HIL vẫn là các gate nghiệm thu riêng.

## 6. Kết quả CP0.3B

Build Debug target `sbk-edge-manager-config-tests` đạt. Lệnh `build/linux-debug/tests/sbk-edge-manager-config-tests --gtest_filter=ManagerConfigPressure.SeparateProcessesUseIndependentLedgersAndStayResponsive --gtest_repeat=10 --gtest_break_on_failure` đạt **10/10**; focused `ManagerConfigPressure.*:ManagerConfigTransport.CredentialDeliveryHasOneGlobalOutstandingBundleAcrossPeers` đạt **6/6** trước khi bổ sung CP0.3C–E.

Trong 10 lượt, Manager nhận 32 reply (5,242,880 byte unread) ổn định; Runtime nhận 23–27 reply (6,029,312–7,077,888 byte). Hai ledger peak lần lượt **1,966,080** và **1,835,008 byte**; mỗi process từ chối tải chậm theo app budget, không quan sát HWM refusal. Cả hai fast peer đều đáp ứng. Manager RSS sample 10,808–12,604 KiB, Runtime 11,708–13,460 KiB; child FD baseline/peak 24/24; parent 4→43→4. `ss -x -m` đọc 18 endpoint row, transmit queue 2,102,272–2,797,312 byte, receive queue 0. Cgroup `/init.scope` là WSL-wide: baseline khoảng 31.6–33.1 MB, sampled peak 45.7–48.8 MB; không quy thành service memory.

Kết quả là transport-only, Unix IPC/CURVE/ZAP; không chạy Manager/Runtime handler, session admission hoặc pending gate. Đây là bằng chứng process tách riêng ở 8 route/domain, không chốt production RSS cap.
