# Quyền sở hữu dữ liệu và thao tác

::: tip Sau khi đọc
Bạn sẽ biết nơi đặt một thao tác mới và nơi đọc trạng thái của thao tác đó. Các ví dụ theo quyền sở hữu trong `AGENTS.md` mục 4.
:::

| Dữ liệu hoặc thao tác | Owner | Cách thành phần khác dùng |
| --- | --- | --- |
| Cấu hình persistent | Manager, `apps/manager/config_owner.cpp` | Gửi yêu cầu validate/commit và đọc trạng thái saved/applied theo revision. |
| Bus và điều khiển | Runtime, bắt đầu tại `apps/runtime/runtime_core.cpp` | Gửi intent qua arbitration. Mỗi bus RS485 chỉ có một owner/context. Web, Cloud và scan đi qua ranh giới đó. |
| Trạng thái thiết bị | Runtime dựng snapshot | Consumer đọc view bất biến có binding, revision, generation và lifetime rõ ràng. |
| Northbound và replay | Connector | Adapter đọc snapshot và gửi intent qua Runtime. ACK và cursor theo từng giao thức. |
| Policy mạng | net-agent | Các dịch vụ đọc trạng thái áp dụng. Owner mạng chịu trách nhiệm route và firewall. |
| Cập nhật hệ thống | update-agent và backend được cấu hình | Web nhận yêu cầu và xem trạng thái job. Backend install owner thực thi ghi slot sau admission. |

Ví dụ, thao tác làm mới giao diện nên đọc view của Runtime. Nếu cần đổi binding, gửi cấu hình cho Manager và kiểm kết quả apply. Đặt I/O chậm ngoài khóa bảo vệ view/state và giới hạn queue, deadline cùng backoff. Kiểm riêng enqueue, dispatch, readback và hiệu lực quan sát được.

## Đọc tiếp

Xem [cấu hình đa board](./hardware-profile.md) để phân biệt thông tin cổng, thiết bị và công trình.
