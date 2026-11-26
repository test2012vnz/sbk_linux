# NT02 N3 — DHCP, DNS và phục hồi mạng trong lab

Ngày 26/11/2026. Người dùng đã duyệt N3.0–N3.3 và phạm vi này đã đạt CP2 native WSL. [Kết quả N3](net-agent-lab.md#checkpoint-n3-trên-wsl), [technical N2](net-agent-lab.md#checkpoint-n2-trên-wsl) và [kế hoạch NT02](nt02-net-agent-lab-plan.md).

## Mục tiêu và phạm vi

Manager tiếp tục lưu `network.json` và giao apply theo revision qua ZeroMQ + CURVE. Net-agent nhận DHCPv4 trên cổng có role WAN, giữ LAN tĩnh hoặc disabled theo profile, rồi đọc lại địa chỉ, prefix, default route và DNS hiệu lực trước receipt `applied`. Ánh xạ lấy từ ID và `match.name` trong `hardware.json`. Fixture mẫu có hai cổng, planner tiếp tục lấy số cổng từ inventory.

Phạm vi là backend N3 trên Linux namespace, công cụ lab và hồi quy N1/N2 bị ảnh hưởng. DNS ở N3 là danh sách resolver hiệu lực của WAN trong lab. DHCP server cho LAN, DHCPv6, DNS proxy, firewall/IPsec, NetworkManager production, recovery sau mất net-agent hoặc mất nguồn và board/HIL thuộc các mốc riêng. QEMU là môi trường thay thế nếu WSL thiếu quyền hoặc khả năng kernel để chạy CP2.

## Các bước và điều kiện chuyển bước

| Bước | Công việc | Điều kiện hoàn thành |
| --- | --- | --- |
| N3.0 — Xác minh công cụ và cách ly | Chọn binary BusyBox `udhcpc` cho client và `dnsmasq-base` cho DHCP/DNS server fixture. Chạy hai namespace lab tách biệt, kiểm hai đầu veth, event hook, ARP probe, gia hạn và teardown child. | Có phiên bản và SHA-256, trace lease thực, event hỗ trợ được xác nhận. Hai namespace không có đường ra host. Snapshot mạng và resolver của supervisor khớp trước/sau. |
| N3.1 — Nhận lease và áp dụng | Đưa kết quả DHCP đã validate vào transaction N2, giới hạn IPv4 DHCP ở WAN. Công bố resolver lab cùng lần apply, đọc lại kernel và file, rollback tài nguyên đã thay đổi nếu lỗi. | Manager nhận receipt đúng revision. `ip` và truy vấn DNS độc lập xác nhận WAN hoạt động, LAN giữ đúng profile, apply lặp không mở thêm client. |
| N3.2 — Vòng đời và phục hồi | Duy trì lease đã chốt, xử lý renew, NAK, hết hạn, child chết, mất phiên Manager và conflict khi restore. Đưa lý do và health vào trạng thái local lab. | Timeout hoặc mất phiên giữa apply khôi phục baseline hợp lệ. Lease mất hiệu lực khiến WAN route/DNS bị thu hồi trong giới hạn đo được. LAN tiếp tục hoạt động và công việc cũ không được replay. |
| N3.3 — Tích hợp và tài liệu | Chạy CP2 qua Manager + net-agent + DHCP/DNS server, cập nhật technical và `SESSION.md`, lưu log và checksum. | Đạt ma trận tập trung bên dưới. Tài liệu phản ánh adapter, phiên bản công cụ, thời gian và hành vi đã đo. |

## N3.0 — Tool và namespace

- WSL hiện có `iproute2` 6.1.0 và `util-linux` 2.39.3. Cache Ubuntu Noble liệt kê ứng viên BusyBox/`udhcpc` `1:1.36.1-6ubuntu3.1` và `dnsmasq-base` `2.91-0ubuntu0.24.04.2`. Các gói DHCP/DNS này chưa được cài. Sau khi duyệt source, lấy gói từ nguồn Ubuntu đã xác minh, giải nén trong thư mục lab dưới `build/`, ghi version/hash và gọi bằng đường dẫn tường minh. Chọn bản `udhcpc` có ARP probe. Khởi động `dnsmasq` foreground chỉ trong namespace server với lease file riêng và DNS trả cho tên fixture, không chuyển tiếp upstream. [BusyBox](https://busybox.net/downloads/BusyBox.html), [dnsmasq](https://thekelleys.org.uk/dnsmasq/docs/dnsmasq-man.html).
- Supervisor tạo hai namespace ẩn danh mới. Manager và net-agent ở DUT. DHCP/DNS server ở upstream, nối với WAN bằng một cặp veth. Cặp LAN vẫn nằm trong DUT như N2. Supervisor xác minh inode/device hai namespace và đánh dấu cả hai đầu veth. Tách subnet WAN upstream khỏi hệ thống route của DUT để kiểm xung đột thực. Net-agent chỉ ghi trong DUT, giữ bảo vệ N2 đối với LAN, nhận diện peer WAN theo descriptor namespace đã pin, `IFLA_LINK_NETNSID` và peer ifindex do kernel trả. N3.0 phải chứng minh mapping NSID và thử từ chối namespace/peer sai trước khi cho phép ghi. Supervisor giữ quyền đưa đầu veth vào upstream. [Linux rt-link](https://docs.kernel.org/netlink/specs/rt-link.html), [ip-netns](https://man7.org/linux/man-pages/man8/ip-netns.8.html).
- Adapter chạy một `udhcpc` foreground trên WAN đã pin, dùng hook riêng chỉ chuyển event qua kênh giới hạn. Client/hook không sửa IP, route hoặc resolver và không nhận file descriptor key IPC. N3.0 kiểm trình tự `bound`, `renew`, tín hiệu mất lease, trường lifetime, timestamp monotonic của hook, ARP duplicate check và stop/reap cả child lẫn hook. Thiếu event, không chứng minh được thời điểm bắt đầu lease, không pin được peer hoặc thiếu quyền tạo namespace thì dừng tại gate và ghi rõ trở ngại. [RFC 2131](https://www.rfc-editor.org/rfc/rfc2131.html).

## N3.1 — Apply địa chỉ, route và DNS

1. Lập kế hoạch theo version/digest đầy đủ trong delivery và preflight toàn bộ cổng. Chỉ `wan` được dùng DHCPv4 trong N3. Chụp link, IPv4, route, resolver lab và lease còn hiệu lực trước thao tác. Nếu cần nâng link để nhận DHCP, ghi undo trước. Thời gian xin lease dự kiến tối đa 8 giây và luôn nằm trong cửa sổ apply đã có, chừa ngân sách cho readback, receipt và cleanup. Khi hết hạn hoặc bị cancel phải dừng và reap client mới.
2. Chỉ xét lease từ DHCPACK có IP unicast, netmask liên tục và prefix `1..30`, lifetime hữu hạn và danh sách resolver hợp lệ tối đa 4 địa chỉ. Nếu server gửi nhiều router thì dùng router đầu theo thứ tự option và kiểm router đó cùng subnet. Nếu thiếu router, không cài default route. Kiểm lại trùng subnet với LAN, địa chỉ trên cùng segment, route hiện có và danh tính interface. Chỉ chuyển địa chỉ, subnet mask, router và DNS từ lease vào trạng thái hiệu lực của lab. [RFC 2131](https://www.rfc-editor.org/rfc/rfc2131.html), [RFC 2132](https://www.rfc-editor.org/rfc/rfc2132.html).
3. Một writer net-agent áp dụng địa chỉ và route qua rtnetlink và ghi DNS vào file hiệu lực trong thư mục fixture riêng. Với WAN tĩnh, DNS lấy từ mảng `ipv4.dns`. Trường vắng hoặc mảng rỗng tạo danh sách rỗng. DNS cấu hình trên LAN khác rỗng bị từ chối ở backend với lý do rõ. Dùng atomic replace và đọc lại file, đi cùng journal của link/address/route. Chỉ WAN có default route và DNS hiệu lực. Bài kiểm tích hợp truy vấn địa chỉ resolver đọc từ file qua route WAN. Lỗi máy chủ DNS được ghi vào health, còn lỗi ghi hoặc đọc lại cấu hình làm apply thất bại.
4. Kiểm lại address/prefix/lifetime, cờ link, default route và DNS trước receipt. Agent giữ undo tới terminal ACK theo contract N2. Cho phép chuyển static ↔ DHCP trên cùng WAN và disable. Reapply DHCP dùng lại lease hiện hành của đúng interface khi lease vẫn hợp lệ và kernel/DNS khớp. Nếu trạng thái cũ chưa xác minh được, không tự nhận quyền trên đó. Việc chuyển default route đang hoạt động sang cổng WAN khác tiếp tục theo giới hạn N2. [Contract Manager IPC](../architecture/manager-config-ipc-contract.md).

## N3.2 — Lease đang chạy, mất phiên và rollback

Lease DHCP có vòng đời riêng với phiên IPC và apply deadline. Một executor backend làm owner duy nhất cho apply, renew và cleanup. IPC vẫn poll độc lập. Thiết kế admit tối đa một job apply và một client DHCP trên WAN, giới hạn frame/queue hook, ưu tiên fence và mất hiệu lực lease trước job mới. Khoá identity của lease theo namespace/link, client generation và revision đang áp dụng. Một event cũ, trùng hoặc từ child đã dừng không thể mở lại quyền ghi.

Tính hạn dùng DHCP bằng `CLOCK_BOOTTIME` từ mốc sớm đã chứng minh được trước DHCPREQUEST tương ứng, cộng lifetime do server cấp. Lần đầu có thể dùng mốc trước khi khởi động client. Renew chỉ được dùng mốc event ACK trước đó nếu N3.0 xác minh client chạy hook đồng bộ trước lần gửi DHCPREQUEST kế tiếp và event đi đúng thứ tự. Dùng lifetime hữu hạn cho địa chỉ động qua rtnetlink và xác minh bằng readback. Chừa biên cleanup trước hạn an toàn, mục tiêu thu hồi route/DNS trong 1 giây từ khi phát hiện mất hiệu lực nếu worker còn chạy và ownership vẫn xác minh được. CP1 kiểm trường hợp kernel tự gỡ địa chỉ trước cleanup để phân biệt đã gỡ hợp lệ với conflict. [RFC 2131 §4.4.5](https://www.rfc-editor.org/rfc/rfc2131.html#section-4.4.5), [Linux rt-addr](https://docs.kernel.org/netlink/specs/rt-addr.html).

| Tình huống | Hành vi |
| --- | --- |
| Renew cùng địa chỉ, prefix, router và DNS | Kiểm lại trạng thái do net-agent sở hữu và gia hạn lifetime địa chỉ. Giữ revision đã apply, không gửi thêm receipt cho transaction cũ. |
| Renew đổi địa chỉ hoặc tùy chọn, NAK, hết hạn, mất child/kênh event | Đánh dấu lease mất hiệu lực. Thu hồi DNS và route WAN do agent quản lý, dọn địa chỉ động, giữ LAN. Nếu event đổi tuple, lần áp dụng cấu hình mới cần delivery mới. Khi không xác minh được danh tính hoặc quyền sở hữu, báo degraded/cleanup failed và chặn thao tác mới trên phần không xác minh được. |
| Manager mất phiên trước terminal ACK | Fence job, dừng client đang staging và bỏ event đến muộn. Rollback theo thứ tự ngược, kể cả resolver. Chỉ phục hồi lease baseline nếu vẫn còn hiệu lực, đúng identity và còn khả năng duy trì. Nếu baseline DHCP đã hết hạn, thu hồi phần WAN và báo không khôi phục đầy đủ. |
| Manager mất phiên sau terminal ACK | Giữ cấu hình đã chốt đang còn hiệu lực. Cho phép renew đúng tuple theo quyền của trạng thái đã chốt. Nếu hết hạn hoặc mất lease trong thời gian Manager vắng, cleanup vẫn chạy. Sau reconnect, khôi phục WAN đã mất bằng một apply mới do Manager giao. |
| Lease mất hiệu lực trước khi gửi hoặc retry receipt | Chặn gửi `applied` mới và fence hoặc báo lỗi theo trạng thái receipt/delivery còn hợp lệ. Nếu Manager đã đăng ký receipt trước biến cố, đó là kết quả apply lịch sử. Trạng thái local cho thấy WAN đã degraded. `confirmed` tiếp tục thuộc Manager. |

Trạng thái lease/DNS hiệu lực và lý do lỗi chỉ dùng cho chẩn đoán lab, theo revision đã áp dụng và tuổi dữ liệu. Desired config trên đĩa giữ dạng JSON. N3 không cần migration, thay schema, thay Protobuf hoặc đổi khóa/transport. NetworkManager vẫn là hướng production của kế hoạch tổng khi chọn board và OS.

## File/component dự kiến

| Component | Phạm vi source sau duyệt |
| --- | --- |
| Backend và transaction | `apps/net-agent/network_apply.cpp`, `network_participant.cpp`, `linux_network_backend.cpp`, header tương ứng trong `apps/net-agent/include/sbk_edge/net_agent/`. Bổ sung adapter DHCP, trạng thái lease/DNS và ownership khi commit/fence. |
| Linux | `platform/linux/src/netlink_ipv4.cpp`, `platform/linux/src/netlink_message.hpp` và `platform/linux/include/sbk_edge/platform/linux/netlink_ipv4.hpp` cho peer NSID, lifetime địa chỉ và route DHCP. Bổ sung helper lab cần thiết cho spawn/event và file DNS. Tận dụng thao tác file an toàn hiện có nếu phù hợp. |
| Lab và build | `apps/net-agent/CMakeLists.txt`, `platform/linux/CMakeLists.txt`, `tests/CMakeLists.txt`, `tests/unit/net_agent/`, `tests/integration/net_agent_netns_test.py` hoặc file integration N3 kế bên, `tests/fixtures/config/net-agent/` cho DHCP/DNS, hook, công cụ và fault. Manager lab hiện có `serve` với fixture và `save-fixture`. Chỉ bổ sung điểm điều khiển fixture nếu cần đo deadline/receipt. |
| Tài liệu | Cập nhật `docs/development/net-agent-lab.md`, kế hoạch này và `SESSION.md` theo kết quả. Log và fingerprint tại `build/evidence/nt02-n3/`. |

## Checkpoint

- **CP0** sau từng thay đổi chạy build tăng dần và hồi quy trực tiếp. N3.0 kiểm binary/version, pin namespace, hook lease và cleanup child. N3.1/N3.2 tập trung vào validate lease, giả lập clock gần hạn, expiry giữa apply, fail/rollback DNS file, late event và stop/fence.
- **CP1** kiểm component, dùng clock giả cho biên gia hạn/hết hạn và race trong net-agent. Chạy một lượt WSL thật cho DHCPACK, DHCP server lease, đọc lại động, DNS fixture và apply lặp. Kiểm DHCP timeout, duplicate IP hoặc route overlap, missing/unowned link, static ↔ DHCP và disable.
- **CP2** chạy Manager + net-agent + DHCP/DNS server và đối chiếu `ip`, lease server, DNS lookup và snapshot ngoài namespace. Matrix gồm mất phiên trước và sau terminal ACK, lỗi sau ghi route/DNS, renew cùng tuple và thu hồi WAN khi server không gia hạn. Dnsmasq công bố thời hạn lease tối thiểu hai phút, nên gom một ca hết hạn thực vào CP2. Fixture tạm dừng đúng DHCP child trong ca đó để đo deadline của net-agent độc lập với thông báo `deconfig` sớm từ BusyBox. Chạy ASan/UBSan cho parser/ownership và TSan cho worker/fence, smoke Release theo phần thay đổi. Dùng lại evidence N2/PL06 cho phần giữ nguyên. Báo riêng kết quả WSL/QEMU và skip theo môi trường. [Dnsmasq](https://thekelleys.org.uk/dnsmasq/docs/dnsmasq-man.html), [quy tắc checkpoint](testing-checkpoints.md).
