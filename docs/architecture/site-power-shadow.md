# Tổng hợp công suất và shadow export-limit

`sbk::edge::control` là thư viện C++20 thuần. API trong [site_power.hpp](../../libs/control/include/sbk_edge/control/site_power.hpp) nhận snapshot bất biến do composition giữ sống tới khi hàm trả về. Cấu hình vận hành và giao tiếp giữa service chưa gọi đường này. Fixture QEMU đọc topology từ [ct01-site-power.json](../../tests/qemu/ct01-site-power.json).

## Binding, dấu và tuổi mẫu

| Vai trò | Canonical point | Dấu sau chuẩn hóa |
| --- | --- | --- |
| PCC | `ac.active_power.total` hoặc `hybrid.grid_exchange.active_power` | Dương khi import |
| PV | `ac.active_power.total` | Dương khi phát |
| PCS | `battery.active_power` | Dương khi xả |
| Nhánh thanh cái | `ac.active_power.total` hoặc `hybrid.grid_exchange.active_power` | Dương khi import trên nhánh |

- Một vùng có tối đa 300 nguồn. Mỗi device ID xuất hiện tối đa một lần trong cùng Runtime epoch. Snapshot phải khớp epoch, device ID, config revision và identity generation của binding kỳ vọng. Topology có cấu hình point sai, polarity lạ hoặc ID trùng bị trả lỗi.
- Điểm `good` đúng binding và còn tuổi được tính theo W. Hàm kiểm miền int32 trước khi làm tròn gần nhất, phần lẻ đúng 0,5 đi ra xa 0. Đảo dấu và cộng dồn dùng int64. Điểm khác quality, vắng mặt, quá tuổi hoặc ngoài miền làm số nguồn hợp lệ giảm. Các điểm khác chu kỳ trong cùng snapshot có thể thiếu mà không làm mất điểm công suất còn `good`.
- Subtotal vắng mặt nếu role chưa có mẫu dùng được. Số nguồn được khai báo và số mẫu hợp lệ phân biệt role chưa khai báo, mất toàn bộ, thiếu một phần và đủ mẫu. Subtotal `0 W` từ mẫu hợp lệ được giữ. Tổng `P_load = P_PCC + P_PV + P_PCS` cần PCC và toàn bộ nguồn đã khai báo hợp lệ. Role PV hoặc PCS không được khai báo đóng góp 0 vào phép tính. `newest - oldest <= max_sample_skew <= max_age` cũng phải thỏa. Trần tuổi và độ lệch bao gồm chính giá trị tại biên.
- CT03 dùng subtotal nhánh và khoảng sample theo role để tính giới hạn thanh cái. Nhánh giữ trong cùng topology nhưng không cộng vào tải site hoặc thời gian mẫu CT01. [Technical CT03](export-limits-shadow.md).

## Shadow export-limit

- Nếu input, binding, capability, owner, nguồn PCC hoặc production không đủ điều kiện, evaluator có reason và để trống proposal. Boolean binding/capability và owner do composition tin cậy cấp. Việc xác định một PCS khỏe để ghi lệnh vẫn dùng [hợp đồng storage feedback](storage-feedback.md), tách khỏi việc lấy điểm công suất điện hợp lệ của PCS.
- Sai số theo Aster là `P_PCC + meter_offset - safety_margin - target_import`. Đề xuất bằng `clamp(P_PV + P_PCS + min(0, sai_số), 0, production_ceiling)`. Trả `curtail` khi sai số âm hoặc vượt trần, `hold` khi dư import và đang trong trần. API chỉ xuất đề xuất tổng công suất. Điều phối actuator, tăng công suất theo ramp, lệnh in-flight, phân bổ PV/PCS và xử lý mất PCC trong executor có checkpoint tiếp theo.
- Golden đối chiếu Aster gồm PCC −500 W, PV 4.000 W cho đề xuất 3.500 W, và PCC 300 W, PV 99.000 W, PCS −99.300 W cho tải 0 W với subtotal PV 99.000 W. Linux giữ tổng 64 bit qua boundary và không lấy dữ liệu thiếu hoặc hết TTL để ra đề xuất mới.

## Đường kiểm

Native chạy nhóm `SitePower` và `ExportShadow`. QEMU `--ct01` đọc snapshot thật do các fixture PM5300/SG33CX RTU và EH12 TCP trong guest publish. Lab gửi duy nhất điểm công suất từ mỗi snapshot kèm stamp, giá trị, quality và timestamp qua stdin/stdout cục bộ. Evaluator phục dựng observation bằng builder của domain, đối chiếu binding fixture đã khai báo và chạy cùng hàm C++ với native. Độ trễ `eval_ns` chỉ đo lời gọi C++, bên ngoài JSON, IPC fixture và Modbus. Các số đo guest và hướng chạy lại nằm trong [checkpoint CT01](../development/ct01-site-aggregation-plan.md).
