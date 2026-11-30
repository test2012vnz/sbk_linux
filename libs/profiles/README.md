# Device và northbound profiles

Nạp/kiểm profile version hóa, mapping register/IOA/point và capability. Profile mô tả thiết bị ngoài board hoặc contract northbound, khác với hardware profile của board. Không renumber hoặc đổi đơn vị/profile legacy âm thầm.

## Modbus RTU profile v1

[Schema](../../schemas/device-modbus-read-v1.schema.json) mô tả một kế hoạch FC03, float32 MSW-first. Mỗi point tham chiếu key và instance của catalog domain. `address` là offset zero-based, `count` và `word_offset` là số word 16-bit. `scale` nhân giá trị nguồn để ra đơn vị canonical. Profile có ID và revision riêng.

Loader đọc tệp thường bằng `read_regular_file` với giới hạn 16 KiB. Các bước kiểm gồm depth, event, duplicate JSON key, schema, block không chồng lấn, vùng thanh ghi 16-bit, hai word cho mỗi point và instance đúng catalog. Toàn profile tối đa 16 block và 64 point. Mỗi block tối đa 125 word. Loader chỉ trả kế hoạch bất biến sau khi toàn bộ kiểm tra đạt.

`decode_block` nhận một response có đúng số word, thời điểm lấy mẫu monotonic và `span` output do caller cấp. Giá trị hữu hạn mới được publish `good`. NaN, Inf hoặc scale dẫn tới giá trị không hữu hạn trở thành `invalid_value`. Response ngắn hoặc mất kết nối dẫn tới `communication_error`. Caller có thể báo block không được thiết bị hỗ trợ bằng `configuration_error`. Các trạng thái lỗi giữ value rỗng. Index sai hoặc output thiếu chỗ giữ nguyên buffer của caller.

Profile đầu tiên `schneider.pm5300` gồm năm điểm của Aster. Mapping giữ nguyên dấu công suất, còn quy ước chiều PCC của lắp đặt thực cần phép đo bench. [Profile JSON](../../configs/device-profiles/schneider-pm5300-v1.json) · [Kế hoạch và golden](../../docs/development/dv04-device-profile-plan.md).

## Modbus RTU profile v2

[Schema v2](../../schemas/device-modbus-read-v2.schema.json) dùng FC04 với `uint16` hoặc `uint32` theo point. Dữ liệu 32-bit là LSW-first. All-ones theo đúng độ rộng là `invalid_value` và có value rỗng. Số 0 giữ nguyên. Loader giữ cùng giới hạn với v1 và kiểm thêm span chứa identity cùng vị trí device code. Với profile v2, owner đọc đúng block identity và gọi `matches_device` trước khi publish. Sai code hoặc response thiếu word khiến phép so khớp thất bại.

Profile đầu tiên theo v2 là `sungrow.string-inverter` variant `sg33cx`. Tập telemetry đọc-only gồm điện áp pha L1, công suất AC tổng, tần số, điện năng phát ngày và điện năng phát tổng. Device code dùng để chọn map trong lab. Model/firmware và serial identity trên bench có gate riêng. [Profile SG33CX](../../configs/device-profiles/sungrow-sg33cx-v1.json).

## Modbus TCP profile v3

[Schema v3](../../schemas/device-modbus-read-v3.schema.json) dùng FC04 qua TCP và format `uint16`, `uint32`, `int32` theo point. Cặp word là MSW-first. Không đặt sentinel bit cho dữ liệu integer. Miền `range` nếu khai báo được kiểm trên đơn vị canonical sau scale. Giá trị vượt miền giữ quality `invalid_value` và value rỗng. Các profile v1/v2 giữ schema và cách decode tương ứng.

`eh12.emu` revision 1 đọc telemetry aggregate gồm SOC, SOH, giới hạn sạc/xả, trạng thái và công suất pin. Điểm `battery.fault` kết hợp faulted PCS và alarm words trong hai response FC04. Thiếu một response giữ `communication_error`. [Profile EH12](../../configs/device-profiles/eh12-emu-v1.json) · [Feedback PCS/BESS](../../docs/architecture/storage-feedback.md).
