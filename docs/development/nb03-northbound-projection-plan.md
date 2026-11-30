# NB03 Modbus TCP và IEC104 northbound

Mục tiêu là Connector xuất snapshot canonical và đưa yêu cầu điều khiển được phép về Runtime. Mốc phần mềm dùng QEMU ARM64 256 MiB, hai Ethernet WAN/LAN, endpoint chỉ ở LAN theo cấu hình. Giữ các profile Aster `solarbk.legacy-v1`, `evn.legacy-v1` và `evn.2026-v1` tách biệt. Những khác biệt cần đối chiếu master trước khi bật ghi.

## NB03.1 Projection và golden EVN

- Thêm projection C++ độc lập transport, nhận cùng phiên bản snapshot cho toàn bộ request. Khai báo nguồn PCC, production và lịch sử ngày theo binding. Giữ timestamp, quality, config revision và epoch tới bước serialize. Mỗi aggregate EVN cần đủ nguồn đã khai báo cho point đó. Tra lại catalog Point Model V2 khi thêm các point AC hiện còn thiếu.
- Ưu tiên Modbus FC04 IR1–24 cho EVN legacy và 2026. Đối chiếu Aster `evn_telemetry.cpp`, `evn_profile.cpp`, `evn_2026_profile.cpp` và các golden host. P-out dương theo chiều xuất lên lưới. Float32 ABCD, word cao trước. Cả hai phiên bản phải ra từng word giống nhau trong cửa sổ chung.
- Giữ chất lượng ở projection. Khi contract EVN mã điểm không tính được thành 0 trên Modbus, chỉ thực hiện ở encoder. Không dùng giá trị trên dây làm bằng chứng telemetry good. Golden kiểm 0 W hợp lệ, point vắng/quá tuổi, kW/kvar/kWh, power factor, partial read và ranh PDU. Vector Aster gồm P-out +6 kW với `40C0 0000` và −10.230,248 kW với `C61F D8FE`.
- Tiếp theo thêm block 501–502 và FC02 101–102 của 2026 khi đã có policy/availability canonical. Mỗi bit `Enable_Applied` và `Device_Status` giữ nghĩa riêng. Giữ SolarBK layout, slot và khả năng xuất fleet theo golden SolarBK riêng trước khi đưa vào cùng server.
- Thành phần `libs/protocols/northbound` giữ projection dùng chung với IEC104. Encoder thanh ghi nằm ở `libs/protocols/modbus` và không kéo dependency socket/libmodbus. Một projection lưu cùng revision/capture cho tất cả điểm. Policy hiệu lực và bản ghi sản lượng ngày D−1 chỉ được dùng khi thuộc đúng scope. Các điểm AC mới giữ ID và đơn vị Point Model V2 của Aster. Kiểm native cho phép tái sử dụng projection ở các adapter.

## NB03.2 Modbus TCP server

- Mỗi endpoint cấu hình địa chỉ nghe, zone, port, Unit ID đến profile và giới hạn socket/payload. Kiểm đủ cửa sổ và PDU trước đọc/ghi. Cho phép client đứng chậm bị tách khỏi vòng đọc snapshot. Test master giả lập qua LAN, kiểm WAN không vào endpoint chỉ cho LAN.
- Tách wire decode khỏi `CommandArbiter`. EVN legacy HR13–14 là %, HR15–16 là kW. EVN 2026 đảo hai cặp. Golden cấm áp nhầm profile, setpoint ngoài phạm vi, word rời hoặc sai lease. Trạng thái accepted, readback và observed effect hiển thị theo contract có chủ sở hữu.
- Checkpoint đọc đầu thêm parser ADU có giới hạn, định tuyến hai Unit ID từ fixture và socket lab chỉ bind địa chỉ LAN. Listener tối đa bốn client, mỗi client một ADU và một response. Deadline cho frame nhận dở hoặc ghi dở độc lập với client khác. Master ở network namespace peer dùng hai TAP hiện có. Đường ghi trả exception Illegal Function trong fixture này.
- Checkpoint control sau dùng một converter signed PCC chung cho Modbus và IEC104. Golden EVN 12,5 kW phải ra target canonical −12.500 W. Basis % lấy controllable capacity đúng zone. FC06 ghép word theo từng connection, TTL 5 giây, hủy state khi đóng kết nối, đổi profile hoặc xử lý lệnh điều khiển khác. Kiểm Enable_Applied của 2026 tại Runtime cùng lease và deadline.
- Triển khai `GridLimitOwner` dưới `libs/control` để admit, claim và commit policy theo scope. Quyền xử lý và basis được kiểm lại khi claim/commit. Lệnh hết hạn hoặc bị revoke không cập nhật policy. FC01/FC03 đọc policy đã commit, khác echo FC05/06/16. Tắt enable đưa mục tiêu hiệu lực về 0 W và vẫn giữ mục tiêu đã lưu. Lab bật đường ghi bằng cờ riêng, chỉ trên LAN và theo địa chỉ master khai báo; giữ checkpoint đọc trước đó.

