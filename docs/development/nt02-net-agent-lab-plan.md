# NT02 — Net-agent áp dụng cấu hình WAN/LAN trong lab

Ngày 26/11/2026. Người dùng đã duyệt N1.1–N1.3 sau PL06 và N2.1–N2.3 cho backend Linux lab. N3 có phạm vi source riêng.

**Quyết định đã chốt ngày 26/11/2026.** IPC chạy giữa các service trên cùng một board. N1 dùng ZeroMQ + CURVE qua `ipc://` và Protobuf v1 theo baseline PL06. [Thử nghiệm `AF_UNIX` trực tiếp](manager-unix-ipc-spike.md) lưu kết quả đối chiếu quyền theo UID, restart và backpressure.

## Mục tiêu

Kiểm chứng luồng Manager lưu cấu hình mạng bằng file JSON, giao một phiên bản cấu hình cho net-agent và nhận kết quả của đúng lần áp dụng. Dùng ID cổng logic từ `hardware.json`. Profile mẫu hai cổng gán một WAN và một LAN. Số cổng lấy từ inventory của từng board. [Kế hoạch tổng NT02](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) và [validation site/network](site-config-validation.md) ghi quy tắc mapping và cấu hình IPv4.

Manager tiếp tục sở hữu desired config, revision và quyết định `confirmed`. Net-agent sở hữu việc áp dụng và đọc lại trạng thái mạng. Manager chỉ giao một transaction qua IPC sau khi có yêu cầu apply từ local authority. [Contract Manager config IPC](../architecture/manager-config-ipc-contract.md) và [technical PL06.5](manager-config-ipc.md) quy định quyền, phiên, deadline và receipt.

## N1 — Tách network participant thành component độc lập

Phạm vi đã duyệt gồm cả ba bước N1.1–N1.3. [Tài liệu N1](net-agent-lab.md) mô tả hành vi của target test này.

| Bước | Đầu ra | Điều kiện chuyển bước |
| --- | --- | --- |
| N1.1 — Lập kế hoạch áp dụng | Chuyển network projection hợp lệ thành danh sách thao tác theo ID Ethernet từ inventory. Backend lab hỗ trợ lưu trạng thái ban đầu, áp dụng, đọc lại và khôi phục. | Bộ test lập kế hoạch đạt với profile 0, 1, 2 và nhiều cổng. Đảo thứ tự phần tử vẫn ra cùng mapping. Sai profile, ID trùng hoặc thiếu bị từ chối trước thao tác ghi. |
| N1.2 — Nối participant vào Manager IPC | Net-agent mở phiên `network_owner`, poll `GetApply` và xử lý một apply tại một thời điểm. Theo dõi deadline, lease, receipt chưa được ack và kết quả đọc lại từ backend. | Chỉ ghi sau ack `accepted`. Cùng delivery key trong phiên không chạy backend lần hai. Lỗi đọc lại hoặc hủy giữa chừng có kết quả khôi phục kiểm được trên backend lab. |
| N1.3 — Kiểm hai tiến trình | Manager lab lưu file và phát delivery qua ZeroMQ + CURVE. Tiến trình net-agent độc lập chạy backend lab và trả receipt. | Kịch bản thành công nhận `applied` cho đúng revision. Kịch bản mất phiên giữa apply dừng hành động mới, loại receipt cũ và chỉ nhận apply mới do Manager khởi động. Bàn giao technical và cập nhật SESSION. |

### Cách triển khai

