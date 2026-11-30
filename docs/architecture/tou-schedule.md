# Lịch TOU cho BESS

[TouSchedule](../../libs/control/include/sbk_edge/control/tou_schedule.hpp) là evaluator C++20 thuần. Composition dựng từ policy và những cửa sổ đã khai báo, rồi truyền giờ UTC, cờ tin cậy và clock generation hiện tại. Kết quả giữ policy revision và clock generation để consumer đối chiếu lại trước khi tạo intent.

- Policy có tối đa 16 cửa sổ, ID khác 0 và không trùng. Bit 0 của weekday mask là thứ Hai, bit 6 là Chủ nhật. Phút địa phương nằm trong 0–1.439. Biên cuối loại trừ. Kết thúc trước giờ bắt đầu tạo cửa sổ vắt sang ngày tiếp theo theo lịch của ngày bắt đầu. Cửa sổ Chủ nhật nối đúng sang thứ Hai. Validator kiểm cả phần vắt ngày khi tìm overlap.
- Giới hạn W dùng miền ±1.000.000.000 và bước 100 W theo Aster. Âm khi sạc, dương khi xả và 0 W là idle. Chế độ charge-first và quyền lấy điện lưới chỉ dùng với mục tiêu sạc. Giá trị biểu giá chỉ là đề xuất trước khi áp giới hạn BMS, SOC và ngân sách PCC/PV.
- Ngoài cửa sổ có thể trả follow-strategy hoặc idle 0 W. Policy tắt trả disabled. Clock chưa tin cậy, generation 0 hoặc UTC ngoài 2000–2099 trả clock-untrusted và để trống mục tiêu. Khi tick trở lại tin cậy, evaluator tính lại từ UTC và generation của view mới.
- Việt Nam dùng fixture offset +420 phút. Miền cấu hình ±840 phút, có độ phân giải một phút. Múi giờ thay đổi theo DST thuộc time service và policy vận hành. Ngày giờ TOU tính từ UTC và offset. Deadline thực thi lệnh dùng monotonic theo [arbitration CT02](command-arbitration.md).

CT04.1 có golden native cho thứ Hai 08:00–09:00 UTC+07, Chủ nhật qua nửa đêm, offset âm, lịch 0 W, cấu hình chồng thời gian và mất tin cậy clock. Policy và clock hiện được truyền từ caller thuần C++. Xem [phạm vi CT04](../development/ct04-bess-tou-plan.md) cho phần phân bổ và đổi chiều PCS.