## NB03.3 IEC104

- IEC104.1 đối chiếu Aster và khóa lib60870-C bằng version, source hash và API Linux đã kiểm. Tái sử dụng projection EVN cho IOA 1–12, thêm IOA 501 và trạng thái 101/102 của 2026. Golden cho type, Common Address, IOA, QDS, COT, thời gian và đơn vị. Kiểm unavailable/stale và giá trị 0 hợp lệ theo từng trường.
- IEC104.2 nối server và master qua LAN QEMU ARM64 256 MiB trong cùng cấu hình WAN/LAN đã dùng. Kiểm STARTDT/STOPDT, GI, periodic, từ chối CA/IOA ngoài scope, socket bận, master chậm, reconnect và WAN bind. Ghi số phiên, queue, RAM, IPC vốn đang chạy và tail latency theo fixture.
  - Listener lab bind IPv4 LAN và dùng một vòng `CS104_Slave_startThreadless`/`tick` để serialize event và GI. Giới hạn tổng số phiên ở bốn hoặc thấp hơn qua config fixture. Chọn giới hạn high/low queue trước khi tạo server.
  - Gắn CA và profile khi cấu hình. GI kiểm đúng CA, IOA 0 và QOI 20 rồi dùng cùng projection cho ACT_CON, bộ đo, trạng thái nếu có và ACT_TERM. Kiểm kết quả từng lần gửi. Khi phiên bận, bỏ lần periodic tiếp theo hoặc kết thúc phiên quá hạn. Kết nối mới bắt đầu bằng capture hiện hành.
- IEC104.3 kiểm control IOA 11–13 theo từng profile, khác biệt thứ tự kW/% và gate `Enable_Applied` của 2026. Vận chuyển intent vào cùng SitePolicyOwner của Runtime với binding, quyền và deadline. Kiểm select/execute, confirmation/termination, tranh quyền với Modbus và chống replay sau reconnect.
  - Đối chiếu `C_SC_NA_1` cho IOA 11 và `C_SE_NC_1` cho IOA 12–13 với Aster. Giữ signed kW/%, basis hiện hành và kiểm revision khi đưa lệnh vào Runtime.
  - Chốt quyền direct operate ở cấu hình nguồn command khi nối transport. Với select/execute, gắn select vào phiên, CA, IOA, kiểu, giá trị, basis và deadline. Deactivate và disconnect xóa select. Với execute, gửi ACT_CON/ACT_TERM theo outcome của Runtime, giữ readback actuator là bằng chứng riêng.
- IEC104.4 giữ archive/replay và retention trong checkpoint độc lập. Dùng các IOA lịch sử có thể replay theo contract, kiểm thời gian CP56Time2a, quota và chiều xử lý khi phiên đứt giữa backlog. Kiểm hoạt động song song với telemetry sống trong giới hạn RAM và storage.
  - IEC104.4A lưu một bản sao nhỏ của IOA 1–12, valid bitmap, UTC, offset, CA, identity trạm và sequence. Encode `M_ME_TF_1` với COT periodic từ record, giữ timestamp lúc lấy mẫu, và từ chối record sai trạm. IOA 501, 101/102 và lệnh control tiếp tục chỉ thuộc luồng hiện tại.
  - IEC104.4B thêm storage owner và replay có quota. Mốc lab thử 30 giây/mẫu, 10 ngày và quota riêng gồm cả record, cursor bền vững và tệp tạm. Tách cadence ghi, flush và lịch gửi để đo write amplification. Trong RAM giữ một batch giới hạn và một head replay. Không ghi đè dữ liệu trong vùng config/reset.
  - IEC104.4C kiểm backlog theo sequence cũ trước, tối đa một record mỗi 250 ms khi session active và cửa sổ gửi rảnh. Cursor chỉ tiến khi có ACK APCI trong phiên, do kết quả trả về từ lib60870 chỉ cho biết đã thử gửi. Bằng chứng chỉ đến lớp IEC104 transport. Thiếu ACK hoặc commit bền vững thì giữ khả năng retry. Kiểm quota, reconnect, reboot, sai identity/CA và telemetry sống song song trên QEMU.

