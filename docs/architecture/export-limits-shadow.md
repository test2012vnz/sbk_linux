# Anti-export và Solar ceiling shadow

CT03 bổ sung hai bộ tính toán thuần cho một site. Runtime owner gọi tuần tự, dùng cùng clock monotonic với [snapshot canonical](device-snapshot.md). Fixture kết nối hai bộ tính cùng lúc và ghi đề xuất. Các API ghi thiết bị còn ở phạm vi CT sau.

## Anti-export

- [AntiExportShadow](../../libs/control/include/sbk_edge/control/anti_export.hpp) dùng kết quả `evaluate_export_shadow` của CT01 để tính cắt giảm theo sai số PCC. Khi PCC phát ngược, mục tiêu giảm được đưa ra ngay sau khi qua gate TTL, coherence, binding, quyền và capability. Target nằm trong dải 0 đến trần site.
- Tăng công suất cần toàn bộ mẫu PCC mới hơn mốc mới nhất của lần trước. Bước tăng là min của import vượt deadband, headroom, giới hạn W mỗi bước và tích tốc độ W/s với thời gian giữa các cửa sổ PCC. Khoảng tích lũy được giới hạn 60 giây. Dữ liệu PV/PCS mới riêng lẻ không cấp thêm bước tăng.
- Thay Runtime epoch, topology revision, policy revision hoặc owner generation yêu cầu tạo mốc PCC mới. Composition phải tăng topology revision trước khi đổi binding PCC. Thiếu dữ liệu hoặc mất quyền cũng yêu cầu mẫu mới sau lần gate đóng. Snapshot lặp giữ nguyên quyền tăng.
- Mỗi lần tăng phát một ticket monotonic và giữ gate chờ Runtime đối soát đúng ticket. Sau mất quyền, ticket còn giữ chỗ đến khi có effect đã xác minh hoặc xác nhận lệnh kết thúc mà chưa áp dụng. Mẫu PCC cho lần tiếp theo phải đến sau mốc đối soát. [Command arbitration](command-arbitration.md) và trace thiết bị sẽ cung cấp bằng chứng khi nối executor. Nhận lệnh hoặc chỉ đọc lại thanh ghi chưa đủ điều kiện mở gate.

## Solar ceiling

- Role `busbar` ánh xạ `ac.active_power.total` hoặc `hybrid.grid_exchange.active_power`, dương theo chiều import. Tổng phát ngược là tổng độ lớn của các giá trị âm từng nhánh. Nhánh đang nhập không triệt tiêu công suất đang phát của nhánh khác. Role nhánh không tham gia tải site CT01.
- [SolarCeilingShadow](../../libs/control/include/sbk_edge/control/solar_ceiling.hpp) dùng `Q = max(0, tổng phát ngược nhánh + PCC + meter offset)`. PCC, PV và mọi nhánh khai báo phải đúng binding, trong TTL và cùng cửa sổ. Khi Q vượt ngưỡng, giảm cap theo phần vượt và kéo cap xuống nếu PV đo được thấp hơn. Bước giảm tiếp theo cần cửa sổ mới và mẫu PV sau lần giảm trước, với công suất trong dung sai cap.
- Giữ cap khi Q nằm trong dải hysteresis, thiếu mẫu, quá tuổi, mất quyền hoặc khi scope vừa đổi và chưa có cửa sổ để nới. Khi Q xuống dưới hoặc bằng biên nhả và có cửa sổ mới, tăng cap theo bước tới trần nameplate. Biên mặc định là 90% ngưỡng. Khi đặt lại scope, cap hiện hữu được giữ tới lúc đạt điều kiện nới.
- Trừ phần reserve của PV không điều khiển được khỏi cap trước khi chặn yêu cầu PV. Nếu reserve vượt cap thì phần điều khiển bằng 0, có cờ báo thiếu khả năng giữ cap. Cap này áp dụng riêng PV. Công suất PCS và đề xuất site là hai trường độc lập để composition áp các constraint trên đúng kênh.

Các ca Aster được đối chiếu gồm công suất thanh cái 7.500 W dưới ngưỡng 10.000 W, trường hợp 29.900 W đưa PV 30.000 W về cap 10.100 W, và tải duy trì 30.000 W đưa cap xuống 0. Linux yêu cầu đầy đủ dữ liệu nhánh và dùng mốc mẫu PV sau bước giảm. Linux nới theo W/s và bước cấu hình cho anti-export, còn Solar ceiling nới từng bước tới nameplate.

[Checkpoint CT03](../development/ct03-anti-export-solar-ceiling-plan.md).
