# CP0.3G — giảm cấp phát IPC trên profile 256 MiB

Ngày 29/11/2026. Người dùng duyệt giảm cấp phát ở Runtime, thử cap thấp hơn và đo lại trên QEMU.

## Encode và tương thích

- Runtime giữ snapshot trong cache của socket owner. Mỗi reply mượn payload trong lúc encode và dựng header riêng cho request. Pending và ZeroMQ chỉ nhận frame sở hữu buffer, nên đổi hoặc xóa cache không ảnh hưởng reply đang chờ.
- Codec dựng một Protobuf envelope cho mỗi frame, kiểm kích thước rồi xin credit trước khi cấp phát đầu ra. Cùng đường encode phục vụ buffer transport, `encode_into` và `encode`. Bước kiểm kích thước riêng trước khi encode vẫn dùng trong luồng status chuẩn cần xác minh cả lớp RPC.
- Profile 256 MiB thương lượng tối đa 32 KiB cho reply thường của Runtime và Manager. Server Manager áp cap này cho reply thường cả khi Hello báo 160 KiB cho credential. Binary bundle vẫn tối đa 128 KiB và giữ slot đến ACK. HWM và wire format giữ nguyên.
- Client query-only cũ tiếp tục thương lượng qua Hello. Reply vượt cap thông báo `resource_limit`. Mọi phần mở rộng wire cần chạy lại ca lớn trước khi đưa vào profile 256 MiB.

Điểm bật profile và contract nằm trong [Runtime query](ipc-query-transport.md#profile-256-mib) và [Manager IPC](manager-config-ipc.md#profile-256-mib).

## Phạm vi nghiệm thu

CP1 chạy bốn executable IPC ở Debug. Smoke QEMU x86_64 chạy guest 256 MiB, không có swap. Guest lấy mẫu `MemAvailable` mỗi khoảng 10 ms trong khi executable chạy. Kết quả dùng để so với [baseline CP0.3F](vp03-cp0.3f-256mib-low-memory-profile-plan.md), gồm cả số frame chờ đọc để thấy ảnh hưởng của kích thước frame và các hàng đợi transport.

Buildroot và OTA đang ở bước chuẩn bị đóng gói. Khi có image đích, đo chung IPsec, Modbus/IEC104 và OTA theo [tiêu chí profile 256 MiB](../../packaging/buildroot/README.md#profile-ram-256-mib). Guest smoke hiện thời chỉ có kernel, initramfs và workload IPC.

## Kết quả

| Kiểm thử | Kết quả |
| --- | --- |
| Debug trên WSL | **158/158** gồm codec/projection 40, Runtime query 27, status 39 và Manager IPC 52 |
| QEMU 8.2.2 x86_64, 2 vCPU, 256 MiB | **8/8** qua bốn lượt boot, 0 swap, log không ghi OOM |
| Runtime 133 tài nguyên | Snapshot **11.957 byte** |
| Manager Network v2 | 64 Ethernet, 16 CIDR bảo vệ và tối đa 32 luật ở mỗi nhóm. Desired **18.464 byte**, ApplyDelivery **18.629 byte**, cả hai qua cap mới |
| Manager credential | Bundle 128 KiB, kiểm slot toàn server, BUSY và ACK lặp |

Với 8 route Manager và 4 route Runtime, fixture transport HWM 4 giữ cùng 90 frame chưa đọc như CP0.3F. Host và guest đều đo **2,8125 MiB** payload chờ, giảm 50% từ **5,625 MiB** ở cap 64 KiB. Client đọc nhanh ở cả hai tiến trình vẫn phản hồi. FD parent về 4 và ledger hai process về 0 sau khi đóng. Đây là số payload của fixture tại trần frame. Số đo RSS và RAM toàn hệ thống cần báo riêng.

QEMU thấy `MemTotal` **213.356 KiB**. Mức `MemAvailable` thấp nhất theo mẫu trong các workload là **146.708 KiB** (khoảng 143 MiB), từ 36 mẫu ở lượt Manager/IPC pressure. Tiêu chí 25% áp ở lần đo image và tải sản phẩm. Log, JUnit, kết quả sampling và checksum input QEMU nằm trong `build/evidence/vp03-cp0.3g/`. Lệnh smoke cục bộ dùng `bash build/cp03f-qemu-smoke.sh` từ root repo.
