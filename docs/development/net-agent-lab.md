# Net-agent NT02 trong lab

NT02 triển khai một network participant độc lập cho Manager IPC PL06 trên cùng board. Manager lưu cấu hình dạng file JSON và sở hữu revision, apply và quyết định `confirmed`. Net-agent dùng payload Protobuf v1 qua ZeroMQ `ipc://` và CURVE/ZAP. [Kế hoạch đã duyệt](nt02-net-agent-lab-plan.md) và [contract Manager IPC](../architecture/manager-config-ipc-contract.md) quy định các ranh giới.

## Mapping và áp dụng

`build_network_plan()` kiểm projection network và digest qua codec PL06, so profile hash và danh sách ID với `HardwareProfile` đã validate. Kế hoạch sắp theo ID ổn định và giữ selector của inventory. Role và IPv4 lấy từ projection. Danh sách inventory rỗng cho phép một apply không có thao tác ghi.

`NetworkBackend::prepare()` nhận cả kế hoạch và trả các `NetworkChange` chứa baseline riêng của backend. Coordinator chỉ ghi khi toàn bộ kế hoạch đã qua preflight. Backend RAM dùng bản sao state, backend Linux dùng trạng thái kernel và journal. Coordinator thử ghi và xác minh từng thay đổi dưới cùng deadline. Khi lỗi hoặc mất quyền, nó hoàn tác theo thứ tự ngược, kể cả bước ghi trả lỗi vì kernel có thể đã đổi trạng thái. Hạn cleanup chung là một giây. Nếu không xác minh được baseline, participant báo `failed` khi phiên còn hiệu lực, ghi sự kiện restore `failed` và dừng nhận apply mới.

## Backend IPv4 Linux N2

Supervisor tạo network namespace ẩn danh, kiểm namespace mới chỉ có loopback và đặt hai đầu mỗi cặp veth bên trong. Supervisor đánh dấu từng đầu bằng alias chứa nonce của fixture và tắt IPv6 theo từng veth để kernel không tự thêm route multicast khi link lên. Nó bật rồi hạ cổng một lần để kernel khởi tạo qdisc trước khi ghi baseline. Net-agent đòi `CAP_NET_ADMIN`, kiểm danh tính namespace theo device/inode và chặn namespace của supervisor và PID 1. Resolve theo `match.name`, pin ifindex, tên, alias, MAC và danh tính peer cùng namespace. Veth thuộc bridge hoặc master khác, peer ngoài namespace hoặc còn IPv6 không qua preflight.

N2 chấp nhận IPv4 tĩnh do Manager validate và role `disabled`. Default route IPv4 thuộc bảng `main` được cài duy nhất cho WAN có gateway tường minh. Disable gỡ route/địa chỉ thuộc net-agent trước khi hạ cờ admin. Preflight chặn DHCP, DNS, selector khác tên, tài nguyên ngoài quyền trên cổng, default route ngoài quyền và route ở cổng khác chồng lấn với subnet mới. Việc chuyển default route đang quản lý sang cổng khác bị chặn tại mốc này. Chạy lại cùng cấu hình đọc và xác minh lại mà không gửi lệnh ghi.

Platform dùng `NETLINK_ROUTE` với socket riêng cho mỗi request, kiểm sender kernel, sequence, ACK và kết thúc multipart. Mỗi dump có trần 64 KiB/datagram, 1 MiB tổng và 1.024 entry mỗi loại. Lỗi/truncation/interruption chặn bước tiếp theo. Backend đọc cờ admin, địa chỉ, route connected/local và default route từ kernel sau mỗi mutation và trước receipt cuối. Khi ACK không xác định, journal giữ cả trạng thái trước và sau. Rollback đối chiếu lại danh tính và chỉ gửi thao tác nghịch đảo nếu quan sát được trạng thái sau. Nếu đứng ngoài cả hai trạng thái dự kiến, backend giữ nguyên đối tượng và báo rollback thất bại.

Ở mốc N2, quyền sở hữu địa chỉ/route và journal nằm trong RAM của net-agent. Restart Manager khi net-agent còn sống có thể fence phiên và hoàn tác. Wire Manager IPC v1, schema JSON và phiên bản dependency giữ nguyên.

## Backend DHCPv4 và DNS N3

N3 bổ sung cấu hình lab tùy chọn cho backend Linux. Supervisor tạo hai network namespace ẩn danh. WAN của DUT nối veth sang namespace upstream chạy dnsmasq, còn LAN dùng cặp veth nội bộ như N2. Backend giữ descriptor namespace upstream, đối chiếu NSID bằng `RTM_GETNSID` và kiểm peer ifindex, alias, MAC và danh tính link trước thao tác trong DUT. Supervisor là tiến trình di chuyển peer. Fixture đối chiếu link, địa chỉ, route và byte của resolver hệ thống phía ngoài trước và sau.

