# Kiểm đường serial PTY trên QEMU ARM64 256 MiB

Theo mục 2.4 và W2 của kế hoạch tổng, kiểm hai chiều byte stream serial qua PTY trước khi gắn simulator Modbus RTU và Runtime. Dùng guest 256 MiB hiện có, tối đa hai Ethernet WAN/LAN, giữ tunnel sang giai đoạn sau.

1. Tùy chọn runner `--pty-probe` dựng devpts trong guest và chạy fixture trước checkpoint WAN/LAN. Mỗi ID RS485 trong file hardware nhận một cặp PTY riêng. Mở ở chế độ raw, kiểm termios 9600 8N1 và gửi chuỗi byte ngắn hai chiều với deadline. Ca nhiều cổng kiểm không thấy dữ liệu của cổng khác.
2. Ghi kết quả truy vấn ioctl RS485 trên PTY để xác định phạm vi mô phỏng. Profile tách đường mô phỏng khỏi production. Checkpoint này xác minh byte stream và cách ly cổng. Tích hợp Modbus, timing điện và DE/RE thuộc các mốc sau.
3. Sửa runner/fixture QEMU, giữ nguyên schema, dịch vụ, định dạng file và ABI. Kiểm cú pháp rồi chạy một lượt QEMU ARM64 có cả probe PTY và checkpoint direct virtio. Báo riêng kết quả PTY và số đo trong bài WAN/LAN.

## Kết quả PTY

QEMU ARM64 **1/1**. `rs485_1` và `rs485_2` đều đạt **2/2 chiều** ở 9600 8N1 raw, mỗi cổng có cặp descriptor riêng. `TIOCGRS485` trả `ENOTTY` trên cả hai PTY. Sau probe, checkpoint direct virtio đạt LAN **3/3**, IPC **40/40** mỗi dịch vụ, RAM khả dụng thấp nhất **116.016 KiB**, swap 0 và không OOM. Evidence ở `build/evidence/qemu-arm64-pty-256mib/`.

## Probe Modbus RTU đọc simulator

Bước tiếp theo của W2/G2 là đọc holding register mô phỏng qua hai PTY. Runner `--rtu-probe` dùng libmodbus ARM64 được pin cho lab. Client và simulator có context riêng trên mỗi bus. Tái sử dụng PTY khai báo theo hardware JSON. Mỗi bus đọc hai thanh ghi có giá trị fixture riêng, sau đó kiểm exception và timeout. Probe chỉ mở PTY trong guest, thăm dò bằng function 0x03 và ghi log kết quả. [API đọc holding register](https://libmodbus.org/reference/modbus_read_registers/) · [Response timeout](https://libmodbus.org/reference/modbus_set_response_timeout/).

Sửa fixture và runner QEMU, dùng gói ARM64 riêng dưới `build/`. Không cần migration vì chưa đổi schema, transport hay package ứng dụng. CP2 chạy `--direct-virtio --rtu-probe` trong guest 256 MiB, tách số đo WAN/LAN khỏi probe serial. Gắn dữ liệu simulator vào canonical point của Runtime là milestone sau.

**Kết quả** libmodbus ARM64 `3.1.10-1ubuntu1` chạy **1/1**. `rs485_1` đọc `[100, 200]` và `rs485_2` đọc `[101, 201]`. Cả hai trả đúng lỗi exception illegal-address và timeout khi simulator không trả lời. Thư viện và header lấy từ hai gói ARM64 đã pin cho lab, hash ở `build/qemu-arm64/rtu-debs.sha256`. Checkpoint WAN/LAN tiếp theo đạt IPC **40/40** mỗi dịch vụ, LAN ping **3/3**, `MemAvailable` thấp nhất **114.640 KiB** trên `MemTotal` **208.332 KiB**, swap 0 và không OOM. Evidence ở `build/evidence/qemu-arm64-libmodbus-rtu-256mib/`.

Tiếp nối theo DV01 là một transport owner cho mỗi RS485 bus từ inventory. [Phạm vi DV01](dv01-rs485-transport-plan.md).
