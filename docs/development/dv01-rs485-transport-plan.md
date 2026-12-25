# DV01 Transport RS485 theo inventory

## Mục tiêu và ranh giới

Triển khai phần đầu DV01 sau khi hai đường PTY và libmodbus RTU đã chạy trên ARM64 QEMU. Mỗi ID RS485 có tối đa một transport owner trong composition lab. Tham chiếu chuẩn Aster cho point catalog đã có, phần mapping điểm thuộc DV03/DV04. `ResourceOwner` hiện chỉ quản lý metadata, active/release. Giai đoạn này cần contract đọc riêng và dùng lại `ResourceOperation` cho deadline monotonic, cancellation.

## Các lát triển khai

1. **DV01.1 chọn topology và lifecycle.** Tái dùng inventory RS485 đã validate và ID làm khóa. Lab khai báo mapping PTY theo ID trong fixture riêng. Kiểm duplicate ID/endpoint và cleanup khi một bus lỗi. Chỉ mở PTY trong composition được chọn tường minh. Profile `linux_termios` vẫn dành cho backend `kernel_rs485` và nghiệm thu board. Không đổi hardware schema.
2. **DV01.2 đọc RTU theo bus.** Bọc context libmodbus theo RAII trong adapter đã chọn, giữ một kết nối mỗi bus, áp ngân sách còn lại cho thao tác đọc. Chạy golden read, exception và timeout, kiểm thêm một bus timeout trong khi bus khác đọc được. Tách lỗi hợp đồng, I/O và timeout khỏi giá trị sample, tránh sinh data `GOOD` khi thiếu trả lời. Simulator dùng register fixture phi sản phẩm. Giữ contract ZeroMQ hiện có.
3. **CP1/CP2.** CP1 kiểm topology 1/2/3 bus, từng owner shutdown sạch và deadline trong nhóm hẹp. CP2 chạy hai NIC WAN/LAN và các bus mô phỏng trong guest 256 MiB. Đo `MemAvailable` dưới tải đồng thời với tiêu chí 25% và đọc snapshot IPC. Giai đoạn sau mới đưa point vào Runtime snapshot theo schema/version, và đo parity/DE/RE trên board khi có.

Phạm vi dự kiến gồm adapter sau `libs/protocols/modbus/`, fixture dưới `tests/`, tool build QEMU khi cần và technical docs. Scope đầu giữ API/schema IPC, file lưu bền và package production. Khóa dependency trước khi đưa vào target production. [Bằng chứng PTY và RTU](qemu-arm64-pty-plan.md).

## Quyết định cho composition lab

- `PtyRtuPool` nhận profile đã validate và mapping ID → PTY tường minh. Chỉ nhận PTY slave trên devpts. Khóa `flock` trước khi cấu hình tty, sở hữu cả descriptor lẫn context bằng RAII và rollback toàn bộ nếu một bus không mở được. Mỗi bus có lock giao dịch riêng. Lệnh cạnh tranh trên cùng bus nhận `busy`.
- Hỗ trợ đọc holding register và input register. Dùng deadline monotonic còn lại cho response timeout, tắt byte timeout và libmodbus retry. Với cấu hình PTY 9600 baud 8N1, adapter kiểm đủ thời gian trên dây cho request, response và khoảng cách frame trước khi gửi. Thiếu ngân sách thì trả timeout và giữ nguyên bus. Chỉ công bố giá trị khi đọc đủ và thao tác còn hợp lệ. Exception RTU đã nhận đầy đủ cho phép đọc tiếp.
- Timeout hoặc lỗi wire sau khi gửi làm cách ly phiên PTY của bus. Phản hồi muộn có thể đến khi master cũ còn sống. Trong LAB, Runtime thử phục hồi mỗi 500 ms trở lên. Chỉ sau khi kernel báo hangup trên descriptor cũ, Runtime mới bàn giao khóa và thử mở lại endpoint đã khai báo. Phiên mới phải cùng devpts, số terminal, chủ sở hữu, quyền truy cập và lấy được khóa độc quyền. Đây là contract của PTY do LAB quản lý. RS485 vật lý cần contract riêng về điều kiện kết thúc phiên và phản hồi muộn.
- Thêm target libmodbus opt-in chỉ trong build test. `--dv01` của runner khởi động tải RTU trước tải IPC và kiểm tải còn hoạt động trong lúc WAN mất lease rồi phục hồi. Giữ giới hạn hai Ethernet, RAM 256 MiB và ngưỡng dự phòng 25%.

## Kết quả checkpoint

Native Debug, Release, ASan/UBSan và TSan Clang 19 đều đạt **3/3** profile **1/2/3 RS485** với hai Ethernet. Fixture đọc golden register theo bus, kiểm exception rồi đọc lại, từ chối mở trùng PTY, thử lỗi khi mở bus cuối và mở lại được sau khi giải phóng khóa. Bus im lặng nhận timeout. Với profile nhiều bus, bus khỏe hoàn tất trong khi bus im lặng vẫn đang chờ. Thao tác kế tiếp trên bus timeout từ chối phục vụ dù simulator đã gửi phản hồi muộn. Sanitizer kiểm code dự án trong phạm vi fixture, dùng thư viện libmodbus nhị phân đóng gói. `build-variant-contract` đạt **1/1**. Evidence tại [`dv01-native`](../../build/evidence/dv01-native/).

QEMU ARM64 Release đạt **1/1** với ARM Cortex-A53, hai NIC virtio trực tiếp, 256 MiB và đồng hồ ảo TCG. Fixture `check` xác nhận timeout cách ly và fixture `serve` đọc **81 lần/bus**. Số lượt đọc trên từng bus tăng từ **1 → 5 → 9 → 21** tại các mốc bắt đầu IPC, trước mất lease, khi WAN mất lease và sau khi khôi phục lease. Snapshot Runtime **40/40**, owner status Manager **40/40** và ping LAN **3/3**. Bài tải chấp nhận trạng thái `degraded` của Runtime lab. RTU ở tiến trình riêng nên số đọc được báo theo fixture.

Ngưỡng thấp nhất qua 100 mẫu là **116.328 KiB** trên **208.332 KiB** `MemTotal` (**55,8%**), swap 0 và kernel không báo OOM. PSS cao nhất của tiến trình gồm cả RTU client và simulator là **2.619 KiB**. Evidence gồm [`result.txt`](../../build/evidence/qemu-arm64-dv01-256mib/result.txt), [`dv01-check.json`](../../build/evidence/qemu-arm64-dv01-256mib/dv01-check.json), log ELF và checksum trong thư mục cùng cấp.

Đo parity, DE/RE, thời gian khôi phục khi cắm lại bus và nghiệm thu driver `kernel_rs485` chờ board thật. Bước QEMU kế tiếp là [DV02 TCP pool và scheduler](dv02-tcp-pool-scheduler-plan.md).
