# NB03 SolarBK legacy

Mốc này bổ sung profile `solarbk.legacy-v1` cho cùng Connector northbound, theo map Aster tại `e7dd23d1fc6d`. Vùng thử dùng QEMU ARM64 256 MiB và hai Ethernet WAN/LAN. Dùng Unit ID riêng so với EVN. Wire lấy PDU zero-based, word order của số nguyên nhiều word là low-word first. Modbus byte order trong từng word giữ big-endian.

## SolarBK.1 Gateway header

- Đối chiếu workbook `sbk_edge_registers_mapping.xlsx`, `aster_gateway_contract.hpp`, `solarbk_profile.cpp` và golden host của Aster. Port compact capture cho IR0–60. Giữ serial/time, signed W, lượng daily/total, loại/count thiết bị và các trường PV/PCS/PCC feedback tại đúng địa chỉ. Giá trị unavailable giữ quality bên trong và theo sentinel của từng field trên dây.
- Native golden theo ba vector Aster gồm header rỗng, hỗn hợp và vượt giới hạn. Kiểm cả đọc lẻ, biên, dấu, saturation và order. Báo rõ feedback nào còn thiếu canonical nguồn.
- Thử route đọc header trước trên Unit 100 của listener LAN lab. Giữ hồi quy EVN 101/102 và bài thử control EVN trong cùng lượt. Kiểm giá trị từ capture sống, cửa sổ lẻ, exception và mất sample PCC.

## SolarBK.2 Bản đồ thiết bị legacy

- Giữ IR0–5649, base/stride và giới hạn 30 inverter, 15 meter, 5 irradiation sensor. Xếp ổn định theo device ID của Aster. Khi cấu hình vượt map, diagnostic báo coverage và thiết bị ngoài map. Endpoint giữ register numbers trong khi fleet Linux vẫn có giới hạn riêng. Tạo lát đọc từ snapshot bất biến, tránh mirror toàn bộ address space cho mỗi client.
- Chỉ gán model code đã map chính xác. Nguồn thông tin class/capability đến từ profile và Runtime inventory. Kiểm vắng thiết bị, offline, cập nhật config/reboot và ranh đọc giữa hai slot liên tiếp.
- Aster giữ IR5500–5649 trong miền hợp lệ nhưng chưa ghi slot irradiation và trả 0 tại IR35. Giữ hành vi này cho legacy-v1. Kiểm code 14 của họ Sungrow grid-tie và 38 của PM5300 theo Aster. EH12 cấp feedback PCS ở header. Chỉ ép vào slot thiết bị nếu class và contract đã được xác minh.
- Khi thêm point cho slot, dùng PointId, đơn vị, instance đã phát hành từ Aster. Điểm mà profile chưa publish tiếp tục có quality unavailable trong capture. Fixture kiểm khác biệt giữa thiết bị offline và thiết bị online thiếu một point, với cách mã hóa 0 của legacy.

## SolarBK.3 Control và bằng chứng

- Port FC03 HR0–6, HR16–19 và HR20 theo Aster, giữ lỗ giữa các vùng và low-word first. HR16–19 là feature probe. Wire phân biệt mode no-limit, fixed/percent, export và external slave. HR20 chỉ đọc trạng thái interlock từ owner nếu có nguồn.
- Port decode FC06/FC16 theo đúng địa chỉ và số word. Target PV U32 và PCS I32 đi trong một command. Kiểm mode, presence, giới hạn 1 GW của wire, capability và giới hạn vận hành trước commit. Nhánh heartbeat external giữ TTL monotonic 180 giây theo Aster. Ca test native dùng clock tiêm vào để kiểm đúng biên 180 giây. Chỉ quảng bá split-target khi Runtime có thể giữ đúng target kênh còn lại và trạng thái PV chưa bị áp trần.
- Dùng Runtime làm authority duy nhất cho vùng công suất liên quan giữa EVN và SolarBK. Reuse lease, kiểm revision và khâu claim hiện có, giữ policy trước commit cho FC03. Khi owner không còn hợp lệ, xóa external target và không replay sau reconnect. Các thay đổi thi hành điều khiển chưa có nguồn bằng chứng hoặc quyền tiếp tục trả exception.
- Kiểm golden W/%/PCS âm, cửa sổ ghi nguyên tử, reject lẻ, cạnh tranh EVN/SolarBK, mất lease, TTL và mất snapshot. Echo chỉ báo accepted. Readback actuator và effect phải có evidence riêng.
- CP2 chạy master SolarBK và EVN trên LAN cùng RTU/TCP canonical snapshot, control lab và IPC. Ghi đầy đủ profile, Unit ID, vector, latency, socket/RAM và lý do reject. Board thật, thiết bị và giao tiếp master/field thuộc HIL.

## Checkpoint SolarBK.1

