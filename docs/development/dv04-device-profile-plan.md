# DV04 Profile meter và inverter

## Mục tiêu

Thay mapping mock của DV03 bằng profile version hóa và golden vector từ thiết bị đã có trong Aster. Tầng profile đọc dữ liệu Modbus và tạo canonical point. Profile giữ riêng với `hardware.json` và cấu hình công trình. Xác nhận chức năng phần mềm trên QEMU ARM64 256 MiB với hai Ethernet và để tunnel cho mốc riêng.

## Lát triển khai

1. **DV04.1 meter mẫu.** Chọn Schneider PM5300 cho lab vì Aster có đường đọc FC03, phù hợp với transport hiện tại. Port tập điểm `voltage_l1_n`, `active_power_total`, năng lượng import/export và `frequency` trong catalog DV03. Đối chiếu nguồn `components/edge_monitor/profiles/schneider_pm5300.cpp`. Khai báo mapping read-only version 1 dạng file JSON. Giữ register offset zero-based, cặp IEEE-754 MSW-first, hệ số W/Wh và dấu theo từng point. Chưa chốt model/firmware thật hoặc quyền điều khiển.
2. **DV04.2 validator và decode.** Đặt loader và validator profile trong `libs/profiles/`, dùng helper đọc file có trần và JSON/parser hiện hữu. Kiểm schema, giới hạn block, address/count, kiểu dữ liệu, điểm trùng/không biết, scale hữu hạn và khả năng chứa output trước khi apply. Decoder tạo sample `invalid_value` khi gặp NaN/Inf. Register block lỗi phải có quality, tránh coi dữ liệu thiếu là 0. Golden vector ghi word order, số âm, 0 hợp lệ, scale, short block và invalid sentinel.
3. **DV04.3 QEMU và inverter.** Ghép một phiên poll meter từ fixture có map thật sang `DeviceSnapshotSlot`. Kiểm partial và stale qua lỗi transport và budget 25% RAM. Chọn inverter tiếp theo sau khi đối chiếu map Aster và yêu cầu FC03/FC04. Kết quả phần mềm đi cùng giới hạn fixture; driver, firmware và dấu PCC thực tế cần bench.

Phạm vi code dự kiến `libs/profiles`, schema, file profile dưới `configs`, native fixture và runner QEMU khi đến CP2. Giữ hardware/schema site, protobuf và file vận hành hiện có. Lưu source/checksum profile và golden cùng technical docs. [DV03](dv03-canonical-point-plan.md) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## Quyết định cho profile PM5300 trong lab

- Descriptor Aster khai báo RTU 9600 8N1. Giữ RTU/FC03 trong profile mặc dù comment đầu tệp nhắc TCP. Dùng ba block telemetry `2699/24`, `2999/94`, `3109/2` theo offset zero-based của đầu vào Aster. Lát này port năm điểm đã có trong catalog. Tách dò identity và các nhóm PF, tariff, apparent power khỏi phạm vi đọc hiện tại. Giữ nguyên dấu của active power theo mẫu nguồn; xác nhận import/export theo wiring/CT là phép kiểm bench.
- Schema riêng v1 cho profile float32 MSW-first, đặt trần 16 KiB, 16 block, 64 điểm và 125 word mỗi block. Dùng key canonical cho point và kiểm offset còn đủ hai word, instance phù hợp, scale hữu hạn, không có block chồng lấn hoặc point trùng. Qua schema/semantic validation mới có kế hoạch đọc bất biến. Giữ chữ ký `read_regular_file` và các loader hiện tại.
- Decoder đọc đúng kích thước response vào output do caller cấp. Phân biệt short response/timeout, exception và NaN/Inf. Khi một block lỗi, chỉ các point của block đó mất giá trị; snapshot vẫn có thể `partial` nếu còn block tốt. Golden trả thanh ghi bằng word cố định lấy độc lập từ file mapping để phát hiện sai địa chỉ, offset, scale và word order.
- Chế độ QEMU `--dv04` áp profile meter trên bus `rs485_1` theo fixture, giữ bus thứ hai và TCP trong chế độ DV03. Kiểm cả ba block đọc được, frequency exception, giá trị hết tuổi và epoch giả lập trong guest cùng tải IPC/WAN/LAN. Model/firmware thật, điều khiển và phần inverter tiếp tục ở lát riêng.

## Kết quả PM5300 (30/11/2026)

