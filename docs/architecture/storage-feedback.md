# Telemetry và feedback PCS/BESS

## EH12 EMU

Profile `eh12.emu` đọc block aggregate `100/53` bằng FC04 qua Modbus TCP. Công suất pin dùng `int32` MSW-first, đơn vị gốc 100 W. Công suất âm khi sạc, dương khi xả và 0 khi idle. SOC/SOH dùng bước 0,1% với miền 0–100%. Trạng thái điều hành có miền 0–5. Driver dùng cùng connection, mutex, cancellation và deadline cho FC03 lẫn FC04.

`battery.fault` có nguồn từ `203/1` và `218/20`. Faulted PCS lớn hơn 0 hoặc alarm words ở offset 10–19 khác 0 tạo giá trị 1. Nếu mất một trong hai reply thì quality là `communication_error` và value rỗng. Snapshot của fixture giữ các điểm aggregate tốt để consumer quan sát khi health thất bại.

## Đánh giá readiness

`assess_eh12_storage_feedback` nhận snapshot bất biến, binding tin cậy, tuổi tối đa và giới hạn công suất cấu hình cho mỗi chiều. Sai binding, thiếu sample, quá tuổi, dữ liệu ngoài miền hoặc không có fault hợp lệ trả `unavailable`. Fault rõ ràng trả `faulted`. Khi dữ liệu đủ, trạng thái 0–1 là `inactive`, trạng thái 2–5 là `ready`. Giới hạn hiệu lực lấy mức nhỏ hơn giữa cấu hình và số đo khả dụng từ thiết bị. Direction dùng dấu của công suất đo.

## Vòng đời bằng chứng lệnh

`StorageCommandTrace` hỗ trợ owner Runtime theo dõi một intent đã qua arbitration. Admission cần snapshot `ready` và target nằm trong giới hạn hiệu lực. Sau `accepted`, executor cung cấp bằng chứng gửi để ghi `dispatched`. Readback khớp command ID, target W, khoảng từ dispatch đến deadline và tuổi tối đa mới chuyển qua `readback_verified`.

`effect_observed` cần snapshot mới hơn baseline, cùng binding, các mẫu lấy sau readback và công suất đo trong tolerance cấu hình. Khi target khác 0, chiều công suất phải đúng. Readback và quan sát đều dùng clock monotonic. Owner cập nhật `refresh` khi mất authority hoặc đạt deadline để đóng trace chưa kết thúc. Tra cứu `progress` trả trạng thái đã ghi. Tracker quản lý bằng chứng trong bộ nhớ và không gửi lệnh. [DV05 và evidence](../development/dv05-pcs-bess-plan.md).

Khi effect đã được xác nhận, trace lưu stamp của snapshot, mốc mẫu cũ nhất và mốc xác nhận. Guard CT04 dùng bộ bằng chứng này với intent 0 W đúng lease, binding và deadline trước khi đề xuất hướng đối nghịch. [Đổi chiều PCS](bess-dispatch.md#xác-nhận-qua-0-w).