### Tiến độ IEC104.1

- Đã triển khai encoder `M_ME_NC_1` và `M_SP_TB_1` từ cùng một projection, khóa lib60870-C 2.4.1 theo commit và SHA-256, thêm target native và ARM64 opt-in. Giới hạn bốn slot cấp phát trong lib60870-C của lab.
- CP1 đạt **7/7** trên Linux Debug, **7/7** trên ASan/UBSan và **7/7** trên ARM64 user-mode. Kiểm byte ASDU, chữ ký API master/server Linux, QDS và CP56Time2a. Archive và bốn vector golden đã được đối chiếu độc lập. Lỗi giải nén qua ổ D: được xử lý bằng thư mục build trên filesystem Linux. Evidence `build/evidence/nb03-iec104-native/`.

### Checkpoint IEC104.2

- Debug toàn bộ **894/894** ở snapshot tích hợp, sau đó listener lifecycle **1/1** trên source mới nhất. ASan/UBSan **8/8**, Clang 19 TSan **1/1**. TSan GCC 13 trên WSL dừng trước main do lỗi memory mapping. Evidence `build/evidence/nb03-iec104-native/`.
- QEMU ARM64 Release 256 MiB, hai Ethernet WAN/LAN đạt **1/1**, guest exit 0. TAP master hoàn tất **4 GI**, **3 GI âm** và **11** giao dịch đọc Modbus EVN. Kiểm STARTDT/STOPDT, hai phiên đồng thời, từ chối địa chỉ WAN và một phiên không ACK trong khi phiên còn lại tiếp tục đọc. Guest gửi **14** batch periodic, bỏ **6** lượt do backpressure. Capture hết tuổi trả QDS INVALID và reconnect đọc được dữ liệu hiện hành.
- Mỗi lượt GI mất **55,574–133,613 ms** tại TAP master. IPC **72/72** cho từng service, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **111.424/208.332 KiB (53,5%)**, swap 0. Peak PSS của tiến trình site power cùng listener **1.102 KiB**. Evidence `build/evidence/qemu-arm64-nb03-iec104-lan-256mib-r4/`.
- Ba lần thử cần tách slow-frame Modbus khỏi bài áp tải IEC104, cấp UTC mô phỏng rõ ràng và tăng thời gian chờ master TAP cho tốc độ TCG. Giữ các deadline/timer trong guest. WAN test dùng địa chỉ WAN của guest. Board RTC, policy firewall ingress sản phẩm, command/actuator và replay thuộc các checkpoint riêng.

### Checkpoint IEC104.3

- Đã thêm codec IOA 11–13 và select gate per-session. Kiểm dấu, kW/%, CA/IOA, originator, basis, revision và deadline **10 giây**. Bộ IEC104 native đạt Debug **10/10** và ASan/UBSan **10/10**, gồm **3** ca control. Evidence tại `build/evidence/nb03-iec104-native/control-*-ctest.log`.
- Listener LAN đã nối `SitePolicyOwner` dùng chung với Modbus. Debug tập trung **34/34**, ASan/UBSan **34/34**, Clang 19 TSan **2/2** và Debug tích hợp **899/899**. Evidence `build/evidence/nb03-iec104-control-native/`.
- QEMU ARM64 Release **256 MiB**, hai cổng WAN/LAN, đạt **1/1**. Master TAP kiểm **19 yêu cầu IEC104**, gồm **4 commit** và **1 lệnh chờ bị thu hồi qua STOPDT**. Modbus đọc lại **12,5 kW** và bị từ chối khi IEC104 giữ lease. IPC **96/96** mỗi dịch vụ, LAN **3/3**, WAN phục hồi, RAM khả dụng thấp nhất **113.152/208.332 KiB (54,3%)**, site-power peak PSS **1.105 KiB**. Lượt đầu master đã hoàn tất nhưng watchdog host 120 giây dừng QEMU trước khi có kết quả guest. Lượt đạt dùng 180 giây cho bài control và giữ nguyên deadline trong guest. Evidence `build/evidence/qemu-arm64-nb03-iec104-control-256mib-r2/`.
- Hồi quy SolarBK QEMU đạt **1/1**, gồm **14 đọc** và **24 lệnh control** SolarBK, **11 đọc** và **39 lệnh** EVN. IPC **72/72** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. Evidence `build/evidence/qemu-arm64-nb03-solarbk-after-iec104-256mib/`. Ghi actuator thật, HIL và policy mạng sản phẩm thuộc mốc nghiệm thu riêng.

