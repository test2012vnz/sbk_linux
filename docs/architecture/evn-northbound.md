# Projection EVN và Modbus TCP

Connector dùng [projection EVN](../../libs/protocols/northbound/include/sbk_edge/northbound/evn_telemetry.hpp) từ một lần capture. Mỗi capture gắn Runtime epoch, site revision, sequence và thời gian monotonic. Mỗi nguồn PCC, PV hoặc PCS phải có device ID riêng và binding kỳ vọng. Snapshot nguồn khớp đủ epoch, ID, config revision và identity generation trước khi dùng. Với một điểm tổng hợp, tất cả nguồn thuộc nhóm cần có điểm good, trong TTL và cửa sổ lệch mẫu. Projection lưu quality và thời gian mẫu tới bước encode.

## Cửa sổ chung EVN

| FC04 PDU | Đại lượng | Quy ước |
| --- | --- | --- |
| 1–2 | P-out | kW, xuất lên lưới dương |
| 3–4 | Pinv-out | kW, tổng công suất production cùng dấu PV/PCS, giữ bước W và boundary int32 theo Aster |
| 5–6 | Ainv D−1 | kWh từ bản ghi ngày địa phương đã commit, đúng ngày và scope |
| 7–8 | Q-out | kvar, độ lớn tổng Q với dấu của P-out |
| 9–14 | U L1–L3 | V, trung bình đủ các meter PCC từng pha |
| 15–20 | I L1–L3 | A, độ lớn tổng từng pha |
| 21–22 | f | Hz, trung bình đủ các meter PCC |
| 23–24 | PF | P-out chia độ lớn công suất biểu kiến |

`evn.legacy-v1` và `evn.2026-v1` dùng đúng cùng 24 word. [Encoder](../../libs/protocols/modbus/include/sbk_edge/modbus/evn_registers.hpp) dùng IEEE-754 Float32 ABCD với word cao trước. Request đọc lẻ một word hoặc một đoạn phải nằm trọn trong cửa sổ. Điểm unavailable, stale hoặc invalid được biểu diễn bằng hai word 0 theo EVN. Giá trị 0 W hợp lệ cũng cho hai word 0 và giữ quality good tại projection. Không dùng word trên dây để suy quality nội bộ.

EVN 2026 thêm FC04 501–502 với `Limit_Applied` theo kW EVN. Khi policy đúng scope, grid target import dương cho giá trị kW âm. Cờ setpoint off cho 0 kW. FC02 101 là `Enable_Applied` từ quyền setpoint và trạng thái ready. FC02 102 là `Device_Status`, báo lỗi khi toàn bộ nhóm meter PCC hoặc toàn bộ nhóm inverter PV đã cấu hình mất dữ liệu dùng được. PCS thuần không thuộc nhóm inverter trong bit này. EVN legacy trả Illegal Function cho FC02.

## Mapping điều khiển

| Function và địa chỉ | EVN legacy | EVN 2026 |
| --- | --- | --- |
| FC01/FC05 coil 11 | Setpoint enable | Setpoint enable |
| FC03/FC06/FC16 HR13–14 | % controllable capacity | kW |
| FC03/FC06/FC16 HR15–16 | kW | % controllable capacity |
| FC03 HR17–20 | 0 | 0 |

Wire dùng Float32 ABCD. Converter chung nhận chiều EVN dương cho phép xuất, đổi sang dương nhập của Runtime và làm tròn W. Giới hạn đầu vào ±100% hoặc ±1.000.000 kW, target canonical trong ±1.000.000.000 W. Giá trị % cần basis dương còn hiệu lực. FC06 giữ word cao theo đúng connection, Unit ID, profile và cặp địa chỉ. Word thấp đến trước 5 giây mới có thể tạo lệnh. Đổi profile, lệnh ghi khác và đóng connection hủy word đang chờ. FC16 chỉ xử lý trọn hai word của một target.

[GridLimitOwner](../../libs/control/include/sbk_edge/control/grid_limit_owner.hpp) giữ policy theo revision và dùng `CommandArbiter` để admit, claim và commit. Claim và commit kiểm lại lease, deadline, readiness, quyền công suất và basis. Echo của lệnh đầy đủ xác nhận admission. FC01/FC03 đọc policy đã commit. Kết quả commit trong RAM tách khỏi downstream dispatch, readback và hiệu ứng. Transaction ID Modbus khớp reply. Runtime dùng command ID tăng dần trong lease để quản lý lệnh.

Khi disable, grid target hiệu lực về 0 W và FC03 vẫn đọc target đã lưu. Legacy cho lưu target mới khi disable. EVN 2026 yêu cầu enable đang hiệu lực trước khi nhận target mới. FC05 bật hoặc tắt enable theo quyền hiện tại. Reactive write bị từ chối tại encoder/decoder, gồm cả word rời.

## Đường TCP trong QEMU

[Bộ xử lý ADU](../../libs/protocols/modbus/include/sbk_edge/modbus/evn_read_tcp.hpp) giới hạn frame tối đa 260 byte, giữ transaction ID, ánh xạ Unit ID tới profile và kiểm chiều dài MBAP/PDU. PDU hợp lệ ngoài phạm vi có exception. Frame sai MBAP bị đóng kết nối. Các function ghi trả Illegal Function trong đường thử đọc.

Listener Linux của fixture bind vào IPv4 và interface LAN khai báo. Tối đa bốn slot, mỗi slot một ADU đang đọc và một response. Frame nhận hoặc response gửi dở có deadline 500 ms, idle socket có deadline 3 giây. Mỗi request giữ một projection bất biến. View đã hết tuổi trả exception 04 cho đến khi có capture mới. Host master dùng TAP trong namespace cách ly, cùng hai virtio NIC của bài WAN/LAN.

Mode `--nb03` dùng policy xuất 5 kW có sẵn để kiểm FC04 501–502. Mode `--nb03-control` thêm writer IPv4 khai báo và giữ một lease writer tại một thời điểm. Một lệnh được giữ đến lúc owner xử lý, hết deadline 700 ms hoặc connection mất. Fixture dùng cùng lõi Runtime owner trong tiến trình lab, policy lưu trong RAM. Nhánh test có thể trì hoãn xử lý để đọc FC03 trước commit và xác minh expiry hoặc revoke.

Nối owner vào IPC/config Runtime production, map SolarBK, IEC104 và HIL còn checkpoint riêng. [Kế hoạch và evidence NB03](../development/nb03-northbound-projection-plan.md).