1. Nạp profile đã validate và dùng danh sách Ethernet theo ID. Trước khi giao backend, kiểm profile digest, version và đủ một entry cho mỗi ID trong inventory. Từ chối ID trùng, lạ hoặc thiếu, projection sai loại, topology sai role/mode và profile khác. Xây kế hoạch có tối đa một intent cho mỗi cổng, theo contract v1 và trần 64 Ethernet. Trường hợp inventory rỗng xử lý theo kết quả validation của schema hiện tại.
2. Dùng `sbk::edge::manager_config_transport` với CURVE/ZAP để xác thực principal được cấp role `network_owner` và mở participant. Chỉ nhận việc từ `GetApply`. Bind một transaction với server/owner, participant epoch, apply ID, full version, projection digest và deadline gốc. Dùng một slot work và một receipt gần nhất. Khoảng cách giữa các lần poll liveness không quá 1 giây trong lease 3 giây, với deadline mỗi lần poll tối đa 500 ms. I/O của backend chạy ngoài vòng IPC và ngoài lock.
3. Gửi `accepted` sau khi validate và giữ được slot công việc. Chờ ack hợp lệ trước khi bước sang thực thi. Gửi `applied` sau khi backend đọc lại trạng thái và xác nhận đúng kế hoạch. Lỗi ở một cổng làm lỗi cả apply. Dùng `failed` khi còn phiên và deadline hợp lệ, ghi kết quả khôi phục trong diagnostic local. Manager local health gate vẫn quyết định `confirmed`.
4. Lặp đúng receipt chưa biết kết quả với cùng sequence và body trong phiên cũ. Mỗi delivery key chỉ làm một lần trong phiên còn hiệu lực. Kiểm phiên và monotonic deadline trước dispatch, ở mỗi ranh giới mutation của backend và trước khi nhận kết quả. Dùng mốc lease local bảo thủ tính từ lúc gửi RPC liveness hợp lệ gần nhất, chỉ gia hạn khi nhận phản hồi hợp lệ. Khi quan sát mất quyền, mất phiên hoặc reset fence, hoặc khi hết deadline/lease local, dừng mutation mới, yêu cầu cancel, bỏ kết quả phiên cũ và trả lại baseline cho tài nguyên lab còn thuộc quyền của backend. Chờ cleanup có giới hạn trước khi mở work mới. Sau restart mở Hello/session mới và chờ delivery mới. Reconnect dùng backoff của Client.
5. Tái sử dụng Manager lab và test transport thật. Backend fixture điều khiển được success, readback mismatch, lỗi giữa chừng, hủy và restore. Một executable test-only mô phỏng lifecycle net-agent độc lập, dùng desired file của Manager và key lab. Sau khi fixture lỗi, kiểm trạng thái quan sát được để phân biệt restore thành công với restore thất bại.

### Phạm vi file và tương thích

| Component | File hoặc thư mục dự kiến |
| --- | --- |
| Participant, apply plan và backend boundary | `apps/net-agent/CMakeLists.txt`, `apps/net-agent/network_participant.cpp`, `apps/net-agent/network_apply.cpp`, public headers dưới `apps/net-agent/include/sbk_edge/net_agent/` |
| Build và fixture | `CMakeLists.txt`, `tests/CMakeLists.txt`, `tests/unit/net_agent/`, `tests/integration/net_agent_test.py`. Tái sử dụng `apps/manager/config_ipc_lab.cpp`; chỉ mở seam local tối thiểu ở fixture nếu cần chạy Manager và net-agent thành hai tiến trình. |
| Kỹ thuật và checkpoint | `apps/net-agent/README.md`, `docs/development/net-agent-lab.md`, `SESSION.md` |

Tái sử dụng wire Manager v1, schema network v1 và profile hiện có. N1 không cần migration hoặc thư viện mới. Executable và backend mô phỏng chỉ dùng cho test và không được install.

### Kiểm thử và điều kiện hoàn thành

- **CP0** dùng incremental build của target net-agent và test trực tiếp cho mapping, version/lease và transition được thay đổi.
- **CP1** chạy nhóm component. Kiểm inventory 0/1/2/nhiều cổng đúng schema, đổi thứ tự entry vẫn bind theo ID, trùng/thiếu ID hoặc profile/digest sai, lỗi preflight/readback, khôi phục khi hủy giữa chừng, ack rơi và duplicate delivery, stale owner/session/epoch và deadline.
- **CP2 khi nối hai tiến trình** kiểm Manager lưu file và giao cấu hình, net-agent nhận một apply, ack và trả receipt đúng version; kiểm một lượt restart hoặc lease mất giữa apply. Chạy sanitizer theo phạm vi ownership/thread đã đổi. Ghi thời gian, target và kết quả vào technical và SESSION. Dùng lại evidence PL06 cho nhóm ngoài phạm vi.
- N1 hoàn thành khi fixture hai tiến trình chứng minh một transaction hợp lệ được thực thi đúng một lần, invalid/stale input không gây mutation mới, và Manager phân biệt được `accepted`, `applied`, `failed` với `confirmed`.