### Checkpoint IEC104.4A

- Encoder lịch sử `M_ME_TF_1` giữ timestamp lấy mẫu và phát đúng 12 IOA theo thứ tự. Golden kiểm giá trị 0 hợp lệ, QDS INVALID, identity/CA sai và thời gian thiếu hoặc ngoài phạm vi. Bộ codec đạt Debug **12/12**, ASan/UBSan **12/12** và ARM64 user-mode **12/12**. Evidence `build/evidence/nb03-iec104-archive-native/`.

### Nền storage IEC104.4B

- Đã khóa SQLite **3.54.1** và build opt-in. Smoke WAL/FULL đạt **2/2** trên Linux Debug, ASan/UBSan và ARM64 user-mode. Đối chiếu source ID, batch commit và transaction dở sau khi mở lại. Entry point `--nb03-iec104-archive` build lại thành công trên ARM64. Evidence `build/evidence/nb03-iec104-archive-native/`.
- Triển khai storage owner ở lớp archive IEC104 trên SQLite. Schema v1 giữ sequence tăng dần, identity trạm/CA và tuple UTC/offset/quality/12 float. Mở lại kiểm version và danh tính đã cấp. DB vắng có thể khởi tạo trong volume archive mới. DB sai profile, hỏng hoặc có version chưa hỗ trợ báo lỗi, giữ nguyên dữ liệu để chẩn đoán. Config tiếp tục dùng file.
- Tách lịch lấy mẫu khỏi transaction batch và checkpoint cursor. Xóa record hết hạn theo từng batch nhỏ khi nguồn UTC hợp lệ. Dùng quota volume riêng để giới hạn tổng DB/WAL/SHM, kèm giới hạn page và số record trong SQLite. DB đầy hoặc I/O lỗi thì ngừng nhận archive, phát diagnostic và giữ telemetry/control sống. CP1 kiểm reopen, batch dở, hồ sơ sai, quota, retention và cursor theo sequence.
- IEC104.4C nối replay vào session, kiểm process crash/restart và đo I/O cùng telemetry sống trên QEMU ARM64 256 MiB. Đo lượng ghi theo batch và dung lượng khả dụng trước khi chốt quota cho board.

### Triển khai kho và replay IEC104.4B–4C

- Kho `EvnArchiveStore` lưu schema v1, identity/CA, sequence, số record hết hạn và cursor. Append/expiry được commit trong transaction. Cursor chỉ tiến tới đầu backlog thực tế. Thứ tự dựa trên sequence dù giờ UTC lùi. Limiter dùng số record, page SQLite và volume archive riêng. DB và config store có vòng đời riêng.
- Worker archive đọc/lưu ngoài luồng socket. Lab giữ một mẫu chờ ACK và một batch tối đa 16 mẫu. Phiên replay đóng trước ACK thì giữ nguyên cursor. Nếu cursor chưa commit khi guest tắt, mẫu có thể gửi lại ở lần chạy sau. Đã kiểm native Debug **16/16**, ASan/UBSan **16/16** và nhóm kho SQLite ARM64 user-mode **4/4**. Evidence `build/evidence/iec104-archive-store-native/`.
- CP2 QEMU ARM64 **256 MiB**, hai Ethernet WAN/LAN, hai boot đạt. Boot đầu kiểm trần **7 record**, từ chối batch vượt quota và xóa **1** record quá 10 ngày. Master ACK mẫu **2**, nhận mẫu **3** rồi ngắt TCP trước ACK. Reconnect phát lại mẫu **3** và cursor commit **3**. Boot sau mở cùng đĩa archive 16 MiB ở cursor **3**, nhận đúng thứ tự **4–7** và commit **7**. Master kiểm CA, IOA, QDS và CP56Time2a của từng mẫu. Hai boot ID khác nhau.
- IPC **72/72** mỗi dịch vụ trong mỗi boot, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **112.336/208.332 KiB (53,9%)** và peak PSS của tiến trình site-power gồm archive **2.542 KiB**. DB và WAL lúc kiểm lớn nhất **49.376 byte**, chưa bao gồm metadata ext4. Lượt trước master gửi STOPDT trước khi chờ bằng chứng cursor cuối, nên bài đạt thêm mốc xác nhận commit trước STOPDT. Evidence `build/evidence/qemu-arm64-iec104-archive-ack-256mib-r2/`. Việc cấp UTC thật, tích hợp Connector production và thử mất nguồn eMMC thuộc nghiệm thu target.