- Đối chiếu Aster HEAD `e7dd23d1fc6d`, tệp `schneider_pm5300.cpp` SHA-256 `905667fecdee5fafdf2e9bde8e33ade320d04d8a4aabcfbb43f238b03c2db62c`. Profile `schneider.pm5300` revision 1 SHA-256 `c06cc706aec75a2f7880d238e36a6452080895d6e229a7e98ebbd9b3ee8ea5a9`. Golden source SHA-256 `7321a5c5bd835ef137269387bdc7394458e6c67da4dcdf88724cf6754bc07d14`.
- Native Debug và ASan/UBSan qua **6/6** ca schema/decode, gồm hai word có byte thấp khác 0, công suất **−2500 W**, năng lượng **1250 Wh**, giá trị xuất bằng 0, NaN/Inf, short response, exception, offset và duplicate. Hồi quy domain **9/9**. Lượt PTY native có **8 `good` và 8 `partial`**. [Log native](../../build/evidence/dv04-native/).
- QEMU ARM64 256 MiB boot đạt **1/1**, hai Ethernet virtio, meter **41 `good` và 41 `partial`**, bus RTU thứ hai **82** lượt. TCP khỏe **88** lượt, peer im lặng **34** timeout. IPC **40/40** mỗi dịch vụ, LAN ping **3/3** và WAN khôi phục. `MemAvailable` thấp nhất **120.480 KiB / 208.328 KiB (57,8%)**, swap 0 và không OOM. [Evidence QEMU PM5300](../../build/evidence/qemu-arm64-dv04-pm5300-256mib/).

## Lát inverter Sungrow SG33CX

- Dùng `sungrow_string_inverter.cpp` từ Aster cho case SG33CX trong lab. Profile kiểm device code `0x2c00` ở offset 10 của block FC04 `4989/11` trước khi đọc telemetry `5002/43`. Thử điện áp pha L1, công suất AC tổng, tần số và điện năng phát ngày/tổng. Giữ điểm import/export của meter tách khỏi generated counters của inverter.
- Schema v2 riêng giữ nguyên v1. V2 mô tả identity, FC04 và kiểu `uint16`/`uint32` theo point, word LSW-first cho kiểu hai word và sentinel all-ones. Loader dùng cùng budget và semantic checks. Bổ sung FC04 vào `PtyRtuPool` qua cùng owner, deadline và đường kiểm output của FC03. Khớp identity trước khi phát mẫu `good`. Các lệnh ghi, MPPT mở rộng và model khác theo mốc riêng.
- Golden native kiểm hai format, word order, scale, sentinel, sai device code và quyền chỉ đọc. CP2 dự kiến chạy PM5300 và SG33CX trên hai bus khai báo, giữ TCP và IPC dưới tải 256 MiB. Gate HIL sẽ kiểm đúng model/firmware khi có thiết bị.

## Kết quả SG33CX và chạy cùng PM5300 (30/11/2026)

- Đối chiếu Aster HEAD `e7dd23d1fc6d`, tệp `sungrow_string_inverter.cpp` SHA-256 `80ceb46b461049193dd551ed4b990eea56fdace77b20534ca0ab78465ce10ec7`. Profile revision 1, schema v2, SHA-256 `102dedf5b875b605612b4b36342dc27b3c79e5adc95f71c5c40fc0f6d2f68641`. Golden source SHA-256 `e08f04caef3a94adf3adeba6f8c357dd5f63bdd6681159e921fb6ca656543b3e`.
- Native Debug và ASan/UBSan **9/9** mỗi bản cho profile v1/v2. Hồi quy domain **9/9**, `build-variant-contract` **1/1**. Qua hai PTY, validator từ chối code khác, chấp nhận `0x2c00`, rồi mỗi profile publish **8 `good` và 8 `partial`**. [Log native](../../build/evidence/dv04-native/).
- QEMU ARM64 đạt **1/1**. PM5300 `rs485_1` và SG33CX `rs485_2` mỗi profile publish **41 `good` và 41 `partial`**. SG33CX xác minh identity qua FC04. Sentinel hai độ rộng làm điện áp và công suất mất value, trong khi tần số và năng lượng vẫn đọc được. TCP khỏe **88** lượt, peer im lặng **33** timeout, IPC **40/40** mỗi dịch vụ, LAN ping **3/3** và WAN phục hồi. `MemAvailable` thấp nhất **116.676 KiB / 208.328 KiB (56,0%)**, swap 0 và không OOM. [Evidence QEMU hai profile](../../build/evidence/qemu-arm64-dv04-meter-inverter-256mib/).

Phạm vi DV04 hiện là hai profile telemetry đọc trên simulator. HIL, đối chiếu firmware, và lệnh điều khiển có checkpoint riêng. Mốc phần mềm tiếp theo là [DV05 tiến trình PCS/BESS](dv05-pcs-bess-plan.md).
