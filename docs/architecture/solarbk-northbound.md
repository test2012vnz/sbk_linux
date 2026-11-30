# SolarBK legacy Modbus TCP

Profile `solarbk.legacy-v1` giữ wire contract Aster ở commit `e7dd23d1fc6d`. Encoder [SolarBkHeader](../../libs/protocols/modbus/include/sbk_edge/modbus/solarbk_registers.hpp) sinh 61 word bất biến từ một capture. FC04 dùng địa chỉ PDU zero-based. Số nhiều word dùng low-word first. Mỗi word truyền high-byte first, kể cả cặp ký tự trong chuỗi. Tên profile, thanh ghi và đơn vị có phiên bản riêng với EVN.

| IR | Kiểu | Nội dung |
| --- | --- | --- |
| 0–9, 10–19 | chuỗi 20 byte | `BELINK V3` và số serial, zero padding |
| 20, 21–22 | U16, U32 | Device type 42 và UTC epoch seconds |
| 23–24, 25–26 | U32, I32 | Công suất phát W và công suất phản kháng var |
| 27–28, 29–32 | U32, U64 | Điện năng phát trong ngày và tổng, làm tròn theo kWh |
| 33–35 | U16 mỗi trường | Số inverter tối đa 30, meter tối đa 15, irradiation gửi 0 theo encoder Aster |
| 36–37, 38–41 | U32, 2 × I32 | Công suất thiết kế W, hai giá trị reactive adjustment hiện gửi 0 |
| 42, 43–44 | U16, U32 | Cờ feedback và công suất PV điều khiển được W |
| 45–46, 47–50 | I32, 2 × U32 | Công suất đo PCS, khả năng sạc và xả W |
| 51–54, 55 | U32, I32, U16 | Trần PV và setpoint PCS đã readback W, bitmask nguyên nhân |
| 56–57, 58, 59–60 | I32, U16, I32 | Công suất đo PV W, generator relay (0 ở bước này), công suất PCC W |

PCC dương là nhập lưới. PCS dương là xả. PV dương là phát. Workbook còn ghi IR25–26 là U32 và IR59–60 reserved. Wire dùng I32 cho IR25–26 và IR59–60 theo encoder, `aster_gateway_contract.hpp` và golden Aster. Trường số làm tròn nửa ra xa 0 rồi chặn vào miền số nguyên tương ứng, kể cả U64 trên ngưỡng signed. NaN và infinities thành 0 trên dây. Encoder chỉ nhận feedback đã chuẩn hóa ở biên. Presence, quality, safety và readback do nguồn capture xác định.

## Device map và coverage

| Vùng FC04 | Bố cục legacy |
| --- | --- |
| IR0–99 | Gateway header IR0–60 và vùng 0 IR61–99 |
| IR100–3699 | 30 slot inverter, 120 word mỗi slot |
| IR3700–5499 | 15 slot meter, 120 word mỗi slot |
| IR5500–5649 | 5 slot 30 word dành cho irradiation, trả 0 theo encoder Aster hiện hành |

`SolarBkInputMap` nhận inventory tối đa 300 thiết bị trong phạm vi checkpoint. Inventory phải có ID duy nhất và binding thuộc Runtime epoch của capture. Hai vùng inverter/meter lấy các ID nhỏ nhất theo thứ tự tăng dần trong từng class. Khi cấu hình đổi, owner xây map mới và publish cùng capture. Thêm hoặc bỏ ID có thể đổi vị trí slot liền sau theo quy ước Aster. Diagnostics trả số thiết bị cấu hình, số slot mỗi class, số irradiation cấu hình và ID ngoài map theo thứ tự tăng dần. Loại thiết bị khác như PCS vẫn có thể đóng góp vào header.

Mỗi slot giữ tên sản phẩm, serial, model code và cờ online ở offset 0–21. Tên dùng metadata product nếu có, nếu trống lấy profile ID và cắt ở 20 byte. Mapping model code đã xác minh gồm SMA SunSpec 8, Sungrow grid-tie 14, Mikro DPM380 1 và PM5300 38. Profile chưa map giữ vị trí theo ID và dùng code 0. Tên, serial và code tồn tại khi offline, phần còn lại trả 0.

- Inverter dùng offset 24–48 cho hai energy counter kWh, active/reactive/apparent power, power factor nhân 1.000, dòng, áp, tần số, nhiệt độ, operating word 1 và fault word 1. MPPT count ở offset 58, tối đa 16. Từ offset 59 có ba word điện áp U16, dòng I16 và công suất I16 cho mỗi instance 1-based, đều nhân 10.
- Meter dùng offset 22–72 cho dòng, áp, tần số, công suất tổng và từng pha, cùng power factor nhân 1.000. Energy ở các offset 74, 82, 90, 92, 94, 102 theo Wh, VAh hoặc varh. Meter role tại offset 110. Ba giá trị trung bình pha của legacy chia cho ba, dùng 0 ở pha unavailable. Công suất trong slot dùng giá trị canonical của thiết bị.
- Snapshot gắn sai binding hoặc mới hơn capture bị bỏ khỏi slot. Từng điểm được kiểm quality và tuổi lúc đọc. Slot còn điểm good giữ online ngay cả khi một điểm khác unavailable. Giá trị vắng, stale và lỗi có wire zero của legacy. Dữ liệu nguồn vẫn giữ đúng quality.