### Phục hồi WAL và ACK đến muộn

- Store trả `expired` khi ACK thuộc sequence đã cấp bị retention xóa. Worker kết thúc xử lý ACK đó mà giữ nguyên cursor, rồi đọc đầu backlog mới. Ca hồi quy xác nhận cursor giữ **0** khi ACK mẫu hết hạn, sau đó commit mẫu kế tiếp lên **2**. Nhóm archive đạt Debug **7/7**, ASan/UBSan **7/7** và ARM64 user-mode **5/5**. Evidence `build/evidence/iec104-archive-expiry-native/`.
- QEMU ARM64 256 MiB, hai Ethernet WAN/LAN, đạt **2/2 boot** với `--archive-crash`. Boot đầu lưu cursor **3** và dừng tiến trình qua `SIGKILL`. Bản sao file DB chính chỉ có cursor **0** và WAL còn **32.992 byte**. Boot sau đọc lại cursor **3** từ cùng image, master nhận mẫu **4–7** và ổn định ở cursor **7**. IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **107.376 KiB**, peak PSS của site power gồm archive **2.538 KiB**.
- Đĩa ảo archive ghi **276 KiB** trong khởi tạo và chuẩn bị dữ liệu, **56 KiB** trong replay boot đầu và **112 KiB** trong replay boot sau. Mở lại DB ghi **0 KiB** trong cửa sổ đo và đóng sạch ở boot sau ghi thêm **28 KiB**. Số đo gồm ghi ext4 trên image thử nghiệm. Lượt trước dừng vì bộ lấy mẫu PCS bỏ lỡ trạng thái **−200 W**. Lượt đạt giữ điều kiện kiểm PCS. Evidence `build/evidence/qemu-arm64-iec104-archive-crash-256mib-r2/`. Độ bền khi mất nguồn eMMC và write amplification trên board chưa đo.

### Connector sở hữu listener và kho IEC104

- `EvnListener` dùng `EvnCommandPort` và `EvnArchiveFeed`. `EvnArchiveWorker` dùng clock được tiêm. Executable Connector nối hai thành phần với config v1, validate interface LAN, identity/CA và quota. SQLite schema v1 cùng mapping IEC104 được giữ. Không cần migration DB cho bước này.
- CP1 Debug **20/20** và ASan/UBSan **20/20**. Test subprocess kiểm sai địa chỉ interface, frame trùng/cũ và ghi mẫu P-out **2,5 kW** từ projection mới vào DB. Evidence `build/evidence/iec104-connector-native/`.
- CP2 QEMU ARM64 256 MiB với WAN/LAN đạt **2/2 boot**. Connector giữ DB và listener, site-power tiếp tục phục vụ Modbus và dựng projection. Hai boot nhận **15** và **14** projection, từ chối frame trùng, giữ WAN bind bị từ chối. Boot đầu resume mẫu **3** sau RST trước ACK, rồi SIGKILL Connector tại cursor **3**. Boot sau khôi phục cursor **3** từ WAL và replay **4–7**. IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **109.232 KiB**, peak PSS Connector **2.620 KiB**. Evidence `build/evidence/qemu-arm64-iec104-connector-256mib/`.
- Hồi quy điều khiển IEC104 trên cùng listener dùng chung đạt **1/1 QEMU**, **19** yêu cầu, **4** commit và **1** thu hồi, với Modbus đọc lại **12,5 kW**. Evidence `build/evidence/qemu-arm64-iec104-control-after-connector-256mib/`.
- Checkpoint này dùng pipe cục bộ để cấp snapshot. Checkpoint kế tiếp kiểm luồng qua Runtime IPC. [Cấu hình và cách chạy](../../apps/connector/README.md).

### Snapshot Runtime qua ZeroMQ vào Connector