N1.1–N1.3 đã hoàn thành CP2 native WSL. [Kết quả N1](net-agent-lab.md#checkpoint-n1-trên-wsl) ghi định danh từng lượt kiểm và phạm vi simulator. N2 là mốc kế tiếp.

## N2 — Backend Linux trong network namespace cô lập

Người dùng đã duyệt N2.1–N2.3. Backend Linux dùng luồng Manager ↔ net-agent của N1 để áp dụng IPv4 tĩnh, route WAN và rollback trên hai cổng veth trong lab. [Technical và kết quả N2](net-agent-lab.md#checkpoint-n2-trên-wsl).

| Bước | Đầu ra | Điều kiện chuyển bước |
| --- | --- | --- |
| N2.1 — Resolve và đọc trạng thái | Supervisor tạo namespace thử, hai cặp veth và mạng peer. Net-agent resolve ID theo `match.name` của hardware profile, ghi nhận danh tính namespace/interface và đọc link, IPv4, route qua `NETLINK_ROUTE`. | Có mapping tường minh và snapshot truy vết được. Thiếu quyền, namespace không khớp, selector thiếu/trùng hoặc interface thay đổi bị chặn ở preflight. |
| N2.2 — Áp dụng và khôi phục | Backend đổi IPv4 tĩnh, cờ link và route đã xác định thuộc quyền quản lý. Ghi bản hoàn tác trong RAM trước mỗi thao tác tới kernel. Đọc lại kernel state trước khi báo `applied`. | WAN/LAN có đúng địa chỉ và prefix, chỉ WAN nhận default route khi có gateway. Disable đưa cổng veth đã quản lý về admin-down. Lỗi giữa chừng khôi phục baseline hoặc báo `rollback_failed`. |
| N2.3 — Kiểm hai tiến trình | Manager lưu JSON, giao apply qua ZeroMQ + CURVE, net-agent áp dụng trong namespace và trả receipt. Supervisor đọc lại bằng công cụ Linux độc lập. | Khớp revision và trạng thái thật của fixture. Ca apply lỗi, cấu hình xung đột, lặp lại và mất phiên đều có evidence, cấu hình mạng bên ngoài namespace giữ nguyên. |

### Ranh giới và quyết định triển khai

- Supervisor cấp namespace tạm, pin danh tính namespace và đánh dấu các veth thuộc fixture. Net-agent kiểm danh tính khi start và trước mutation. Ánh xạ lấy từ inventory, dùng ifindex sau khi đã xác minh tên và dấu nhận diện của interface. Giữ một writer cho fixture. Thao tác mạng chỉ trong namespace đã xác minh và trên interface thuộc fixture. Nếu WSL không cấp khả năng tạo namespace hoặc quản lý veth, dùng Linux/QEMU cô lập cho CP2.
- Dùng rtnetlink ở tầng `platform/linux` cho link/address/route. Ở đường ghi, đối chiếu sequence và kết quả ACK từ kernel. Đối với dump, kiểm giới hạn buffer, multipart và tín hiệu dump bị gián đoạn. Dữ liệu thiếu hoặc lỗi giao thức chặn bước tiếp theo. ACK kernel chỉ ghi nhận thao tác; receipt `applied` cần đọc lại. [Linux rtnetlink](https://man7.org/linux/man-pages/man7/rtnetlink.7.html), [Kernel Netlink](https://docs.kernel.org/userspace-api/netlink/intro.html).
- Preflight toàn bộ kế hoạch trước lần ghi đầu tiên. N2 nhận static IPv4 và disabled. DHCP, DNS và selector MAC/device-tree được từ chối có mã lý do ở preflight cho tới phần triển khai tương ứng. Route default chỉ theo gateway WAN tường minh. Xung đột với tài nguyên có sẵn ngoài quyền quản lý làm apply thất bại; backend chỉ thay đổi địa chỉ, cờ link và route mà fixture đã cấp quyền. Với thao tác admin-down, preflight từ chối link có tài nguyên ngoài phạm vi có thể bị ảnh hưởng.
- `PortState` của N1 biểu diễn role và IPv4 ở mức nghiệp vụ. N2 cần snapshot và bản ghi hoàn tác riêng của backend, gồm namespace/interface, cờ admin, địa chỉ/prefix và route của các tài nguyên sẽ sửa. Phần xác minh dựa trên dữ liệu đọc từ kernel và phép so sánh đã định nghĩa cho mỗi intent. Role WAN/LAN tiếp tục đến từ policy. Mở rộng ranh giới backend để capture trước ghi, verify sau ghi và restore đúng bản ghi, đồng thời giữ kịch bản RAM của N1 chạy qua cùng coordinator.
- Rollback đi theo thứ tự ngược và chỉ thao tác trên đối tượng đã kiểm danh tính. Khi ACK hết hạn sau gửi, đọc trạng thái thật trước khi quyết định bước hoàn tác trong ngân sách cleanup. Interface đổi danh tính hoặc trạng thái không xác minh được được báo `rollback_failed` và chặn work mới. N2 kiểm rollback khi net-agent còn sống. Phục hồi sau khi chính net-agent bị kill hoặc mất nguồn cần scope lưu state và recovery riêng.

### File dự kiến và tương thích

| Component | File hoặc thư mục dự kiến |
| --- | --- |
| Linux rtnetlink | `platform/linux/include/sbk_edge/platform/linux/netlink_ipv4.hpp`, `platform/linux/src/netlink_ipv4.cpp`, `platform/linux/CMakeLists.txt` |
| Backend và transaction | `apps/net-agent/linux_network_backend.cpp`, `apps/net-agent/include/sbk_edge/net_agent/linux_network_backend.hpp`, `apps/net-agent/CMakeLists.txt`. Mở rộng `network_apply.hpp` và `network_apply.cpp` cho baseline/verify/restore. Điều chỉnh `network_participant.cpp` nếu cần chuyển ownership của snapshot hoàn tác. |
| Fixture và test | `tests/CMakeLists.txt`, `tests/unit/net_agent/`, `tests/integration/net_agent_netns_test.py`, `tests/fixtures/config/net-agent/`. Tái sử dụng Manager lab và chỉ thêm điểm nạp fixture static nếu cần. |
| Tài liệu và checkpoint | `docs/development/net-agent-lab.md`, kế hoạch này và `SESSION.md` |

Giữ schema và file cấu hình, Manager IPC v1, ZeroMQ/CURVE, dependency hiện có và dữ liệu PL06/N1. Phạm vi thay đổi là contract backend nội bộ và target lab. Công cụ `ip` dùng cho supervisor tạo fixture và kiểm độc lập.

### Checkpoint

- **CP0** build tăng dần target bị ảnh hưởng, kiểm parser/ACK/dump, resolve, snapshot, giới hạn quyền và rollback. Thêm regression N1 cho contract backend thay đổi.
- **CP1** kiểm IPv4 tĩnh hai cổng, gateway WAN, disable, preflight xung đột và lặp lại cùng cấu hình. Gây lỗi sau bước ghi đầu tiên để đối chiếu từng trường baseline. Kiểm fault khi thay interface và đường trả `rollback_failed`.
- **CP2** chạy Manager và net-agent qua IPC thật trong lab cô lập. Đọc lại địa chỉ, cờ link và route bằng `ip`, xác nhận receipt đúng revision. Chạy sanitizer ở phần parser/ownership bị thay đổi và reuse evidence PL06/N1 cho phần giữ nguyên.

## Các bước sau của NT02

| Bước | Phạm vi đề xuất | Điều kiện hoàn thành |
| --- | --- | --- |
| N3 | DHCP client cho WAN, DNS, conflict, timeout và recovery qua hai namespace lab. [Kế hoạch source N3.0–N3.3](nt02-n3-dhcp-dns-plan.md) đã được duyệt và triển khai. | [CP2 N3 trên WSL](net-agent-lab.md#checkpoint-n3-trên-wsl) đạt. NT02 hoàn thành phạm vi lab. |

Các bước IPsec, modem/4G, firewall production, health probation, factory-reset quiesce/purge với owner thật, QEMU và board/HIL có scope và checkpoint riêng. Thiết kế zone ở N2/N3 phải giữ đường tích hợp cho WAN/LAN binding và quy tắc mất IPsec thì chặn lưu lượng buộc qua tunnel.
