# DV05 PCS/BESS telemetry và feedback

## Mục tiêu

Dùng thiết bị mô phỏng để kiểm snapshot PCS/BESS, capability và trạng thái readback theo roadmap. Giữ QEMU ARM64 256 MiB, hai Ethernet WAN/LAN và tunnel cho mốc riêng. HIL sẽ chọn thiết bị và firmware cụ thể khi có bench.

## Các lát triển khai

1. **DV05.1 telemetry đọc-only.** Dùng profile Aster `components/edge_monitor/profiles/eh12_emu.cpp` làm nguồn tham chiếu ban đầu vì có khai báo PCS qua Modbus TCP và block aggregate riêng. Đối chiếu địa chỉ, source quality, dấu và hệ số của SOC, công suất pin và trạng thái. Bổ sung FC04 cho TCP trên cùng connection owner và deadline. Chọn format profile có version để biểu diễn số có dấu MSW-first, giữ tương thích profile v1/v2. Golden độc lập phải có mẫu charge, discharge, 0, mất block và giá trị ngoài miền.
2. **DV05.2 capability và feedback.** Mô tả trạng thái sẵn sàng, chiều công suất, giới hạn và nguồn feedback trong type domain/Runtime. Snapshot thiếu, stale, binding cũ hoặc không đủ capability không được dùng để xác nhận readback. Kiểm ranh giới giữa accepted, dispatched, readback-verified và effect-observed bằng kịch bản có deadline. Chưa nối lệnh ra transport thiết bị thật khi chưa có arbitration và policy điều khiển tương ứng.
3. **DV05.3 CP1/CP2.** Native golden và kịch bản lỗi xác minh decoder và feedback. QEMU dùng peer loopback, giữ meter, inverter, peer TCP im lặng, WAN/LAN và IPC. Đo `MemAvailable` tối thiểu 25%, swap 0, không OOM. Kiểm lệnh trong fixture cách ly thuộc checkpoint control riêng, cùng ca stale, mismatch và owner loss. Ghi evidence HIL cho write/readback thật khi có thiết bị đúng phiên bản.

Phạm vi dự kiến `libs/profiles`, `libs/protocols/modbus`, domain/Runtime feedback, schema profile, golden và runner. Hardware topology vẫn đến từ file. Tách config profile khỏi station config và giữ API IPC hiện hành đến mốc projection tương ứng. [DV04](dv04-device-profile-plan.md) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## EH12 EMU trong lab

- FC04 `100/53` chứa SOC, SOH, trạng thái, giới hạn chiều sạc/xả và công suất pin. Giữ convention Aster `IR125..126` signed MSW-first, mỗi đơn vị 100 W, âm sạc và dương xả. Áp miền SOC/SOH 0–100% và trạng thái 0–5 theo Aster. Schema profile v3 mô tả mapping TCP, signed 32-bit, MSW-first và miền giá trị chuẩn. V1/v2 tiếp tục dùng validator riêng.
- Lỗi pack tổng hợp từ `203/1` và các word cảnh báo trong `218/20`, giống hàm nguồn Aster. Thiếu một trong hai response làm điểm `battery.fault` mất giá trị. `0xffff` trong một word unsigned không tự động là sentinel v3. Giữ raw signed all-ones là `−1` trước scale cho `battery.active_power`. Fixture link profile v3 với simulator TCP riêng.
- Driver TCP thêm `read_input` dùng connection, mutex và deadline đang có. QEMU giữ hai worker TCP chia sẻ cho ba peer, hai RTU profile, và bài WAN/LAN hiện tại. Checkpoint kiểm charge/discharge/idle, dữ liệu ngoài miền, trạng thái faulted và block health trả exception. Chỉ tính readback/điều khiển khi có evidence riêng.
- Bộ đánh giá feedback chỉ nhận snapshot đúng binding, các sample `good` còn tuổi, giới hạn được cấp từ cấu hình tin cậy và trạng thái vận hành. Giới hạn hiệu lực bằng giá trị nhỏ hơn giữa thiết bị báo và cấu hình. Fault ưu tiên hơn đánh giá sẵn sàng. State EH12 0–1 cho `inactive`, 2–5 cho phép đánh giá `ready` nếu dữ liệu đầy đủ. Bộ đánh giá không cấp quyền điều khiển.

## Theo dõi bằng chứng lệnh trong Runtime

