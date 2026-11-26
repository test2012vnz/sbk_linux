# Rà soát NT02 sau bản sửa R1–R6

Ngày 26/11/2026. Lượt rà soát đối chiếu source với [checkpoint R1–R6/O1–O2](nt02-post-cp2-review.md#kết-quả-triển-khai-và-kiểm-thử). Hai ca chẩn đoán dùng binary Debug hiện có, chạy Manager và net-agent cùng DHCP server trong hai namespace lab. Snapshot link, địa chỉ, route và nội dung resolver của WSL phía ngoài khớp trước và sau.

## Phát hiện

### R7 — Cleanup báo lỗi khi WAN đã được dọn từ kernel · P2

**Đã tái hiện trên WSL.** Với DHCP đang hoạt động, xóa địa chỉ WAN trong fixture trước khi hết lease rồi cho DHCP client giải phóng lease. Kernel cũng đã bỏ default route. Agent dọn file resolver nhưng báo `lease_cleanup_failed`, từ chối apply mới với `foreign_resolver_or_unhealthy` và thoát mã 3 khi `quit`. Lần sau vẫn bị chặn trong khi không còn địa chỉ, default route hoặc file DNS nào để thu hồi.

`matches(..., cleanup=true)` chỉ chấp nhận địa chỉ biến mất nếu lease lưu trong RAM còn tối đa một giây. `clear_kernel()` đòi toàn bộ snapshot khớp trạng thái trước khi kiểm tra đã đạt trạng thái cần dọn hay chưa. Shutdown cũng gặp cùng điều kiện. [Đối chiếu trạng thái](../../apps/net-agent/linux_network_backend.cpp#L119), [cleanup kernel](../../apps/net-agent/linux_network_backend.cpp#L602).

### R8 — Rollback hạ WAN khi DHCP vừa gia hạn với deadline ngắn hơn · P2

**Đã tái hiện trên WSL.** WAN đang dùng lease 240 giây. Trong lần chuyển sang static, giữ fault point sau khi kernel đã xóa route cũ, xác nhận dnsmasq trả DHCPACK 120 giây cho cùng IP và cùng tùy chọn, rồi để lần ghi trả lỗi. Agent báo `restore=failed` và dọn toàn bộ WAN. Địa chỉ DHCP vừa được gia hạn vẫn còn thời gian sử dụng.

`baseline_live()` yêu cầu deadline mới lớn hơn hoặc bằng deadline cũ. Khi lease bị rút ngắn, nó bỏ rollback cả khi IP, prefix, gateway, DNS, interface và client vẫn trùng. Lỗi này nằm ở đường rollback. Lượt renew bình thường đã xử lý lease rút ngắn trong R2. [Điều kiện restore lease](../../apps/net-agent/linux_network_backend.cpp#L350), [xử lý renew](../../apps/net-agent/linux_network_backend.cpp#L509).

### R9 — Receipt có thể dùng kết quả DHCP đã cũ giữa verify và send · P3

**Phát hiện qua đọc source.** Lần đọc lease cuối của apply diễn ra trong `refresh_candidate()`. Sau đó executor mới đọc snapshot kernel và DNS, rồi giao kết quả cho coordinator. Nếu event mất lease đã vào hàng đợi trong khoảng này, coordinator có thể gửi `applied` dựa trên `report_until` cũ trước lượt maintenance kế tiếp. Chưa có test chèn event đúng ranh giới này. Một terminal ACK đã đăng ký vẫn là kết quả lịch sử theo contract. Điểm cần kiểm là event đã có trước khi gửi receipt. [Verify](../../apps/net-agent/linux_network_backend.cpp#L743), [maintenance](../../apps/net-agent/linux_network_backend.cpp#L616), [gửi receipt](../../apps/net-agent/network_participant.cpp#L235).

## Tối ưu đề xuất

- **O3 — Đánh thức executor theo hạn bảo trì.** Khi chỉ còn cleanup chờ retry, executor vẫn thức mỗi 20 ms trong khi kỳ retry là 250 ms. Chờ tới hạn retry hoặc job/stop có thể bỏ khoảng 11 lượt thức vô ích mỗi kỳ. Giữ nhịp nhận event khi còn DHCP client và giữ ưu tiên fence. Đây là ước tính từ hằng số. Đo callback hoặc wakeup trước/sau khi triển khai. [Executor](../../apps/net-agent/network_participant.cpp#L47), [lịch retry](../../apps/net-agent/linux_network_backend.cpp#L554).

## Phạm vi source đã duyệt

1. **R7** Tách đối chiếu khi cleanup khỏi verify apply. Trên interface đã xác minh danh tính, chấp nhận tài nguyên do agent quản lý đã biến mất sớm và công nhận cleanup hoàn tất nếu trạng thái đích đã đạt. Nếu còn route hoặc địa chỉ thuộc agent, xóa đúng đối tượng đã đối chiếu. Giữ nguyên tài nguyên ngoài quyền sở hữu và chặn apply nếu chưa xác minh được trạng thái liên quan. Test biến mất sớm, ngoại lệ có đối tượng khác xuất hiện, và shutdown cho phép apply lại trong cùng namespace.
2. **R8** Tách tuple lease và deadline khi restore. Với client, cổng và tuple giữ nguyên, dùng deadline mới nhất còn hợp lệ để lập lại lifetime và xác minh readback. Đối chiếu journal theo trạng thái thực đã được ghi trước khi chạy phép nghịch đảo. Chặn khôi phục nếu client mất, đổi tuple hoặc lease hết hạn. Giữ chính sách phiên và toàn vẹn trạng thái N2/N3. Kiểm DHCPACK 240→120 giây trong lúc apply static lỗi, và ca lease thực sự hết hiệu lực.
3. **R9** Tạo fault point có thể chèn event giữa verify và receipt. Nếu tái hiện, để backend executor xử lý event và hạn hiện hành trước khi coordinator gửi `applied` lần đầu hoặc retry. Chặn receipt dùng trạng thái đã mất hiệu lực. Giữ nhận terminal ACK hợp lệ đã được RPC xác minh. Khi event tới sau lúc gửi, xử lý theo vòng đời lease và lịch sử kết quả hiện có.
4. **O3** Cho executor dùng hạn bảo trì kế tiếp khi chỉ còn pending cleanup. Kiểm số lần thức, thời gian retry, khả năng đánh thức bởi job/stop và phản ứng khi mất DHCP. Giữ O3 nếu số lần thức giảm và các đường lỗi đạt regression.

Phạm vi dự kiến gồm `apps/net-agent/linux_network_backend.cpp`, `apps/net-agent/network_participant.cpp`, header backend contract tương ứng và fixture/unit dưới `tests/unit/net_agent/`, `tests/integration/net_agent_dhcp_netns_test.py`. Cập nhật [technical NT02](net-agent-lab.md) và [SESSION](../../SESSION.md) cùng source. Giữ Manager IPC v1, schema JSON, dependency và quyền giới hạn ở namespace lab.

CP0 chạy ca trực tiếp theo từng lỗi. CP1 kiểm apply/rollback, lease và stop/fence. CP2 gom nhóm NT02 bị ảnh hưởng, ASan/UBSan cho snapshot và TSan cho thay đổi executor. Chạy ca lease 120 giây tại checkpoint vì đường cleanup chung thay đổi.

## Checkpoint sau sửa trên WSL

| Lượt | Kết quả |
| --- | --- |
| Debug CP2 | 20/20 đơn vị CTest, gồm nhóm process Manager, RAM, IPv4 tĩnh và DHCP namespace. Kiểm lại đúng ca timer sau khi bổ sung assertion thời điểm callback. |
| ASan/UBSan | 9/9 đơn vị CTest và 5/5 ca DHCP trọng tâm. |
| TSan | 7/7 đơn vị CTest và 5/5 ca DHCP trọng tâm. |
| Release smoke | 3/3 ca, gồm cleanup khi IP biến mất, rollback theo lease rút ngắn và mất lease trước receipt. |
| Lease 120 giây thật | 1/1. Thu hồi WAN ở 118,45 giây từ đầu kịch bản. LAN hoạt động. Manager giao apply mới trước khi WAN được cấp lại. |

- **R7** Xóa địa chỉ WAN sớm trong fixture rồi giải phóng lease. Cleanup hoàn tất, apply lại được và shutdown trả về baseline. Ca địa chỉ ngoài quyền quản lý xác nhận agent giữ địa chỉ thay thế, từ chối apply và báo lỗi dọn đúng.
- **R8** Khi apply static lỗi sau mutation route, lease cùng tuple do dnsmasq gia hạn từ 240 xuống 120 giây được dùng cho rollback. Readback thấy IP, route và DNS trở về baseline DHCP với lifetime 119 giây tại thời điểm đo.
- **R9** Ca fault dừng DHCP child sau khi kernel/DNS đã verify và trước admission. Agent fence và rollback. Manager không ghi `applied` cho delivery đó. Unit xác nhận mọi lần gửi lại receipt `applied` đi qua admission.
- **O3** Unit với deadline 250 ms đếm đúng một lần chạy maintenance, ở hoặc sau deadline, trong cửa sổ quan sát 380 ms. Nhịp cũ 20 ms tương ứng khoảng 12 lần kiểm trong 250 ms khi chỉ có cleanup chờ. Fixture xác nhận retry vẫn hoàn tất khi Manager offline. Đường đọc kernel của O1 vẫn đo 12 snapshot cho apply hai cổng và 2 cho reapply.

Log, JUnit và checksum lưu trong `build/evidence/nt02-post-cp2-review-2/`. Snapshot bên ngoài fixture giữ nguyên. Nghiệm thu trên WSL, chưa commit/push hoặc kiểm QEMU và board thật.
