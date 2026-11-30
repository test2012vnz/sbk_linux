# Transport

Contract giao dịch/bus, timeout, scheduler và connection policy có giới hạn. Protocol adapter dùng contract này khi phù hợp; tài nguyên OS cụ thể nằm trong `platform/linux/`. Mỗi bus có một owner; scan và control không mở bus riêng.

## TransactionScheduler

`TransactionScheduler` nhận một tập endpoint ID, clock monotonic và giới hạn worker, số việc chờ, thời gian xử lý. Mỗi endpoint có tối đa một giao dịch đang chạy. Worker chọn việc sẵn sàng đầu tiên theo thứ tự nhận và có thể vượt qua một mục đang chờ endpoint bận. Số callback còn sống tối đa gồm số worker cộng dung lượng hàng đợi. Composition lab giới hạn payload theo loại lệnh.

`submit` trả mã nhận việc và một `future` cho mỗi việc đã nhận. Deadline thực tế là thời hạn sớm hơn giữa deadline caller và ngân sách tính từ lúc nhận. Mục hết hạn hoặc bị hủy được trả kết quả khi worker xử lý hàng đợi, với callback được bỏ qua. Callback chạy ngoài state lock. Nó nhận token kết hợp từ caller và scheduler, rồi trả về trước khi caller dùng dữ liệu đầu ra qua completion. Callback ném exception trả `failed`; worker tiếp tục xử lý việc sau.

Owner gọi `shutdown` để dừng nhận việc, hủy các việc chờ, yêu cầu hủy các việc đang chạy và đợi worker kết thúc. Clock, adapter và dữ liệu được callback mượn phải sống qua thời điểm hoàn tất. Callback tuân deadline/cancellation và để owner quản lý shutdown. Target build hiện dùng trong DV02 lab. [Kế hoạch và checkpoint](../../docs/development/dv02-tcp-pool-scheduler-plan.md).

`waiting_high_watermark()` trả đỉnh độ dài hàng đợi đã ghi khi nhận việc. Chỉ số tính mục chờ và giữ giá trị qua các lượt đo trong vòng đời scheduler.
