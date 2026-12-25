# Phục hồi telemetry khi Runtime khởi động lại

Ngày 30/11/2026. Tiếp tục trong phạm vi tự động triển khai phần mềm trên host và QEMU mà người dùng đã cho phép. Target giữ ARM64, RAM 256 MiB và hai Ethernet WAN/LAN.

## Mục tiêu và phạm vi

Kiểm Connector vẫn phục vụ IEC104 khi Runtime mất kết nối và tự nhận snapshot thuộc epoch mới sau khi Runtime khởi động lại. Snapshot quá tuổi phải phát quality invalid. Kho archive tiếp tục giữ cursor và các mẫu đã commit.

Rà source phát hiện endpoint telemetry hiện chỉ kiểm tuổi snapshot từ provider. Cần ràng buộc snapshot với HardwareViewEnvelope đang `running` hoặc `degraded` và cùng Runtime epoch để provider còn giữ dữ liệu không cấp telemetry GOOD sau khi owner đã dừng hoặc đổi instance. `degraded` vẫn có thể cung cấp những điểm có quality hợp lệ khi tài nguyên optional chưa sẵn sàng.

## Các bước triển khai

1. Thêm regression vào `tests/unit/ipc/query_test.cpp` cho Runtime chưa chạy, sai epoch và Runtime đã dừng. Bổ sung guard trong `libs/ipc/transport/query.cpp` theo immutable view đang được Runtime công bố.
2. Thêm bộ đếm đổi epoch trong diagnostic fixture của `apps/connector/main.cpp`. Mở rộng `tests/integration/iec104_connector_test.py` để SIGKILL Runtime, kiểm IEC104 invalid sau deadline, mở lại cùng endpoint/key và kiểm telemetry sequence 1 của epoch mới khi Connector vẫn sống.
3. Bổ sung cùng kịch bản vào `tests/qemu/wan-lan-256mib.py` sau khi bài IPC load và sampler kết thúc. Runtime restart trước khi dừng thiết bị mô phỏng, Connector và kho archive giữ nguyên. Dùng protocol helper IEC104 sẵn có trong guest để đọc trực tiếp listener. `tools/qemu/run-arm64-wan-lan-256mib.sh` stage helper này cùng bài Connector.
4. Cập nhật contract telemetry, README Connector và SESSION bằng kết quả thực tế.

## Tương thích

Giữ protobuf v1.1, capability, mapping IEC104, config v1 và SQLite schema v1. `VIEW_UNAVAILABLE` là kết quả sẵn có cho snapshot không có owner `running`/`degraded` cùng epoch. Các provider phải cấp epoch của Runtime đang xuất bản view. Diagnostic fixture có thêm bộ đếm `ipc_epoch_changes`.

## Kiểm thử

CP0 chạy regression mới trước và sau guard. CP1 chạy nhóm query telemetry và hai subprocess Connector. CP2 build ARM64 Release incremental, đóng gói lại và chạy QEMU 256 MiB hai boot trên cùng đĩa archive với `--nb03-iec104-connector --archive-crash`. Kiểm Runtime process mới, Connector PID giữ nguyên, quality invalid trong thời gian Runtime dừng, sequence reset và epoch đổi được nhận, cursor không lùi, WAN/LAN và memory gate hiện có. Kết quả được ghi sau khi thực sự chạy.

## Kết quả ngày 30/11/2026