Manager vẫn lưu desired dạng JSON. Net-agent dùng một executor cho kernel, file DNS và vòng đời lease. Worker IPC tiếp tục poll độc lập. Một DHCP client BusyBox foreground gửi metadata qua hook riêng. Descriptor 3 và 4 dành cho signal pipe của BusyBox. Hook dùng kênh datagram nội bộ riêng và eventfd báo lỗi, giới hạn frame 1.024 byte. Client chỉ nhận descriptor cần thiết, không giữ key/socket IPC hoặc ghi cấu hình mạng. Hook BusyBox chạy đồng bộ trước bước xử lý DHCP kế tiếp. [Nguồn BusyBox DHCP](https://raw.githubusercontent.com/mirror/busybox/1_36_1/networking/udhcp/dhcpc.c), [signal pipe BusyBox](https://raw.githubusercontent.com/mirror/busybox/1_36_1/networking/udhcp/signalpipe.c).

Chỉ WAN dùng DHCPv4 trong N3. Adapter validate IPv4, subnet mask, router và tối đa bốn địa chỉ DNS từ lease. Agent chặn subnet trùng LAN hoặc route hiện có, kiểm tra ARP với client và ghi address có lifetime hữu hạn. Default route DHCP có protocol `dhcp`. Gateway WAN tĩnh dùng protocol `static`. WAN static có thể lấy DNS từ file desired. DNS lab nằm trong `resolv.conf` ở thư mục fixture riêng và được atomic replace qua thao tác file Linux. Danh sách DNS rỗng không có file hiệu lực. Fixture kiểm truy vấn DNS độc lập. Trạng thái được agent quản lý là cấu hình resolver hiệu lực và trạng thái lease.

Trước receipt cuối, agent đọc lại link, địa chỉ/prefix/lifetime, route và DNS. Khi đang chờ ACK cuối, bản undo còn hiệu lực và có kiểm hạn lease trước mỗi lần gửi `applied`. Khi ACK khớp đầy đủ, executor chốt trạng thái theo revision. Renew cùng tuple làm mới lifetime và giữ revision. Renew đổi tuple, mất process/kênh hook, NAK hoặc hết hạn làm lease mất hiệu lực. Trong trường hợp ownership còn xác minh được, agent dọn DNS, default route và địa chỉ động, giữ LAN. Nếu danh tính hoặc quyền sở hữu đổi, agent báo `lease_cleanup_failed` và từ chối apply mới. Manager có thể vẫn hiển thị kết quả apply lịch sử trong khi agent đã báo `lease_lost`.

Mất phiên Manager trong giao dịch khiến executor hủy và hoàn tác. Chỉ phục hồi baseline DHCP còn hợp lệ và còn client duy trì. Khi Manager mất phiên sau ACK, renew cùng tuple và cleanup tiếp tục theo lifecycle DHCP. Sau mất lease, cần apply mới để cấp lại địa chỉ. Không có migration wire v1 hoặc schema. NetworkManager production và phục hồi sau khi chính net-agent bị kill hoặc mất nguồn thuộc phạm vi khác.

### Shutdown và thời hạn lease sau rà soát

Khi chủ động dừng agent trong lab, executor chốt fence rồi thu hồi DNS, route và địa chỉ do agent sở hữu. Agent trả cờ admin về trạng thái ban đầu đã ghi khi bind cổng. Khi quan sát khác journal hoặc khác danh tính được pin, agent giữ nguyên đối tượng đó và báo lỗi shutdown. Mất riêng phiên Manager giữ cấu hình đã chốt và executor tiếp tục quản lý lease. Khi rollback lỗi, participant ngừng nhận apply nhưng vẫn duy trì cleanup cho đến lúc được dừng.

ACK gia hạn cùng tuple thay thế deadline đã lưu, kể cả khi deadline mới ngắn hơn. Apply DHCP đọc lại lifetime đã lập trình trước receipt. Lease của đích DHCP có thể chặn receipt nếu hết hiệu lực hoặc bị rút ngắn trong lúc báo kết quả. Đích static và disabled được xác minh độc lập với lease cũ. Lease cũ chỉ dùng khi rollback có thể xác minh còn hiệu lực.

Cleanup WAN có ngân sách local độc lập với IPC. Executor giữ snapshot trước và trạng thái dự kiến sau mutation chưa xác minh. Nếu cleanup chưa hoàn tất, agent giữ ownership của phần còn lại, báo lỗi một lần và thử lại sau 250 ms. Thao tác với child tách gửi tín hiệu đã pin khỏi reap không chặn. Child đang chờ reap giữ slot DHCP. Shutdown báo lỗi nếu slot chưa reap khi hết ngân sách.

Dùng một snapshot kernel mới để verify cả kế hoạch Linux, kèm pin NSID đối với WAN và readback DNS. Các bước trước/sau mutation vẫn đọc riêng. Executor chờ tín hiệu công việc khi không có client, cleanup hoặc child chờ reap. Khi có maintenance, giữ nhịp tối đa 20 ms giữa các lần chờ không việc.

## Phiên, deadline và receipt

Coordinator mở participant với role `network_owner`, giữ một apply và một delivery key đã hoàn tất gần nhất trong phiên. Nó gọi `GetApply` qua credit liveness riêng của Client, lên lịch mỗi 250 ms với ngân sách RPC 300 ms. Lease local 3 giây tính từ lúc gửi poll có phản hồi hợp lệ. Apply còn bị giới hạn bởi deadline monotonic gốc, trừ biên an toàn của codec. Worker kiểm lại lease, deadline và stop token quanh mỗi thao tác backend. Công việc backend trong apply hoạt động ngoài coordinator và socket owner. Khi bị fence, coordinator chờ worker hợp tác dừng, khôi phục nếu cần và đóng phiên cũ trước khi mở phiên mới.

Net-agent gửi `accepted` sau khi lập kế hoạch và chỉ bắt đầu worker khi nhận ack khớp receipt. `applied` chỉ được gửi khi backend đọc lại đúng trạng thái. Lỗi khi lập kế hoạch dùng receipt `failed` của delivery hợp lệ với sequence 1. Lỗi sau `accepted` dùng sequence 2. Khi chưa biết kết quả ack, coordinator lặp lại đúng receipt trước TTL, giữ nguyên sequence và body. Sau khi gửi receipt cuối, `GetApply` có thể trả `no_pending` trước khi client nhận ack. Worker thành công giữ ảnh chụp phục hồi tới ack cuối. Reconnect không sử dụng lại công việc của phiên cũ.

Nếu RPC đã xác minh và trả đúng terminal ACK, coordinator chốt kết quả trước khi xử lý cửa sổ local đã hết hoặc stop đến đồng thời. ACK `accepted` vẫn cần cửa sổ live để bắt đầu apply. ACK sai hoặc chưa nhận vẫn fence theo quy tắc gốc.

### Cleanup và admission receipt sau R7–R9

Khi cleanup, agent xác minh danh tính link rồi đối chiếu tài nguyên còn hiện diện với trạng thái đã ghi. Tài nguyên đã biến mất sớm được tính là đã dọn. Địa chỉ, route hoặc danh tính ngoài trạng thái agent nhận diện vẫn chặn tiếp tục ghi trên cổng đó. Kiểm trạng thái đã đạt đích trước mỗi phép xóa để tránh gửi lại lệnh chỉ vì tài nguyên đã biến mất. Điều kiện verify apply vẫn yêu cầu đúng và đủ tài nguyên.

Khi rollback về DHCP, nếu lease cùng địa chỉ, prefix, gateway và DNS vẫn hợp lệ trên client và cổng đã pin, executor lấy hạn mới nhất kể cả khi lease bị rút ngắn. Nó xác minh trạng thái trước hoặc sau mutation gần nhất theo journal, cập nhật lifetime kernel rồi mới thêm lại route baseline. Sau readback, executor đọc thêm lease event và làm mới mục tiêu nếu deadline thay đổi thêm trong cửa sổ cleanup. Lease mất hiệu lực hoặc đổi tuple chuyển sang thu hồi WAN.

Mỗi lần gửi hoặc retry `applied` có bước admission trên executor để xử lý lease event đã đến. Coordinator tiếp tục poll Manager và kiểm lại cutoff trước khi gọi RPC. Chuyển sang static/disabled không dùng deadline của DHCP cũ để cho phép receipt. Kết quả đã gửi vẫn tuân theo contract terminal ACK.

Executor giữ nhịp poll 20 ms khi có DHCP client hoặc child chờ reap. Khi chỉ còn cleanup, lần thức kế tiếp theo hạn retry đã lập lịch, với job và stop vẫn có thể đánh thức sớm. [Hồi quy và phép đo R7–R9/O3](nt02-post-cp2-review-2.md).

## Target và kiểm thử

`sbk::edge::net_agent` chứa planner, backend contract và participant coordinator. Target test-only `sbk-edge-net-agent-lab` chạy backend RAM hoặc backend Linux `sbk_edge_net_agent_linux_lab` với key CURVE tạm. Manager lab dùng file store Linux và nhận file JSON tùy chọn để provision hoặc lưu qua `save-fixture`. Các thành phần ghi mạng N2 chỉ được build với `BUILD_TESTING=ON`.

```sh
cmake --build build/linux-debug --target sbk-edge-net-agent-tests sbk-edge-net-agent-lab sbk-edge-manager-config-lab
ctest --test-dir build/linux-debug --output-on-failure -R '^(NetAgent|net-agent-process$|manager-config-process$)'
```

Lượt CP2 namespace trên Linux có `ip`, `unshare`, IPv6 sysctl theo interface và quyền tạo/quản lý network namespace:

```sh
python3 -B tests/integration/net_agent_netns_test.py \
  build/linux-debug/tests/sbk-edge-manager-config-lab \
  build/linux-debug/tests/sbk-edge-net-agent-lab \
  tests/fixtures/config/site/lab-2eth.hardware.json tests/fixtures/config/net-agent
```

CTest đăng ký nhóm trên với tên `net-agent-netns`. Lượt chạy dưới user thường báo skip. Supervisor đối chiếu trạng thái link, địa chỉ và route bên ngoài trước và sau. Các ca tích hợp đọc kết quả độc lập bằng `ip`. QEMU, board thật và IPsec có checkpoint riêng.

N3.0 dùng gói Ubuntu Noble amd64 `busybox-static 1:1.36.1-6ubuntu3.1` và `dnsmasq-base 2.91-0ubuntu0.24.04.2`. Giải nén BusyBox vào `build/nt02-n3-tools/busybox` và dnsmasq vào `build/nt02-n3-tools/dnsmasq` bằng `dpkg-deb -x`. Các thư viện động bổ sung trên runner WSL gồm `libnetfilter-conntrack3`, `libnftables1`, `libnfnetlink0`, `libmnl0`, `libnftnl11`, `libjansson4` và `libxtables12`. Giải nén chúng vào `build/nt02-n3-tools/support`. Đối chiếu SHA-256 của gói với metadata APT trước giải nén. Fixture chỉ khởi động client/server trong namespace thử.

```sh
python3 -B tests/integration/net_agent_dhcp_netns_test.py build/nt02-n3-tools
ctest --test-dir build/linux-debug --output-on-failure --no-tests=error -R '^net-agent-dhcp-netns$'
python3 -B tests/integration/net_agent_dhcp_netns_test.py build/nt02-n3-tools \
  build/linux-debug/tests/sbk-edge-manager-config-lab \
  build/linux-debug/tests/sbk-edge-net-agent-lab \
  tests/fixtures/config/site/lab-2eth.hardware.json test_real_lease_expiry
```

Lượt cuối dùng lease hai phút thật và chỉ chạy tại checkpoint. BusyBox có thể phát `deconfig` sớm sau khi hết lượt rebind mặc dù lease vẫn còn thời gian. Fixture dừng server và tạm dừng đúng DHCP child để đo riêng deadline của net-agent. CTest chạy các ca ngắn và skip khi thiếu tool hoặc quyền. Log và fingerprint của môi trường WSL lưu dưới `build/evidence/nt02-n3/`. [Vòng lặp rebind của BusyBox](https://raw.githubusercontent.com/mirror/busybox/1_36_1/networking/udhcp/dhcpc.c).

## Checkpoint N1 trên WSL

| Lượt kiểm | Kết quả | Phạm vi |
| --- | ---: | --- |
| Debug CP2 | 10/10 trong 10,08 s | 8 ca C++, net-agent process và Manager Config process hiện có |
| GCC ASan/UBSan | 10/10 trong 26,75 s | Cùng phạm vi Debug |
| Clang 19 TSan | 4/4 trong 8,05 s | 3 ca participant và net-agent process |
| Debug non-root | 3/3 trong 2,59 s | Ba kịch bản net-agent process dưới UID/GID 65534, group bổ sung rỗng |

Hai tiến trình kiểm lưu file với revision mới, apply/receipt và trạng thái `confirmed` riêng, lỗi đọc lại và khôi phục, cùng restart Manager khi một cổng đã đổi. Restart giữ revision đã lưu, fence phiên cũ, khôi phục cấu hình RAM rồi chỉ áp dụng khi Manager giao công việc mới. Unit kiểm 0/1/2/64 cổng, đảo thứ tự, projection sai, mất ack, phát lại delivery gần nhất, hạn apply và poll chậm.

Log, JUnit và fingerprint ở `build/evidence/nt02-n1/`. Checkpoint chạy nhóm chịu ảnh hưởng, dùng lại CI PL06 cho phần ngoài phạm vi.

## Checkpoint N2 trên WSL

N2.1–N2.3 đạt CP2 native WSL ngày 26/11/2026. Các lượt dưới đây dùng bản fixture đã ổn định qdisc và ghi snapshot bên ngoài namespace để đối chiếu.

| Lượt kiểm | Kết quả | Phạm vi |
| --- | ---: | --- |
| Debug CP2 | 13/13 | 10 ca C++, 2 nhóm process hiện có và 1 nhóm gồm 9 kịch bản namespace |
| GCC ASan/UBSan | 11/11 | 10 ca C++ và đủ 9 kịch bản namespace |
| Clang 19 TSan | 5/5 | 3 ca participant, nhóm RAM process và đủ 9 kịch bản namespace |
| Release smoke | 2/2 | Static/reapply/disable và rollback sau ACK thêm route |
| UID/GID 65534 | Exit 77 | Runner namespace skip trước khi tạo fixture |

Đã đọc lại IPv4/prefix, cờ admin và route từ `ip`; kiểm revision 1 và 2, cùng trạng thái `applied` riêng với `confirmed`. Apply lặp giữ nguyên snapshot và số lệnh ghi. Các ca lỗi bao gồm DHCP, interface thiếu, địa chỉ hoặc route của bên khác, lỗi sau ACK cài default route, thay danh tính veth và restart Manager khi đã ghi một phần. Snapshot mạng của supervisor khớp trước và sau.

Evidence gồm log, JUnit và checksum ở `build/evidence/nt02-n2/`. Lượt Debug ban đầu ghi nhận qdisc từ `noop` sang `noqueue` sau lần đầu bật link. Fixture bản cuối khởi tạo qdisc trước khi chụp baseline. N2 dùng kiểm thử theo nhóm bị ảnh hưởng và evidence PL06 cho phần giữ nguyên. Worktree chưa được commit/push. QEMU, board thật và phục hồi sau mất net-agent hoặc mất nguồn chưa được kiểm.

## Checkpoint N3 trên WSL

N3.0–N3.3 đạt CP2 native WSL ngày 26/11/2026. N1–N3 hoàn thành phạm vi NT02 lab.

| Lượt kiểm | Kết quả | Phạm vi |
| --- | ---: | --- |
| Gate DHCP/DNS | Đạt | Pin hai namespace, DHCPACK, renew, deconfig, ARP duplicate và teardown. |
| Debug CP2 | 17/17 | 16 đơn vị kiểm đạt lượt đầu. Chạy lại nhóm DHCP namespace và đạt cả 8 kịch bản sau sửa thứ tự teardown. |
| Debug DNS | 1/1 | Truy vấn DNS lỗi sau khi server dừng trong khi revision còn apply và địa chỉ WAN vẫn hợp lệ. |
| ASan/UBSan | 6/6 | 5 ca parser/timestamp và nhóm DHCP namespace ở lượt chạy lại. |
| TSan | 5/5 | 3 ca participant và hai nhóm process RAM/DHCP. |
| Release smoke | 2/2 | DHCP/renew/transition và rollback sau ghi DNS. |
| Hết hạn lease DHCP | 1/1 | Lease server cấp 120 giây. Agent dọn WAN ở 118,42 giây từ đầu scenario, giữ LAN và chỉ khôi phục WAN khi Manager giao apply mới. |
| UID/GID 65534 | Exit 77 | Skip trước khi tạo namespace. |

Các kịch bản kiểm DNS, renew khi Manager còn hoạt động và khi Manager vắng mặt, idempotence, chuyển static ↔ DHCP, disable, timeout, xung đột subnet, peer sai, client chết và restart Manager trước ACK cuối. Lượt đầu gặp BusyBox ghi đè descriptor dành cho signal và fixture WAN bị xóa đua với upstream teardown. Bản cuối tách descriptor và xóa veth trước khi nhả namespace upstream. Lượt lease 120 giây tách deadline của net-agent khỏi deconfig sớm của BusyBox. Snapshot mạng và resolver ngoài namespace khớp trước/sau.

## NT03 F1 policy firewall v1 cho lab

`FirewallPolicy::parse()` nhận byte JSON và ghi SHA-256 của đúng đầu vào. Root có đúng bốn trường `schema_version`, `local`, `forwarding` và `protected_destinations`. Version hiện có là số nguyên `1`. File tối đa 16 KiB, JSON có depth tối đa 5 và 2.048 sự kiện parse. Key trùng, trường lạ, kiểu không phù hợp và dữ liệu quá giới hạn trả mã lỗi hữu hạn. Hai fixture nằm ở [policy rỗng](../../tests/fixtures/config/net-agent/nt03-firewall-deny-v1.json) và [ví dụ WAN/LAN](../../tests/fixtures/config/net-agent/nt03-firewall-v1.json).

| Trường | Dữ liệu |
| --- | --- |
| `local`, tối đa 32 mục | `port_id`, `direction` (`input`/`output`), `peer` là CIDR nguồn với `input` hoặc CIDR đích với `output`, `protocol` (`tcp`/`udp`) và `destination_port` từ 1 đến 65535. Kết nối mới vào gateway chỉ có thể khai báo cho LAN. |
| `forwarding`, tối đa 32 mục | `lan_port_id`, `wan_port_id`, CIDR `source`, CIDR `destination`, `protocol`, `destination_port` và boolean `masquerade`. Hai mục cùng cặp cổng, giao thức, cổng đích và có miền IPv4 giao nhau phải nhất quán về NAT. |
| `protected_destinations`, tối đa 16 mục | IPv4 CIDR chuẩn, địa chỉ network phải đúng theo prefix. Mọi allowlist forwarding hoặc local output có CIDR đích giao phạm vi protected đều bị từ chối. |

`compile_firewall_policy()` ghép ID logic vào `FirewallPort` do bên gọi cung cấp. Thông tin này gồm role, tên Linux, ifindex, IPv4 hiệu lực và trạng thái route WAN. ID/tên/ifindex trùng, nhiều WAN và subnet địa chỉ overlap trả lỗi topology. Rule trên LAN cần CIDR thuộc subnet tĩnh của cổng. Rule forward cần WAN đã có địa chỉ và route đã xác minh. DHCP bootstrap chỉ định riêng ifindex WAN theo mode và có thể tồn tại trước lúc WAN có địa chỉ. Rule trùng hoàn toàn được gộp và kết quả sắp xếp xác định. Policy rỗng có thể compile khi topology không có WAN. SHA-256 của byte fixture và kết quả compile phục vụ hai mục đích khác nhau. Thay thứ tự khai báo có thể đổi SHA-256 của file, còn policy được compile vẫn như nhau nếu tập rule và binding giống nhau.

Parser và compiler nằm trong target `sbk_edge_net_agent_linux_lab` khi `BUILD_TESTING=ON`. F1 thực hiện xử lý dữ liệu trong bộ nhớ. F2 sẽ đảm nhiệm đọc file có giới hạn, đối chiếu identity thực tế, render và ghi nftables, xác minh kernel trước receipt, cùng vòng đời guard và undo. `network.json` v1 và Manager IPC v1 vẫn là đầu vào topology của NT02 tại checkpoint này. [Thiết kế và kết quả probe F0](nt03-firewall-lab-plan.md#7-checkpoint-f0f1-trên-wsl).

```sh
cmake --build --preset linux-debug --target sbk-edge-net-agent-tests sbk-edge-net-agent-lab sbk-edge-manager-config-lab
ctest --preset linux-debug -L net_agent -E '^net-agent-(dhcp-)?netns$' --no-tests=error
```

Debug CP1 ngày 26/11/2026 đạt **28/28**, gồm 11 ca firewall mới, 16 ca C++ net-agent hiện có và một process smoke. Evidence tại `build/evidence/nt03-f1/`.

## NT03 F2 nftables lab và hoàn tác

Target `sbk-edge-net-agent-lab` nhận thêm `--firewall <policy> <nft> <libdir>` ở cuối nhóm đối số `kernel` hoặc `dhcp`. Đường dẫn policy, binary và thư mục thư viện của fixture là tuyệt đối. Mỗi phiên đọc một bản JSON có giới hạn. Namespace DUT cần khác namespace init và supervisor, có `CAP_NET_ADMIN`, cùng binding `veth` đã xác minh theo tag của NT02. Phiên bản `nft` đã kiểm là 1.0.9 và readback JSON schema 1. [Kế hoạch NT03](nt03-firewall-lab-plan.md).

Net-agent lab sở hữu `inet sbk_nt03_filter` và `ip sbk_nt03_nat`. Tag của fixture nằm trong comment của bảng. Backend đối chiếu cả hai bảng, chain/hook, tập biểu thức theo đúng thứ tự trong từng chain và membership của gate. Kernel handle và thời gian còn lại của element được bỏ qua khi so ruleset. Bảng ngoài scope có hook hoặc flowtable, tên bảng trùng và ruleset không khớp mẫu đã biết đều chặn apply và refresh. Helper nhận batch từ descriptor chỉ đọc, dùng argv cố định và env tối thiểu. Trần batch là 64 KiB, stderr 4 KiB và readback thông thường 256 KiB với tối đa 1.024 object.

Backend tính chi phí JSON của bảng không hook, handle và mark có timeout khi xét ngân sách ghi ruleset. Cấu hình static được kiểm từ preflight trước khi ghi port. Với WAN DHCP, backend kiểm model cuối theo topology đã nhận lease trước khi cài policy đích. Đường recovery cho phép đọc tối đa 512 KiB và 2.048 object. Nó có thể bỏ qua bảng ngoài scope, kể cả bảng có hook, để xác minh và đóng đúng gate hoặc xóa đúng bảng thuộc quyền sở hữu. Đường này không cấp phép apply hoặc refresh khi trạng thái bên ngoài vi phạm preflight. Mỗi lượt helper có ngân sách 250 ms trong cửa sổ thao tác, với kill và reap có giới hạn khi hủy. Lab dùng `posix_spawn` và nftables transaction của kernel. Event `firewall_stage` của fixture static mang SHA-256 của policy để đối chiếu với revision trong log apply.

Executor của NT02 thực thi một journal cho toàn topology. Preflight kiểm policy, binding và baseline nftables/sysctl. Khi đổi cấu hình, executor nạp guard chặn luồng thông thường, xác minh forwarding tắt, rồi ghi link, address, route và resolver. Sau khi đọc lại network, nó cài cấu hình firewall đích với gate rỗng. Chỉ bật `ip_forward` nếu có allowlist chuyển tiếp, sau đó kích hoạt gate có timeout. Kết nối mới khớp rule nhận conntrack mark. Gói IPv4 theo đúng cặp binding, CIDR và cổng được cho qua khi mark còn hiệu lực. NAT chỉ chọn mark của rule `masquerade`. Loopback và cặp cổng DHCP trên WAN là bootstrap. Guard protected ở OUTPUT/FORWARD chạy trước các allow. Chain filter mặc định drop. Sau write và trước từng lần gửi `applied`, executor đối chiếu cấu hình và deadline. Apply lại cùng policy và topology vẫn đọc lại nhưng giữ bảng, mark và state đang có nếu còn hợp lệ.

Gate mở tối đa hai giây mỗi lần. Khi còn chờ ACK, thời gian hiệu lực được giới hạn theo deadline apply, phiên Manager và lease DHCP nếu có. Sau ACK, executor làm mới gate cho state đã commit sau khi kiểm identity, network và lease hiệu lực. Policy không có mark cũng được audit theo chu kỳ 650 ms bằng readback ruleset, topology và sysctl, không ghi lại gate khi audit đạt.

Mất hoặc rút ngắn lease làm mất hiệu lực kết quả xác minh receipt trước khi dọn WAN hoặc thay lifetime. Nếu lease rút ngắn trong lúc chờ receipt của một lượt apply lại cùng cấu hình, executor giữ lịch refresh và thực hiện khi lượt apply kết thúc. ACK đã được Manager ghi nhận vẫn có giá trị theo contract IPC. ACK đến muộn của lượt apply lại giữ nguyên cấu hình đã có và không đưa policy đã thu hồi trở lại backend. Gặp lỗi đọc hoặc lỗi thực thi helper tạm thời, executor đóng gate và lên lịch tối đa hai lượt thử lại, mỗi lượt cách 250 ms sau lỗi. Việc mở gate đòi hỏi xác minh lại topology, lease, ruleset và sysctl. Drift hoặc hết số lần thử sẽ bỏ policy đã commit trong backend và giữ đường forwarding đóng.

Khi hủy apply, journal đóng gate và forwarding trước rồi đảo các thay đổi cổng theo thứ tự ngược. Baseline cũ chỉ được mở lại sau khi đã xác minh network, với tập conntrack mark mới. Nếu không xác minh được quyền sở hữu hoặc rollback, executor báo lỗi, thử hạ forwarding trong DUT và để gate hết hạn. Shutdown có ngân sách 2,5 giây khi bật firewall lab. Executor có thể thử đóng lại một lần sau lỗi tạm thời trong ngân sách này. Chỉ dọn network sau khi xác minh gate đóng. Trước khi xóa bảng, executor kiểm lại gate rỗng, forwarding tắt và quyền sở hữu, rồi đọc lại để xác nhận đã xóa. Restart sau crash trong DUT còn bảng cũ cần supervisor phục hồi fixture.

Trong một lượt refresh, preflight và verify sau cập nhật gate vẫn đọc cả ruleset và sysctl. Backend bỏ bước xác minh sysctl trung gian khi chế độ forwarding đã đúng và nó không ghi sysctl. Kiểm ngay sau write có thể dùng lại lần đọc kernel của chính thao tác đó khi không có callback can thiệp. Trước mỗi receipt `applied`, executor luôn đọc lại độc lập và kiểm cutoff hiện hành.

F2 đạt Debug **29/29**, nftables lab **11/11** và DHCP có bật firewall **3/3** trên WSL. Bài process crash xác nhận gate tự hết hạn dù `ip_forward` còn bằng 1. Bài sysctl drift xác nhận net-agent đóng gate và giữ forwarding tắt. Một policy đầy đủ số mục trên fixture cho readback 251.982 byte. Chứng cứ tích hợp packet hai phía với ruleset của net-agent, kiểm QEMU, board và XFRM/IPsec thuộc các checkpoint tiếp theo. [Log và phạm vi](nt03-firewall-lab-plan.md#8-checkpoint-f2-trên-wsl).

## NT03 F3 ma trận packet LAN/WAN

CTest `net-agent-firewall-netns` chạy Manager và net-agent thật với [policy packet](../../tests/fixtures/config/net-agent/nt03-firewall-packet-v1.json). Mỗi kịch bản tạo ba namespace ẩn danh gồm gateway, LAN và WAN. `tc mirred` trong gateway nối đầu peer LAN hiện có sang veth của LAN host để giữ các ràng buộc identity của NT02. WAN dùng peer namespace của fixture DHCP hiện hành. Địa chỉ thử đều thuộc các dải dành cho tài liệu, các interface do fixture sở hữu. Máy giám sát đối chiếu link, address, route, firewall, IPv4 forwarding và resolver trước/sau.

| Kịch bản | Đối chứng trên socket và capture |
| --- | --- |
| Static và TCP đang mở | LAN đến dịch vụ gateway, LAN→WAN có NAT và LAN→WAN không NAT trả về đúng IP nguồn. Cùng port gateway trên WAN bị chặn. WAN→LAN mới, cổng WAN ngoài allowlist, đích protected từ LAN và gateway, cùng gói IPv6 thử đều bị chặn. Đổi revision giữ được đường đi cho TCP mới, còn TCP đã mở trước revision gửi lại trên LAN mà không xuất hiện trên WAN. Một lỗi đọc nftables tạm thời hạ forwarding và NAT phục hồi tự động sau khi kiểm lại. |
| Rollback và khởi động lại | Trong lúc staging một revision bị lỗi DNS, SYN có ở LAN và vắng ở WAN. Manager ghi revision 2 thất bại và net-agent phục hồi IPv4 nguồn NAT của revision 1. Sau stop sạch, agent mới apply revision 2 và WAN capture nhận nguồn NAT mới. Policy gần trần được kiểm với một bảng ngoài scope không có hook. Tổng vượt ngân sách làm apply bị từ chối trước khi ghi port hoặc table do net-agent quản lý. |
| DHCP renew và loss | Truy vấn DNS đạt và NAT dùng IPv4 DHCP. Server thay lease từ 240 xuống 120 giây đúng lúc receipt apply lại còn chờ. Kernel đọc lại lifetime rút ngắn và forwarding tắt trong lúc chờ. Khi lượt apply kết thúc, luồng mới tự phục hồi qua NAT. Khi DHCP child chết, route và resolver bị thu hồi. SYN vẫn tới gateway từ LAN và WAN capture vắng luồng đó. |
| Receipt DHCP và shutdown retry | Fixture điều khiển executor ở ranh giới admission, làm DHCP child dừng và kiểm veto trước khi quyết định gửi. Sau ACK mô phỏng đến muộn, rollback vẫn về baseline đã thu hồi lease. Một ca shutdown riêng xác nhận retry sau lỗi đọc và kiểm route, DNS, cổng và bảng nftables sau stop. |
| Audit deny và recovery | Policy chỉ chặn phát hiện forwarding drift qua audit. Recovery đóng gate đã xác minh khi ruleset có hơn 1.024 object và một hook ngoài scope, sau đó xóa bảng thuộc quyền sở hữu và giữ nguyên bảng ngoài scope. |

`tcpdump` mở capture ở hai peer trước khi gửi. Fixture đối chiếu gói với IP, port và chiều đi. Các kiểm tra đích protected dùng địa chỉ IP kể cả khi gói không có cổng. Capture hợp lệ khi số gói đọc khớp số đã capture, nhỏ hơn 512 và số drop kernel bằng 0. `SBK_NT03_EVIDENCE` lưu PCAP và bộ đếm JSON cùng tên. Supervisor dùng process group riêng cho mỗi kịch bản. Nó dừng DUT và reap các tiến trình con do nó nhận nuôi khi timeout hoặc nhận SIGTERM. Ngân sách tổng dành chỗ cho cleanup và lượt snapshot cuối. Hai link do net-agent quản lý tắt IPv6 nên kết quả IPv6 phản ánh tổ hợp cấu hình link và ruleset của lab.

Cần `ip`, `tc` có `matchall`/`mirred`, `unshare`, `nsenter`, `nft` 1.0.9, `tcpdump` và bộ BusyBox/dnsmasq của NT02. Fixture ưu tiên binary đã xác minh của F0 trong `build/evidence/nt03-f0/tools/root` rồi tìm trên `PATH`. Thiếu quyền, thiếu tool hoặc phiên bản nft ngoài phạm vi kiểm trả mã skip 77. Lỗi setup và assertion sau khi đủ điều kiện là lỗi test. [Chuẩn bị gói và kết quả F0](nt03-firewall-lab-plan.md#7-checkpoint-f0f1-trên-wsl).

```sh
cmake --build --preset linux-debug --target sbk-edge-net-agent-tests sbk-edge-net-agent-lab sbk-edge-manager-config-lab
SBK_NT03_EVIDENCE="$PWD/build/evidence/nt03-f3/captures" \
  ctest --preset linux-debug -R '^net-agent-firewall-netns$' --no-tests=error -V
```

Ma trận này kiểm guard trong tình huống chưa có tunnel hoạt động. Mốc IPsec kiểm riêng IKE, XFRM, lưu lượng mã hóa và khả năng tương tác peer.

F3 đạt CP2 ngày 26/11/2026. Debug đầy đủ 677/677, Release 13/13, ASan/UBSan 13/13 và TSan 8/8 theo phạm vi chọn lọc. Cả bốn lượt xác nhận ba kịch bản packet. Lượt quyền thấp trả skip 77. [Kết quả CP2 và evidence](nt03-firewall-lab-plan.md#9-checkpoint-f3-trên-wsl).

Rà soát sau CP2 thêm các hồi quy về lease, đọc tạm thời, giới hạn model, shutdown và độ tin cậy của fixture. Lượt hai xác minh cả receipt sau mất lease, audit policy không có mark, recovery và SIGTERM. Khi chỉ verify, decoder giữ phép đối chiếu gate và ruleset, chuyển các object đã parse trực tiếp vào snapshot và bỏ bước tính byte của các object ngoài scope. [Checkpoint lần đầu](nt03-firewall-lab-plan.md#12-checkpoint-sau-rà-soát) · [Checkpoint và số đo lần hai](nt03-firewall-lab-plan.md#14-checkpoint-sau-rà-soát-lần-hai).

Log, JUnit, checksum công cụ và source tại `build/evidence/nt02-n3/`. Truy vấn kiểm health DNS nằm trong fixture. QEMU, board thật, production IPsec và phục hồi sau khi net-agent bị kill hoặc mất nguồn chưa được kiểm. Thay đổi hiện ở worktree. [Kết quả R1–R6 và O1–O2 sau CP2](nt02-post-cp2-review.md#kết-quả-triển-khai-và-kiểm-thử) ghi hồi quy và số đo bổ sung.
