# IEC104 northbound EVN

IEC104 dùng cùng `EvnProjection` của Connector với Modbus EVN. Capture mang Runtime epoch, site revision, sequence, thời gian monotonic và quality từng điểm. [Encoder IEC104](../../libs/protocols/iec104/include/sbk_edge/iec104/evn_monitoring.hpp) chỉ tạo ASDU từ projection này. Owner của listener sẽ chịu trách nhiệm chọn capture hiện hành và chuyển bản tin cho từng phiên.

## Mapping IEC104.1

| Profile | ASDU | IOA | Giá trị |
| --- | --- | --- | --- |
| Cả hai | `M_ME_NC_1` | 1–4 | P-out kW, Pinv-out kW, sản lượng ngày D−1 kWh, Q kvar |
| Cả hai | `M_ME_NC_1` | 5–12 | U ba pha V, I ba pha A, f Hz, PF không đơn vị |
| EVN 2026 | `M_ME_NC_1` | 501 | Giới hạn P-out đang hiệu lực, kW |
| EVN 2026 | `M_SP_TB_1` | 101–102 | Enable Applied và Device Status, ON ở 102 nghĩa là lỗi |

IOA, dấu và đơn vị theo Aster. P-out dương khi xuất lên lưới. Hai profile giữ cùng thứ tự IOA 1–12. EVN 2026 thêm IOA 501 ở cuối ASDU đo lường và phát 101–102 trong một ASDU trạng thái riêng, từ cùng capture. ASDU dùng địa chỉ trạm 1–65534, OA 0, COT 1 cho periodic và COT 20 cho dữ liệu trả GI toàn trạm. Định dạng IEC104 dùng COT hai byte, CA hai byte, IOA ba byte và float IEEE-754 little-endian. Upstream sinh payload và metadata.

Điểm hữu hạn với quality `good` dùng QDS `GOOD`. Điểm stale, unavailable hoặc không hữu hạn dùng QDS `INVALID` và số 0 trên dây. Giá trị 0 hợp lệ, gồm giới hạn khi enable đang tắt, giữ QDS `GOOD`. Trạng thái nhị phân 101/102 lấy trực tiếp từ projection. Timestamp của hai trạng thái dùng CP56Time2a. Encoder cộng UTC offset, trong khoảng ±840 phút, đúng một lần và chấp nhận năm địa phương 2000–2099. UTC vắng, bằng 0, lệch ngoài miền hoặc overflow tiềm năng làm CP56Time2a mang IV. Chỉ timestamp mất hiệu lực, bit trạng thái vẫn theo capture.

Mỗi batch sở hữu hai buffer ASDU tĩnh. Một object lib60870 được tái sử dụng giữa các điểm của mỗi ASDU. Các handle là view mượn đến lần encode sau hoặc hết lifetime của batch. Transport cần gửi ngay hoặc tạo bản sao có ownership.

## Dependency và cách kiểm