- CP0 tái hiện lỗi trước sửa. Cả ba nhánh Runtime chưa chạy, sai epoch và Runtime đã dừng trả telemetry thay vì `VIEW_UNAVAILABLE`. Log `build/evidence/iec104-connector-recovery-native/guard-before.log` ghi ca regression thất bại. Source cuối đạt hai ca telemetry, gồm chấp nhận trạng thái `degraded` với profile có tài nguyên optional chưa sẵn sàng.
- CP1 kiểm hai entry point Connector. Ca IPC kill Runtime bằng SIGKILL, kiểm IEC104 trả INVALID theo hạn snapshot cũ, mở Runtime mới trên cùng endpoint/key rồi nhận sequence **1**, epoch mới và **3,5 kW**. Connector giữ nguyên process. Cả hai ca được chạy lại trên source cuối trong CP2.
- CP2 native build đầy đủ Debug thành công, incremental cuối báo `ninja: no work to do`. CTest đăng ký **903 ca**, **902 đạt**, **1 skip**, **0 lỗi** trong **132,20 giây**. `vpn-credential-store-process` skip vì target credential lab chưa bật trong build này. Log và JUnit ở `build/evidence/iec104-connector-recovery-native/full-debug-ctest.log` và `full-debug.xml`. Checkpoint này chưa chạy ASan/TSan.
- CP2 QEMU ARM64 Release **256 MiB**, hai Ethernet WAN/LAN, đạt **2/2 boot**. Mỗi boot kill Runtime rồi mở process mới trên cùng endpoint và khóa. Connector giữ PID, listener chuyển INVALID khi input hết hạn, nhận epoch mới với sequence **1** và đọc lại **3,5 kW**. Đọc GI phục hồi thực hiện trong guest. Master ngoài guest đồng thời đã kiểm luồng live/stale/reconnect, WAN bị từ chối và replay qua LAN. Bài Runtime restart chạy sau khi tải IPC và sampler chính kết thúc.
- Archive boot đầu giữ cursor **3** qua Runtime restart rồi SIGKILL Connector. DB chính có cursor **0**, WAL **20.632 byte**. Boot sau mở cùng đĩa, phục hồi cursor **3**, replay mẫu **4–7** và giữ cursor **7** qua lần Runtime restart tiếp theo. Boot ID khác nhau, SQLite không có fault.
- IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3** mỗi boot, WAN mất lease và phục hồi. Trong cửa sổ tải được sampler đo, RAM khả dụng thấp nhất **111.028 KiB**, peak PSS Connector **5.882 KiB**. Gói ARM64 **2.650.535 byte**, SHA-256 đã đối chiếu và executable trong gói trùng byte với executable trong guest. Evidence đạt ở `build/evidence/qemu-arm64-iec104-connector-recovery-256mib-r3/`.
- Lượt QEMU đầu bộc lộ guard cần chấp nhận `degraded`. Lượt thứ hai bộc lộ giả định test giữ P-out **2,5 kW** sau pha điều khiển. Source cuối đối chiếu GI với giá trị projection hiện hành trước crash, rồi dùng giá trị fixture **3,5 kW** sau restart. Giữ nguyên deadline, điều kiện crash, cursor và topology.
- `source-inputs.sha256` khóa bảy file source/test/runner/dependency của checkpoint, đã xác minh lại sau test. Worktree local trên `e0008b24c57d`, chưa commit/push hoặc chạy hosted CI. Board/HIL, UTC thật, provisioning service và nối publisher từ vòng poll production còn mở.

## B6 · Phục hồi khi worker IPC của Connector dừng

Connector đọc trạng thái worker của Runtime QueryClient. Khi worker chết
hoặc báo lỗi giao thức/clock, Connector rút snapshot khỏi IEC104, retire
sở hữu socket cũ và tạo một phiên xác thực mới. Backoff dùng monotonic
clock ở các mốc 250, 500, 1.000 và 2.000 ms. Một snapshot mới được chấp
nhận mới reset bộ đếm. Sequence đã công bố vẫn được giữ để phiên mới
không phát lại mẫu cũ vừa bị rút. Mất peer trong khi worker còn sống tiếp
tục theo deadline và freshness hiện hành.

Boot identity, time namespace và clock continuity được giữ xuyên các
lần thay client. Lỗi không thể phục hồi hoặc hết bốn lượt thử liên tiếp
làm Connector thoát mã 1 để supervisor xử lý. Tạo lại session chỉ dành
cho query telemetry. Profile 256 MiB của Runtime cấp một session cho mỗi
principal. Runtime có thể trả `busy` trong lúc session cũ chờ hết hạn
5 giây. Connector giữ phiên vừa tạo và thử lại theo nhịp đọc.
Wire, ACL, file config, IEC104 mapping và vòng đời
archive giữ nguyên. Fixture stdin có thể yêu cầu mô phỏng lỗi lấy mẫu
clock để kiểm lifecycle và quality qua chính tiến trình Connector.

Native trên Ubuntu VMware đạt ba ca process Connector và IPC. Connector
trả quality IEC104 `0x80` trong lúc mất clock, giữ INVALID khi chỉ có mẫu cũ
và trả GOOD khi nhận sequence mới. Sau restart Runtime, cùng một Connector
nhận epoch mới. Thiếu clock kéo dài thoát mã 1 sau bốn lần tạo lại client.
Thay đổi time namespace thoát mã 1 ngay, không tạo lại client. Bộ query
32/32 đạt, gồm peer đã xác thực gửi reply multipart lỗi. Bộ TimeClient
9/9 đạt. [Bằng chứng native](../../build/evidence/review-b6-b7-20261212/native-evidence.tar.gz).