- `telemetry.evn.read` là capability bổ sung của Runtime Read v1.1. Connector dùng khóa CURVE theo role chỉ đọc telemetry và dùng lại endpoint ZeroMQ query. Snapshot giữ epoch, sequence, timestamp monotonic và chất lượng của từng điểm. Client v1.0 tiếp tục dùng các RPC cũ. Cấu hình IPC là tùy chọn trong config Connector v1. SQLite schema và cursor hiện có không cần migration. [Contract IPC](ipc-query-transport.md#đọc-snapshot-telemetry-evn).
- CP1 Linux Debug đạt **47/47** ca IPC và **2/2** ca Connector subprocess. Kiểm role tách biệt, frame hết hạn, descriptor và golden cũ, poll Runtime thật qua ZeroMQ và ghi **2,5 kW** vào SQLite. Evidence `build/evidence/iec104-connector-ipc-native/`.
- CP2 dùng `run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-iec104-connector --archive-crash`. QEMU ARM64 RAM **256 MiB** với hai cổng WAN/LAN đạt **2/2 boot**, dùng executable trùng từng byte với gói. Fixture southbound RTU/TCP cấp snapshot vào Runtime. Connector nhận **10** và **11** snapshot từ IPC ở hai boot và từ chối feed trực tiếp trong cả hai. Master kiểm GI live/stale, từ chối WAN và gửi lại mẫu **3** khi TCP đứt trước ACK. Boot đầu SIGKILL với cursor DB chính **0** và WAL **20.632 byte**. Boot sau khôi phục cursor **3**, replay mẫu **4–7**, chốt cursor **7** trên cùng đĩa ext4. IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3** mỗi boot, WAN phục hồi. RAM khả dụng thấp nhất **111.384 KiB**, peak PSS Connector **5.995 KiB**. Evidence `build/evidence/qemu-arm64-iec104-connector-ipc-256mib/`.
- Gói `connector-arm64.tar.gz` gồm executable và config mẫu, **2.650.061 byte**, có SHA-256 đi kèm. Đã kiểm trên ABI QEMU ARM64 của checkpoint. Nối nguồn poll phần cứng vào Runtime, provisioning service và kiểm tích hợp trên board thật còn mở. [Đóng gói](../../packaging/README.md#connector-arm64-cho-qemu).

### Phục hồi Connector khi Runtime khởi động lại

Endpoint telemetry đã ràng buộc lifecycle `running`/`degraded` và epoch với immutable HardwareViewEnvelope hiện hành. Connector giữ listener và archive khi Runtime mất process, chuyển dữ liệu cũ sang INVALID theo deadline và nhận sequence 1 của epoch mới. CP2 Debug đăng ký **903 ca**, **902 đạt**, **1 skip**, **0 lỗi**. QEMU ARM64 256 MiB, hai Ethernet WAN/LAN, đạt **2/2 boot** với Runtime restart ở mỗi boot, khôi phục WAL và cursor **3 → 7**. [Kế hoạch, regression và bằng chứng](nb03-connector-runtime-recovery-plan.md#kết-quả-ngày-30112026).

## Kiểm thử

Checkpoint polling tiếp theo đã nối simulator register → Runtime-owned RTU/TCP → canonical snapshot → ZeroMQ → Connector. QEMU 256 MiB, hai Ethernet WAN/LAN, đạt tám pha live/fault/WAN/timeout/Runtime restart. [Phạm vi, kết quả và phần còn mở](runtime-device-polling-plan.md#kết-quả-ngày-30112026).

- CP1 native cho golden mapping, timing/quality và input validation. Thay đổi additive, chưa đổi config runtime/IPC ở NB03.1.
- CP2 ARM64 với snapshot từ Modbus southbound trong guest, master northbound và IPC đồng thời. Đo queue, socket, RSS/PSS và RAM availability. HIL master/board và nghiệm thu EVN là mốc riêng.

## Checkpoint EVN projection và đọc LAN

- **CP1 Debug 15/15**, gồm 7 ca projection EVN, 2 ca ADU TCP và 6 ca regression snapshot. **ASan/UBSan 9/9** cho projection và ADU. Golden giữ hai vector Aster P-out +6 kW và −10.230,248 kW, đi qua cả 24 word và mọi đoạn đọc nằm trong cửa sổ. Evidence `build/evidence/nb03-native/`.
- **CP2 QEMU ARM64 256 MiB, hai Ethernet** đạt 1/1, guest exit 0. Master ở namespace TAP peer hoàn thành **11 giao dịch thật** đến Unit ID 101/102 qua LAN. Hai FC04 IR1–24 trùng từng byte, P-out 2,5 kW từ PM5300 RTU, kèm PV/PCS từ các poll hiện có. FC04 501–502 phản ánh 5 kW ở policy fixture, FC02 tách enable và fault. Một capture bỏ PCC thử quality communication_error, P-out trống trong projection, wire zero và Device_Status bật.
- Kết nối vào địa chỉ WAN bị từ chối. Đọc cửa sổ vượt map, Unit ID lạ và yêu cầu ghi nhận Modbus exception. Một client gửi dở frame hết hạn trong khi master tiếp tục đọc. Peak **2** client, trần fixture **4**. Cặp FC04 ở master mất **5,212 ms** trong lượt đo. IPC 40/40 mỗi service, LAN 3/3, WAN mất lease và phục hồi. RAM khả dụng thấp nhất **114.872/208.332 KiB (55,1%)**, swap 0. Peak PSS của tiến trình chung projection/shadow/listener là **860 KiB**.
- Evidence đạt `build/evidence/qemu-arm64-nb03-evn-lan-256mib/`. Lượt `evn-read-256mib` dùng TCG wall-clock dừng trước NB03 ở đăng ký net-agent. Lượt `evn-read-icount-256mib` phát marker cùng dòng tiêu đề unittest, master không bắt được. Runner đạt giữ chế độ đồng hồ ảo mặc định và marker riêng dòng. Source local tại `e0008b24c57d`, chưa commit/push. Phần còn mở gồm FC01/FC03, điều khiển qua Runtime, map SolarBK, IEC104 và HIL.

[Technical EVN](../architecture/evn-northbound.md) · [Lệnh chạy lại](../../tools/qemu/README.md#nb03-đọc-modbus-evn-qua-lan).

## Checkpoint EVN control và Runtime owner

- **CP1 native Debug 22/22**, gồm mapping kW/% hai profile, thứ tự word ABCD, FC06 đúng connection/profile, expiry 5 giây, FC16 nguyên tử, quyền, basis đổi giữa admit/claim/commit và hồi quy EVN/CommandArbiter. **ASan/UBSan 6/6** cho lệnh EVN và owner. Evidence `build/evidence/nb03-native/`.
- **CP2 QEMU ARM64 256 MiB, hai Ethernet** đạt 1/1 và guest exit 0. TAP master hoàn tất 11 giao dịch đọc hồi quy và 39 giao dịch control, gồm readback. Mục tiêu EVN 2026 +12,5 kW thành −12.500 W canonical. Echo FC16 trả trong khi FC03 còn giá trị 5 kW cũ. Sau commit, FC03 2026 trả 12,5 kW, legacy trả 31,25% với basis 40 kW của fixture.
- FC05 disable đưa hiệu lực về 0 W. Khi cờ tắt, EVN 2026 chặn target mới, legacy lưu 25% tương ứng −10.000 W. Khi bật lại, policy hiệu lực là −10.000 W. Master thứ hai nhận busy và địa chỉ IPv4 LAN không có quyền ghi nhận exception. FC06 low word sau reconnect bị chặn. Runtime owner nhận 6 lệnh, commit 4, hết hạn 1 và revoke 1 khi mất connection. Hai lệnh cuối không đổi revision 5 hoặc target −10.000 W.
- IPC **56/56** mỗi service, LAN **3/3**, WAN phục hồi. RAM thấp nhất **120.368/208.332 KiB (57,8%)**, swap 0. Peak PSS tiến trình projection/shadow/listener **858 KiB**. Evidence `build/evidence/qemu-arm64-nb03-evn-control-256mib/` gồm kết quả master, kết quả guest và manifest SHA-256. Quyền và basis cố định theo fixture. Thành phần owner thử trong cùng tiến trình lab, commit policy RAM. Ghép IPC/config Runtime production, ghi actuator thật và HIL còn phạm vi riêng. Worktree local tại `e0008b24c57d`, chưa commit/push.

[Technical EVN](../architecture/evn-northbound.md#mapping-điều-khiển) · [Lệnh chạy lại control](../../tools/qemu/README.md#nb03-điều-khiển-evn-trên-lan) · [Kế hoạch SolarBK](nb03-solarbk-legacy-plan.md).

[Kế hoạch tổng mục 8.5](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#85-đặc-tả-northbound-và-tương-thích) · [Arbitration CT02](../architecture/command-arbitration.md) · [CT04](ct04-bess-tou-plan.md).
