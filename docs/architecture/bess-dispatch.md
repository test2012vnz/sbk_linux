# Phân bổ BESS và đổi chiều PCS

[Bộ điều phối BESS](../../libs/control/include/sbk_edge/control/bess_dispatch.hpp) nhận snapshot canonical theo binding tin cậy và ngân sách site từ composition. Kết quả là danh sách đề xuất theo device ID. Runtime owner giữ quyền đối với transport và [arbitration](command-arbitration.md). Lịch TOU tạo yêu cầu qua [TouSchedule](tou-schedule.md) và phải còn cùng policy revision, clock generation.

## Công suất có thể phân bổ

- Công suất âm là sạc, dương là xả. Mỗi PCS cần lease sẵn có và feedback EH12 ở trạng thái ready. BMS fault, thiếu health, inactive, quá TTL và sai binding không có setpoint mới. SOC chạm trần chặn sạc, chạm sàn chặn xả. Capability tĩnh và giới hạn động BMS cùng ràng buộc mỗi chiều.
- Ngân sách sạc tổng giữ giới hạn tại PCC. TOU cấm sạc lưới áp thêm ngân sách PV. Load-first áp thêm phần dư của chiến lược, charge-first dùng phần công suất còn lại theo quyền lấy điện. Ngân sách xả đi theo headroom PCC. Composition cấp ngân sách còn hiệu lực sau khi tính các constraint của site. Thiếu ngân sách trả `no_site_budget`.
- Giới hạn per-device làm tròn xuống theo bước W. Mục tiêu site được chia theo tỷ lệ capacity hợp lệ. Phần dư lấy theo thứ tự device ID, giữ mỗi setpoint trong capacity và tổng theo đúng chiều. Phần không cấp được hiện ở `unallocated_w`. Thiết bị khỏe bị chặn bởi SOC hoặc BMS có thể nhận đề xuất 0 W để dừng. Thiết bị vắng quyền hoặc feedback không có đề xuất. Mảng tối đa 300 thiết bị mỗi site.

## Xác nhận qua 0 W

- Một guard cho mỗi PCS theo dõi binding, lease, revision và clock generation. Khi profile yêu cầu xác nhận 0 W, dấu yêu cầu mới đối nghịch số đo hoặc hướng đã giữ sẽ chỉ tạo đề xuất 0 W. Hướng đã giữ được bảo toàn khi mất quyền, bảo vệ qua lúc thiết bị đang chuyển trạng thái nhưng telemetry chưa thấy.
- Sau khi `CommandArbiter` claim và adapter ghi nhận dispatch, guard gắn đúng lệnh 0 W với trace từ snapshot đã dùng đề xuất. Đối chiếu lease, binding, authority generation, command ID, deadline, target 0 W và dung sai đúng 0 W.
- Readback 0 W vẫn chờ effect. Trace cần snapshot khỏe, đo 0 W, sequence mới và đúng binding, các mẫu lấy sau readback. Lúc xác nhận, intent vẫn phải có hiệu lực trong arbiter và effect còn trong TTL. Guard chỉ mở chiều đối nghịch cho một snapshot mới hơn snapshot đã xác nhận effect.
- Mất lease, mất feedback, scope đổi hoặc hết hạn thu hồi quyền dùng bằng chứng cũ. Nếu cần đổi chiều sau phục hồi thì xác nhận cửa sổ mới và làm lại bước 0 W. Khả năng dừng vật lý khi Runtime hoặc bus lỗi phụ thuộc cơ chế an toàn của thiết bị và kiểm trên bench.

[Phạm vi và checkpoint CT04](../development/ct04-bess-tou-plan.md).