- CP1 Debug **5/5** và ASan/UBSan **5/5** với ba vector Aster và **5.673** cửa sổ hợp lệ trên cả ba vector. Có ca ngoài miền, không sửa output khi từ chối và chuyển số ở biên U64. Lệnh và log trong `build/evidence/nb03-solarbk-native/`.
- Smoke QEMU ARM64 **1/1**, 256 MiB, hai Ethernet WAN/LAN, guest exit 0. Master TAP kiểm **7** giao dịch SolarBK Unit 100 và hồi quy **11** đọc EVN cùng **39** control EVN. Một lần đọc 61 word mất **2,222 ms** tại master. PV **28.000 W**, PCC **−2.500 W**, daily/total **1/74.565 kWh**. Capture mất PCC trả zero. FC03, FC06, quantity 0 và cửa sổ vượt IR60 trả đúng exception.
- IPC **56/56** cho từng service, LAN **3/3**, WAN mất lease và phục hồi. RAM khả dụng thấp nhất **111.704/208.332 KiB (53,6%)**, swap 0. Peak PSS của tiến trình lab chung **893 KiB**. Evidence `build/evidence/qemu-arm64-nb03-solarbk-header-256mib/` gồm serial, master JSON, file kết quả và hash đầu vào.
- Source local trên `e0008b24c57d`. Mốc tiếp theo là SolarBK.2 với device map, sau đó HR/control, IEC104 và checkpoint tích hợp.

## Checkpoint SolarBK.2

- CP1 Debug **30/30** cho SolarBK, snapshot và profile đọc. ASan/UBSan **9/9** cho SolarBK. Golden kiểm trọn block inverter/meter, các cửa sổ qua ranh, lỗi ngoài địa chỉ, offline, stale từng điểm và binding epoch mới. Native kiểm inventory **300** thiết bị với **30** slot inverter, **15** slot meter và **255** ID ngoài map. Evidence `build/evidence/nb03-solarbk-map-native/`.
- Smoke QEMU ARM64 256 MiB, hai Ethernet **1/1**, guest exit 0. Master TAP hoàn tất **14** giao dịch SolarBK và **50** giao dịch hồi quy EVN. Đọc hai block thiết bị mất **5,411 ms** tổng ở master. SG33CX code **14**, PM5300 code **38**, import **1.250 Wh**, grid role **2**. Kiểm cắt qua hai slot, IR5649 đọc 0 và cửa sổ qua IR5650 trả exception 2. Khi mất PCC, slot giữ code và trả online 0 cùng IR59–60 bằng 0. Coverage giữ 3 slot từ 4 ID config và liệt kê EH12 ID **203** ngoài device map.
- IPC **56/56** cho mỗi service, LAN **3/3**, WAN mất lease và phục hồi. RAM khả dụng thấp nhất **117.924/208.332 KiB (56,6%)**, swap 0. Peak PSS của tiến trình lab chung **917 KiB**. Evidence `build/evidence/qemu-arm64-nb03-solarbk-map-256mib/`.
- Source local trên `e0008b24c57d`. Kế tiếp SolarBK.3 cho holding register, quyền, Runtime owner và target PV + PCS nguyên tử.

## Checkpoint SolarBK.3

- Thêm FC03/FC06/FC16, feature probe HR16–19, ghi tách kênh và các kiểm tra mode, quyền, deadline, envelope, revision. EVN và SolarBK đi qua cùng một `SitePolicyOwner` trong fixture. Lệnh đôi được commit trong một revision. Target external hết hiệu lực tại 180 giây theo clock monotonic, khi mất lease hoặc khi mất feedback an toàn.
- CP2 native Debug **887/887**. ASan/UBSan **22/22** cho SolarBK, EVN control và GridLimitOwner. Golden kiểm dấu và thứ tự word của cặp, giới hạn mode, split, refresh với clock tiêm vào và rebind. Evidence `build/evidence/nb03-solarbk-control-native/`.
- QEMU ARM64 Release 256 MiB với hai Ethernet đạt **1/1**, guest exit 0. Master TAP hoàn tất **14** giao dịch đọc SolarBK, **24** giao dịch điều khiển SolarBK, **11** đọc EVN và **42** giao dịch hồi quy điều khiển EVN. PV **26.000 W** và PCS **−500 W** xuất hiện đồng thời khi commit revision **7**. PCS split **−600 W** giữ nguyên PV. Master EVN cạnh tranh nhận busy. Mất PCS và disconnect xóa cả hai kênh, không replay khi hồi phục. Peer thiếu quyền và PCS vượt ngưỡng bị từ chối. IR51–54 giữ 0 trong lúc policy có hiệu lực.
- IPC **72/72** cho mỗi service, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **116.700/208.332 KiB (56,0%)**, swap 0. Peak PSS tiến trình chung **927 KiB**. Evidence `build/evidence/qemu-arm64-nb03-solarbk-control-256mib/`.
- Runtime policy trong QEMU dùng envelope mô phỏng. Board thật, nghiệm thu actuator, cấu hình production và liên động generator thuộc bước tích hợp riêng. Source local trên `e0008b24c57d`. Tiếp tục [IEC104.1](nb03-northbound-projection-plan.md#nb033-iec104).

[Kế hoạch NB03](nb03-northbound-projection-plan.md) · [Technical SolarBK](../architecture/solarbk-northbound.md) · [Technical EVN](../architecture/evn-northbound.md).