- Thêm `StorageCommandTrace` trong domain để Runtime giữ trạng thái của một intent đã qua arbitration. Mỗi trace gắn command ID, binding thiết bị, thế hệ owner và deadline monotonic. Chấp nhận trace từ snapshot `ready` trong giới hạn có hiệu lực. Tầng này nhận sự kiện dispatch từ executor, không tự gửi lệnh.
- Readback cần đúng command ID, setpoint theo W, còn độ tươi và mốc từ dispatch đến deadline. Quan sát hiệu ứng cần snapshot có sequence mới hơn baseline, binding đúng, dữ liệu tốt lấy sau readback và công suất đo trong tolerance có cấu hình. Owner đổi hoặc deadline đến sẽ đóng trace đang mở. Sự kiện sai thứ tự, dữ liệu thiếu/stale hoặc readback mismatch không nâng trạng thái.
- Kiểm trực tiếp lifecycle và lỗi ở native, rồi ghép kịch bản lab readback vào checkpoint riêng. Lệnh ghi qua TCP, production authority và HIL vẫn có gate sau.

## Checkpoint readback qua socket lab

Giữ cùng `TcpPool` và scheduler của EH12. Fixture mô phỏng dispatch rồi trả một setpoint sai và một setpoint đúng từ block FC03 riêng của simulator. `StorageCommandTrace` phải giữ `dispatched` với giá trị sai, chỉ ghi `readback_verified` sau response đúng và chỉ ghi `effect_observed` khi lần poll FC04 kế tiếp cho công suất sạc mới. Fixture tạo giá trị readback độc lập với target của trace. Ghi các mốc xác nhận trong evidence QEMU. Gate này dùng dispatch mô phỏng và đường đọc FC03/FC04, với HIL và transport ghi ở checkpoint riêng.

## Kết quả native và đường đọc đầu tiên (30/11/2026)

- Nguồn Aster HEAD `e7dd23d1fc6d`, tệp `eh12_emu.cpp` SHA-256 `6d38f7c86df76f82f484aaeb3bbc77582d4351433e7be83ada7a50d90b969bea`. Profile revision 1 schema v3 SHA-256 `e1f6c40b8dacfde013d08924b619b885bbd09a01d2b714e237ac512d806e1d61`.
- Profile và health decoder đạt **12/12** ở Debug và ASan/UBSan. Domain gồm snapshot, readiness và trace đạt **15/15** ở Debug, ASan/UBSan và TSan. Fixture native cuối kiểm đủ tám kịch bản PCS, từ chối readback −300 W, xác minh −200 W và quan sát công suất tương ứng ở snapshot sau. [Log native](../../build/evidence/dv05-native/).
- Lượt QEMU ARM64 telemetry đầu tiên qua **1/1**. EH12 **88** lượt, **11** lần mỗi kịch bản, cùng hai profile RTU, TCP peer im lặng, IPC **40/40** mỗi dịch vụ, LAN **3/3** và WAN phục hồi. RAM thấp nhất **118.188 KiB / 208.332 KiB (56,7%)**, swap 0 và không OOM. [Lượt QEMU telemetry](../../build/evidence/qemu-arm64-dv05-eh12-256mib/).

## Kết quả cuối CP2 feedback ARM64 (30/11/2026)

- QEMU đạt **1/1** với 256 MiB, hai Ethernet virtio, hai bus RTU và ba TCP peer được phục vụ bởi hai worker. EH12 có **88** lượt poll qua các pha mạng, **11** lượt cho mỗi kịch bản. PM5300 và SG33CX mỗi profile **41 `good` và 41 `partial`**. TCP thường **88** lượt đọc, peer im lặng **33** timeout.
- Bằng chứng `feedback` ghi `accepted`, `simulated_dispatch`, `rejected_mismatch`, `readback_verified` và `effect_observed` đều đạt. Setpoint fixture trả sai rồi đúng qua FC03. Hiệu ứng dùng snapshot FC04 tiếp theo trong cùng `TcpPool`; timestamp và sequence được kiểm trước khi nâng trạng thái.
- IPC Runtime và Manager **40/40** mỗi dịch vụ, LAN ping **3/3**, WAN khôi phục. RAM thấp nhất **119.984 KiB / 208.332 KiB (57,6%)** trong 100 mẫu, swap 0, không OOM. Golden source cuối SHA-256 `73f4b3987a638f4e6640cab185cc6f9328a7f8253c4304e30d6d8c1a6fab2a13`. [Evidence QEMU feedback](../../build/evidence/qemu-arm64-dv05-eh12-feedback-256mib/).

Checkpoint này ghép bằng chứng từ đường đọc và sự kiện dispatch mô phỏng. Ghi qua thiết bị thật, xác nhận trên bench và arbitration với nguồn lệnh thật có gate riêng. Mốc QEMU tiếp là [DV06 ngân sách fleet](dv06-fleet-capacity-plan.md).
