# VP03.4 CP0.3C — đo route topology cực đại

Ngày lập: 29/11/2026

Trạng thái: hoàn thành trong ủy quyền tự động CP0.3; đây là stress case test-only, không đổi production policy.

## 1. Mục tiêu

CP0.3B đã đo hai service process với 8 route mỗi bên. CP0.3C mở rộng pressure fixture tới topology route cực đại hiện được tài liệu hoá: Manager credential profile bật dùng 8 route; Runtime RPC dùng 32 route (8 principal × 4 session/principal). Mục tiêu là ghi số payload/ledger/RSS/socket khi toàn bộ cohort route hoạt động, không suy ra production memory cap.

## 2. Phạm vi dự kiến

- Chỉ sửa `tests/unit/ipc/manager_config_pressure_test.cpp`:
  - Cho `CapLane` gán chỉ số route ổn định khi warm; trả chỉ số qua reply warm-up cho supervisor.
  - Theo dõi app-budget và HWM refusal theo route riêng, vì nhiều route có thể dùng chung một principal.
  - Mở 8 Manager DEALER route: 7 slow + 1 fast, 8 principal.
  - Mở 32 Runtime DEALER route: 7 principal slow × 4 route và 1 principal fast × 4 route; một fast route dùng kiểm liveness, ba fast route còn lại được warm để tính topology.
  - Cấu hình DEALER SND/RCVHWM=1 và ROUTER SND/RCVHWM=4; giữ CURVE/ZAP và hard cap 160/256 KiB.
  - Gửi tải chậm tới từng route chưa bị từ chối; dừng khi mọi slow route đã gặp app-budget hoặc HWM refusal, đồng thời fast route hai family phản hồi.
  - Thu `/proc`, `ss -x -m`, cgroup, ledger và FD theo cơ chế CP0.3B; mọi cgroup/socket số liệu vẫn là observation, không phải hard cap.
- Cập nhật CP0.3B/CP0.3C plans, Manager IPC technical, IPC contract, CP0.3 envelope và `SESSION.md`.
- Không đổi production code, max route/session policy, HWM, API, wire/schema, dependency hoặc CMake target.

## 3. Tương thích và giới hạn

- Đây là transport-only fixture. Nó không chạy Manager session-admission hoặc Runtime handler; số route được chọn theo policy table, còn admission implementation đã có regression riêng.
- `32 Runtime + 8 Manager = 40` DEALER sockets trong supervisor context, dưới `ZMQ_MAX_SOCKETS=64`; mỗi server là process riêng với context/ledger riêng.
- HWM refusal khác budget refusal và phải báo riêng theo route. Queue bytes là payload estimate, không là RSS.
- Không giảm route/HWM hoặc chọn RAM reservation nếu chưa có board RAM target.

## 4. Kiểm thử và điều kiện hoàn tất

- Incremental Debug build `sbk-edge-manager-config-tests`.
- Chạy max-route case một lần và lặp 10 lần; focused `ManagerConfigPressure.*` cùng global credential-slot regression.
- Pass nếu warm đúng 8/32 route, toàn bộ slow routes có quyết định budget/HWM, hai fast peer phản hồi, mỗi child nhả ledger về 0, child được reap, FD trở baseline và test không flaky.
- Ghi số đo host, giới hạn raw transport và gate multi-process service/HIL rõ ràng. Không chạy full matrix chỉ vì test-only addition nhỏ; không chạy QEMU/board cho fixture này.

## 5. Kết quả CP0.3C

Build Debug `sbk-edge-manager-config-tests` đạt. `ManagerConfigPressure.MaximumRouteTopologyKeepsFastPeersResponsive` pass một lượt, lặp **10/10** và pass trong focused pressure/credential-slot suite **8/8** sau khi thêm CP0.3E.

Ở 10 lượt max topology:

- Manager: 8 route, 32 reply/5,242,880 byte unread; ledger peak **1,966,080 byte**; 7 slow route bị budget refusal, 0 HWM refusal. RSS sample 9,340–9,848 KiB baseline, 12,540–13,032 KiB peak; FD child 24→24.
- Runtime RPC: 32 route, 80–90 reply/20,971,520–23,592,960 byte unread; ledger peak **1,835,008 byte**; 28 slow route bị budget refusal, 0 HWM refusal. RSS sample 10,152–10,728 KiB baseline, 19,180–20,896 KiB peak; delta tính theo từng lượt **8,576–10,216 KiB**; FD child 48→48.
- Fast peer của hai family đều phản hồi 10/10. Parent FD 4→91→4. `ss` thấy 42 endpoint row, transmit queue 6,040,832–7,662,592 byte và receive queue 0. Cgroup `/init.scope` là scope WSL-wide, không phải service cap.

Runtime 32 route được chọn theo policy 8 principal × 4 session, nhưng fixture vẫn không chạy Hello/session admission. Kết quả RPC chưa gồm status PUB/SUB; xem CP0.3D và CP0.3E. Không suy ra board reservation từ RSS hoặc queue snapshot này.