Đọc FC04 cho phép 1–125 word, kể cả dải qua ranh giữa header và thiết bị hoặc giữa các slot. Hàm chọn trực tiếp dải slot giao với cửa sổ và chỉ đọc điểm cần thiết. Map giữ header 61 word, metadata và tham chiếu bất biến cho tối đa 45 slot có dữ liệu. Listener dùng bộ đệm 125 word trên stack. Các bổ sung PointId tương thích catalog hiện có và giữ nguyên schema.

## Capture và route lab

`--nb03-solarbk` thêm Unit 100 cùng socket LAN với EVN 101/102. Lab đọc serial, công suất thiết kế và inventory thiết bị từ fixture. Từ cùng lượt capture của hai PM5300, SG33CX và EH12, lab kiểm binding và tuổi điểm, ghi power đã quan sát và hai energy counter của PV. Thiếu sample PCC trả zero ở IR59–60 và giữ metadata slot meter với online 0. Header hết tuổi theo mốc sớm nhất của các mẫu đã dùng và trả exception 4. Khi tiếp nhận capture mới, mỗi request dùng một bản bất biến.

Vùng ngoài IR0–5649 trả exception 2, quantity không hợp lệ trả exception 3. Presence PV/PCS lấy từ topology của lab, PV data valid từ công suất hiện hành. Bộ nguồn lab chưa cung cấp reactive VAR hay MPPT của SG33CX, giới hạn vận hành từ PCS hoặc readback actuator cho capture này. Các trạng thái chưa có nguồn tương ứng giữ 0 trên wire.

## Holding register và điều khiển

| HR | Đọc FC03 | Dạng ghi hợp lệ |
| --- | --- | --- |
| 0, 1 | Trạng thái bật và tắt | Ghi từng word giá trị 1 để chọn no-limit hoặc fixed 0 W |
| 2 | Mode 0 no-limit, 1 fixed/percent, 2 export SolarBK, 3 external slave, 4 export EVN | Ghi một word chọn mode hoặc FC16 HR2–5 ghi tuple mode, fixed W và % |
| 3–4 | Fixed W U32 hoặc trần PV external đang hiệu lực | FC16 cặp word, mode 3 dùng lệnh external PV đời trước |
| 5 | Phần trăm 0–100 | Một word, Runtime lưu milli-percent |
| 6 | Reserved 0 | |
| 16–19 | Trần PV U32 và target PCS I32 đã commit, kiêm feature probe | FC16 cả bốn word nguyên tử hoặc hai word ở HR16/18 khi hỗ trợ split-target |
| 20 | Trạng thái generator trip, fixture báo 0 | |

Read/write ngoài các cửa sổ hợp lệ nhận exception 2. Gói malformed hoặc giá trị sai nhận 3. Mode sai, protection bị chặn hoặc capture mất hiệu lực nhận 4. Lease bận nhận 6. Peer không có quyền ghi nhận 1. Số nhiều word giữ low-word first, hai byte của từng word giữ big-endian. Mode 3 yêu cầu giữ đúng lease trước khi áp dụng PV hoặc PCS. PCS âm là sạc. Đích wire giới hạn tới 1 GW, sau đó Runtime kiểm tiếp các ngưỡng vận hành cho từng kênh.

FC03 HR16–19 đọc policy sau commit. Cặp được cập nhật nhất quán trong một revision. Split giữ nguyên target kênh còn lại của đúng lease. PCS-only khi chưa có trần PV biểu diễn PV unconstrained trong Runtime. Wire trả sentinel 1 GW nếu có PV. IR42 bit 0 báo external mode, bit 1 heartbeat đang hiệu lực và bit 8 hỗ trợ split. IR55 bit 4 báo external mode thiếu heartbeat. IR51–54 và cờ readback cần trạng thái actuator riêng.

[Runtime SitePolicyOwner](../../libs/control/include/sbk_edge/control/site_policy_owner.hpp) xử lý EVN và SolarBK bằng một arbiter và một revision cho toàn bộ site policy. Connector chuẩn hóa lệnh và đưa revision của policy vào intent SolarBK. Runtime kiểm lại lease, revision, deadline và envelope khi admit, claim và commit. Echo FC06/FC16 báo accepted. Khi mất lease, đổi authority, mất feedback hợp lệ hoặc heartbeat chạm 180 giây, cặp target external bị thu hồi. Hồi phục và reconnect yêu cầu lệnh mới. Kênh điều khiển lab cập nhật policy trong RAM, áp giới hạn mô phỏng PV 33 kW và PCS ±2 kW. Fixture điều khiển người ghi theo địa chỉ peer trên TAP LAN. Nguồn BMS, driver, safety liên động và policy production cần tích hợp riêng.

## Kiểm thử

Native dùng `ctest --test-dir build/linux-debug -R SolarBk --output-on-failure` và cùng nhóm trên `build/linux-asan`. ARM64 build bằng `tools/qemu/build-arm64-wan-lan.sh --nb03-solarbk`. Runner dùng `--direct-virtio --nb03-solarbk` cùng rootfs có RTU/TCP fixture. Master TAP kiểm slot thiết bị, FC03 trước và sau commit, shared lease giữa hai profile, split, mất PCS và disconnect. Native dùng clock tiêm vào để kiểm đúng mốc 180 giây. [Kế hoạch và checkpoint SolarBK](../development/nb03-solarbk-legacy-plan.md).
