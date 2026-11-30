# Polling thiết bị do Runtime sở hữu

Ngày 30/11/2026. Triển khai tự động theo yêu cầu nối polling vào Runtime, cấp telemetry cho Connector qua ZeroMQ, kiểm ARM64 256 MiB và hai Ethernet WAN/LAN. Tunnel tiếp tục ở giai đoạn sau.

## Phạm vi triển khai

- Thêm component polling trong `apps/runtime/`, dùng lại `PtyRtuPool`, `TcpPool`, `ModbusReadProfile`, canonical DeviceSnapshot và projector EVN. Danh sách bus/endpoint/device/profile/role lấy từ file cấu hình. Mỗi transport có một vòng poll tuần tự và một owner. I/O thiết bị nằm ngoài luồng IPC.
- Composition development Runtime bật polling bằng mode riêng, giữ epoch của Runtime và slot immutable hiện có. Mode này từ chối đưa projection telemetry đã dựng từ bên ngoài. Provider cho Connector tiếp tục dùng `telemetry.evn.read`.
- Simulator RTU/TCP hiện có thêm chế độ chỉ phục vụ register, không mở client polling. Test host và QEMU dùng mode này để chứng minh descriptor và kết quả poll thuộc Runtime.
- Thêm checkpoint QEMU cho luồng polling, dùng network owner hiện có để áp dụng WAN DHCP/LAN. Master qua TAP LAN kiểm telemetry live, lỗi đọc PCC, phục hồi và Runtime restart. Kiểm WAN bị từ chối, memory gate và archive ghi từ telemetry poll thực tế.
- File/component dự kiến thay đổi gồm CMake root, Runtime polling và IPC lab, hai simulator, test integration, runner/init QEMU, technical docs và SESSION.

## Contract và giới hạn

Config polling v1 giới hạn 32 thiết bị và 16 endpoint TCP, dùng profile version đã khóa. RS485 lấy từ inventory hardware và binding PTY được khai báo tường minh trong lab. Mỗi thiết bị có ID logic, role PCC/PV/PCS, profile path, unit và transport ID. Cùng bus không được tạo owner thứ hai. Từ chối ID trùng, sai bus/endpoint/profile/point và tham số ngoài giới hạn trước khi mở transport.

Đọc register có deadline, snapshot giữ timestamp thật và quality từng block. Sai device identity không cấp điểm GOOD. Exception/timeout được giải mã thành quality lỗi và không thay thành 0 hợp lệ. Stream RTU timeout tiếp tục chịu quarantine của transport hiện có. Epoch mới chỉ nhận sau khi owner cũ đã đóng. Đây là composition QEMU/development cho adapter PTY và loopback TCP hiện có. Driver serial/RS485 direction và policy endpoint thật thuộc tích hợp board.

Giữ protobuf v1.1, Connector config và SQLite schema. Config polling riêng là đầu vào additive của Runtime development, không migration dữ liệu hay đổi control contract. Chưa nối write/control actuator vào poller ở checkpoint này.

## Kiểm thử và đầu ra

CP0 build incremental Runtime và simulator, kiểm config sai và chạy luồng host Runtime polling → ZeroMQ → Connector → IEC104/SQLite. Kiểm PCC lỗi và hồi phục, profile identity, duplicate owner và kill/restart Runtime. CP1 chạy regression IPC/Connector và nhóm profile/transport liên quan. CP2 build ARM64 Release, stage executable vào image QEMU 256 MiB với hai Ethernet. Master LAN đọc snapshot từ register thiết bị mô phỏng, kiểm WAN deny và RAM/PSS. Chỉ ghi kết quả đã chạy và giữ riêng phạm vi board/HIL.

## Kết quả ngày 30/11/2026

- Đã triển khai `DevicePolling` và mode `serve-256mib-polling`. File config v1 được kiểm version, field, kiểu, giới hạn, key/ID/station trùng, profile và binding trước khi mở transport. Runtime giữ đúng một descriptor cho mỗi PTY được cấu hình. Đã kiểm từ chối owner thứ hai, input telemetry dựng sẵn, config sai và device identity chưa khớp.
- CP1 Linux Debug đạt **5/5** ca telemetry/query và Connector/process, gồm luồng polling trực tiếp. CP2 full Debug đăng ký **905 ca**, **904 đạt**, **1 skip**, **0 lỗi**, trong **136,80 giây**. Ca skip là `vpn-credential-store-process` vì target credential lab chưa bật. Sau khi bổ sung xóa telemetry slot trước khi join polling owner, nhóm bị ảnh hưởng đạt lại **5/5**. Các test còn lại dùng lại kết quả CP2 vì source liên quan giữ nguyên.
- Bài polling đạt **1/1 ASan/UBSan** với `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` và `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`. Clang 19 TSan đạt **1/1** với `TSAN_OPTIONS=halt_on_error=1`. Hai cache sanitizer kiểm build cuối báo `ninja: no work to do`. Log ở `build/evidence/runtime-device-polling-native/asan-strict-ctest.log`, `tsan-strict-ctest.log` và `*-final-build-check.log`.
- CP2 QEMU ARM64 Release **256 MiB**, đúng **hai Ethernet WAN/LAN**, đạt **1/1** trên source cuối. Runtime trực tiếp poll PM5300 và SG33CX qua hai bus RTU, cùng EH12 qua TCP. Simulator chỉ trả register. Master ngoài guest qua TAP LAN đọc P-out **2,5 kW** và xác minh tám pha gồm live, lỗi PCC, phục hồi PCC, WAN down/up, thiết bị không phản hồi, Runtime down và Runtime mới. Kết nối WAN bị từ chối khi phiên LAN đang hoạt động.
- Có **1** identity probe bị từ chối ở lần poll đầu của inverter. Ghi nhận **25** yêu cầu TCP và production **29,7 kW** từ PV/PCS. RTU timeout làm stream quarantined, giữ telemetry INVALID sau khi thiết bị phản hồi lại. Runtime bị SIGKILL rồi mở lại owner trên cùng binding. Connector giữ process và nhận epoch mới, polling phục hồi **2,5 kW**. Archive ghi được **2,5 kW** từ dữ liệu poll. Checkpoint này kiểm capture archive trong guest, không thêm ca replay qua reboot.
- Các điểm đo trong tám pha ghi RAM khả dụng thấp nhất **110.152 KiB**, PSS Runtime cao nhất **6.495 KiB**, Connector **5.758 KiB**, swap **0**. Đây là số đo scenario ba thiết bị. Evidence đạt `build/evidence/qemu-arm64-runtime-polling-256mib-final/`, gồm kết quả guest, master qua TAP, ABI, SHA-256 executable/package và manifest source. Hai lượt QEMU trước đó dùng trong quá trình bổ sung test; lượt `final` là nguồn kết quả bàn giao.
- `source-inputs.sha256` khóa **15** file code/build/test/dependency và đã kiểm lại sau test. Gói Connector có SHA-256 đi kèm và executable trùng byte với executable trong guest. Worktree local trên `e0008b24c57d`, chưa commit/push/hosted CI.
- Tích hợp driver và thiết bị thật, ownership config polling trong Manager production, bootstrap/provisioning service, benchmark capacity tối đa và HIL còn mở. Profile/config/telemetry tiếp tục được version độc lập. Tunnel giữ ở giai đoạn sau theo yêu cầu.

[Technical](runtime-device-polling.md) · [IPC](ipc-query-transport.md#đọc-snapshot-telemetry-evn).