Build development bật `SBK_EDGE_ENABLE_IEC104_LAB=ON` với `BUILD_TESTING=ON`. [Dependency lock](../../dependencies.lock.json) ghim `lib60870-C` 2.4.1 theo commit đầy đủ và SHA-256. CMake chọn static target Linux HAL từ upstream, bỏ examples, upstream tests và install rules. Build lab giới hạn bốn slot CS104 vì upstream cấp phát đối tượng kết nối cho toàn bộ slot ngay khi tạo server. Header upstream của release này vẫn ghi macro patch 0. Tag, commit và SHA-256 xác định nội dung dùng để build. Production cần xác nhận điều khoản thương mại cho firmware Linux trước đóng gói. [Release lib60870-C 2.4.1](https://github.com/mz-automation/lib60870/releases/tag/v2.4.1).

```sh
IEC104_BUILD=/var/tmp/sbk-edge-iec104-linux-debug
cmake -S . -B "$IEC104_BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DSBK_EDGE_ENABLE_IEC104_LAB=ON
cmake --build "$IEC104_BUILD" --target sbk-edge-iec104-monitoring-tests sbk-edge-iec104-listener-tests
ctest --test-dir "$IEC104_BUILD" -R Iec104 --output-on-failure --no-tests=error
bash tools/qemu/build-arm64-wan-lan.sh --nb03-iec104 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
ctest --test-dir "$ARM_BUILD" -R EvnIec104 --output-on-failure --no-tests=error
```

Bộ golden kiểm payload thực của lib60870, profile, CA/COT, QDS và biên CP56Time2a. Target smoke gọi API khởi tạo server và master của thư viện. Test listener native publish đồng thời với phiên loopback đang hoạt động, sau đó dừng listener khi phiên còn mở. Thư mục build trên filesystem Linux tránh lỗi đổi tên thư mục giải nén khi chạy WSL từ ổ D:.

## Listener LAN IEC104.2

Fixture `--nb03-iec104` bind IPv4 LAN trên TCP/2404 với CA 4660 và profile EVN 2026. Modbus EVN và IEC104 tiêu thụ cùng projection từ poll RTU/TCP. Cấu hình lab cho phép hai kết nối IEC104, với k=8, w=4 và t1=3 giây. Vòng `tick` threadless của lib60870 serialize callback và quản lý phiên. Mỗi phiên active có lịch periodic riêng, lần đầu sau 500 ms và sau đó theo chu kỳ 200 ms của fixture. Đóng phiên xóa slot và trạng thái gửi. Listener giữ các queue của thư viện ở hai ASDU ưu tiên thấp và bốn ASDU ưu tiên cao mỗi phiên. Periodic gửi trực tiếp khi cửa sổ APCI còn chỗ, bỏ nhịp khi bị chặn và đếm vào `skipped_batches`. Khi số lượt gửi GI vượt khả năng hàng đợi, listener đóng phiên đó để tránh báo hoàn tất thiếu dữ liệu.

STARTDT cho phép periodic và STOPDT dừng periodic. GI toàn trạm với CA hợp lệ và QOI 20 gửi ACT_CON, các ASDU dữ liệu cùng capture rồi ACT_TERM. CA sai và IOA GI khác 0 nhận COT 46 và 47 từ stack. QOI khác 20 nhận ACT_CON âm. Khi capture hết tuổi, đo lường mang QDS INVALID và Device Status báo lỗi. Sau reconnect, master đọc capture hiện hành.

Fixture cấp UTC mô phỏng từ JSON rồi cộng thời gian monotonic đã trôi qua, để CP56Time2a kiểm được khi QEMU chưa có RTC đáng tin cậy. Nếu thiếu nguồn UTC thì cờ IV được đặt. Việc xác minh RTC và kết nối nguồn thời gian của sản phẩm thuộc bước tích hợp board. Bài TAP kiểm từ chối kết nối vào IPv4 WAN. Chính sách ingress theo interface của sản phẩm vẫn thuộc net-agent và firewall.

## Codec điều khiển IEC104.3

`decode_evn_grid_command` đọc một object từ ASDU activation có CA hợp lệ và chuyển thành intent cho Runtime. IOA 11 dùng `C_SC_NA_1`. Setpoint dùng `C_SE_NC_1`. IOA 12/13 lần lượt là %/kW ở legacy và kW/% ở EVN 2026. Giá trị wire dương theo chiều xuất. Converter chung với Modbus đổi sang target W dương theo chiều nhập. Basis % và cờ `requires_enabled` đi cùng intent để Runtime kiểm lại.

`EvnSelectGate` giữ một select mỗi phiên trong 10 giây. Execute so khớp profile, kiểu, CA, IOA, originator, qualifier, giá trị, basis và policy revision. Mỗi lần execute tiêu thụ select. STOPDT và disconnect xóa select và thu hồi lease. Direct operate mặc định tắt và là tùy chọn của fixture. Với profile legacy, lệnh đặt giới hạn kích hoạt chế độ export-limit. EVN 2026 yêu cầu enable trước khi nhận setpoint. Gate giữ quy ước của Runtime hiện hành cho chế độ tắt.

Fixture `--nb03-iec104-control` cấp quyền ghi theo IPv4 peer trên TAP. IEC104, EVN Modbus và SolarBK dùng cùng SitePolicyOwner trong lab. Owner giữ tối đa một lệnh, với identity gồm protocol và session. Luồng IEC104 lưu bản sao ASDU trong một buffer cố định và thăm dò outcome sau tick. Khi select hợp lệ, master nhận ACT_CON cho select. Khi execute, master nhận ACT_CON dương và ACT_TERM sau commit policy, hoặc ACT_CON âm khi Runtime từ chối hay thu hồi trong lúc phiên còn hoạt động. Tick và admit dùng monotonic clock, giới hạn deadline lab 700 ms. Socket I/O chạy ngoài lock của owner.

IOA 501 và 101 của fixture control đọc policy đã commit. Cùng một revision hiện ra ở Modbus readback. Một phiên khác nhận busy khi lease đã có owner. Nếu STOPDT đến trước commit, lệnh chờ bị thu hồi và khi reconnect master cần thao tác mới. Fixture chạy policy trong RAM và giới hạn W mô phỏng. Readback actuator, hồ sơ quyền production và archive/replay có mốc kiểm riêng. [Kế hoạch NB03.3](../development/nb03-northbound-projection-plan.md#nb033-iec104).

## ASDU lịch sử IEC104.4A

[EvnArchiveSample](../../libs/protocols/iec104/include/sbk_edge/iec104/evn_archive.hpp) giữ bản sao IOA 1–12, valid bitmap, sequence, UTC và offset tại thời điểm lấy mẫu. Identity trạm phải ổn định qua reboot. Encoder so khớp identity và CA với trạm nhận trước khi phát replay, đồng thời từ chối record thiếu thời gian hợp lệ. Cả hai profile dùng `M_ME_TF_1`, COT periodic và CP56Time2a gốc trong record. Giá trị mất quality phát số 0 cùng QDS INVALID. IOA 501 và 101/102 tiếp tục thuộc luồng telemetry hiện tại.

Record C++ là kiểu nội bộ. Storage owner encode 12 giá trị thành BLOB Float32 little-endian cố định 48 byte và giữ UTC, offset, bitmap cùng sequence ở các cột riêng. [Kế hoạch archive/replay](../development/nb03-northbound-projection-plan.md#nb033-iec104).

## SQLite cho kho lịch sử IEC104.4B

`SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=ON` yêu cầu `SBK_EDGE_ENABLE_IEC104_LAB=ON` và `BUILD_TESTING=ON`. Target `sbk::edge::sqlite_archive` build tĩnh từ SQLite 3.54.1 và kiểm tra SHA-256, version cùng source ID trong dependency lock. Bản build tắt load extension, cú pháp chuỗi dùng nháy kép và trusted schema mặc định. Test mở một DB trong thư mục tạm, kiểm `journal_mode=WAL` và `synchronous=FULL`, commit hai row theo batch, đóng DB khi còn một transaction dở, rồi mở lại để kiểm dữ liệu và truncate WAL. [Bản phát hành SQLite](https://sqlite.org/changes.html#version_3_54_1).

```sh
cmake -S . -B "$LINUX_BUILD" -DSBK_EDGE_ENABLE_IEC104_LAB=ON -DSBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=ON
cmake --build "$LINUX_BUILD" --target sbk-edge-iec104-monitoring-tests sbk-edge-iec104-archive-tests
ctest --test-dir "$LINUX_BUILD" -R 'EvnIec104Archive' --output-on-failure --no-tests=error
```

`EvnArchiveStore` có một connection SQLite độc quyền. Schema v1 khóa identity và common address tại lần khởi tạo. Khi mở lại, DB khác identity, CA hoặc version bị từ chối. Sequence và số mẫu hết hạn được cập nhật cùng transaction append. Một batch chứa tối đa 16 mẫu. Xóa hết hạn tối đa 16 mẫu mỗi transaction theo cutoff UTC mà caller cung cấp. Sample hết hạn có thể được xóa dù chưa gửi. Sequence tăng và không được tái sử dụng sau expiry hoặc reboot. Khi hết quota, append trả lỗi và rollback toàn bộ batch. File cấu hình tiếp tục do Manager quản lý.

QEMU đặt archive trên image ext4 16 MiB riêng để giới hạn tổng DB, WAL và file phụ. SQLite thêm trần 2.048 page 4 KiB và giới hạn số record theo fixture. WAL tự checkpoint ở 64 page. Khi archive hoạt động với capture thực, listener lấy mẫu mỗi 30 giây từ projection còn mới. Worker riêng gom mẫu và flush mỗi hai phút, giữ I/O lưu trữ ngoài luồng socket. Các mẫu chờ flush nằm trong RAM và có thể mất nếu tắt đột ngột. Nếu batch đã đầy, mẫu mới bị bỏ và có bộ đếm lỗi. Fixture kiểm reboot dùng dữ liệu đã seed và retention 10 ngày để có thứ tự có thể kiểm chính xác.

## Replay và cursor IEC104.4C

Một peer IPv4 được cấu hình trên LAN nhận lịch sử sau STARTDT. Listener ưu tiên dữ liệu sống, thử tối đa một ASDU lịch sử mỗi 250 ms và giữ một mẫu chờ ACK. Cursor chỉ commit khi nhận `N(R)` APCI bao phủ frame replay trong chính phiên đó. Master đóng phiên hoặc gửi STOPDT trước ACK thì record vẫn là đầu backlog. Cursor đã commit tồn tại qua reboot. Nếu sự cố xảy ra sau ACK nhưng trước commit, mẫu có thể được gửi lại. ACK APCI chỉ xác nhận phiên IEC104 đã nhận frame. Replay chỉ chứa telemetry IOA 1–12.

Retention có thể xóa mẫu vừa gửi trước khi ACK đến. Owner trả kết quả `expired` cho sequence đã cấp nhưng đã bị xóa. Listener giữ cursor cũ và tiếp tục từ mẫu còn hiệu lực. ACK vượt sequence đã cấp hoặc nhảy qua đầu backlog vẫn bị từ chối.

QEMU chạy hai guest boot trên cùng image archive và xác minh boot ID khác nhau, giữ rootfs và config store ở snapshot riêng mỗi lượt. Board thật cần mount/quota riêng, UTC đáng tin cậy và bài thử mất nguồn eMMC. [Cách chạy QEMU](../../tools/qemu/README.md#lịch-sử-iec104-và-reboot-trên-arm64).

Chế độ `--archive-crash` giữ tiến trình sống tới sau khi cursor đã commit rồi dừng bằng `SIGKILL`, bỏ qua đường đóng SQLite có chủ đích. Guest đọc cursor ở bản sao file chính không kèm WAL. Boot sau phải mở image gốc, tìm lại cursor bền vững từ WAL và tiếp tục replay. Phép đo byte ghi ở block device ảo gồm toàn bộ ghi của ext4 lên đĩa archive, kể cả metadata. Kết quả này dùng để so sánh các checkpoint phần mềm. [Thống kê block device của Linux](https://docs.kernel.org/block/stat.html).

## IEC104 trong Connector

`EvnListener` và `EvnArchiveWorker` được dùng chung trong thư viện IEC104. Executable `sbk-edge-connector` nối listener với worker và là owner duy nhất của socket IEC104 lẫn DB khi chạy checkpoint Connector. Runtime giữ projection bất biến mới nhất. Connector đọc qua `telemetry.evn.read` trên ZeroMQ CURVE IPC, giữ Runtime epoch, site revision, sequence, capture timestamp và quality. Connector kiểm tuổi và thứ tự của dữ liệu. Listener tính lại age lúc encode và ưu tiên telemetry hiện hành trước replay. QEMU đưa projection mô phỏng từ site-power vào composition Runtime development để kiểm luồng giữa hai tiến trình. [Contract truy vấn](../development/ipc-query-transport.md#đọc-snapshot-telemetry-evn).

Worker chấp nhận nguồn UTC được tiêm qua composition. Khi giá trị UTC chưa tin cậy, kho giữ dữ liệu và cursor đã ghi, bỏ qua purge/capture và tạm dừng replay. Khởi động Connector ở development dùng trạng thái đồng bộ của Linux. Fixture truyền UTC mô phỏng một cách tường minh. Khi Connector nhận SIGTERM hoặc pipe kết thúc, listener dừng nhận phiên trước khi worker đóng DB. Schema SQLite v1 tiếp tục dùng trên bản build mới. [Cấu hình Connector](../../apps/connector/README.md).

Khi Runtime mất process, Connector giữ listener và kho. Snapshot cũ hết hạn chuyển sang INVALID theo timestamp gốc. Runtime khởi động lại dùng server instance và epoch mới. QueryClient thương lượng lại, Connector nhận sequence mới từ 1 khi capture timestamp tăng. Server chỉ xuất telemetry có cùng epoch với HardwareViewEnvelope `running` hoặc `degraded`, giữ quality của từng điểm. Kịch bản phục hồi kiểm cùng endpoint và khóa CURVE đã provision. [Checkpoint phục hồi Runtime](../development/nb03-connector-runtime-recovery-plan.md).
