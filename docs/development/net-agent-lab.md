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

Đường đọc PL10 dùng cùng worker của Linux backend để lấy mẫu Netlink và
resolver khi đang không có apply. Chỉ publish cấu hình vừa được owner
công nhận và còn khớp port ID, binding phần cứng và quyền sở hữu hiện
tại. Nhịp lấy mẫu 1 giây, ngân sách đọc 100 ms và publish tối đa
120 ms. Mất lease DHCP hoặc bằng chứng sai loại bỏ giá trị liên quan.
RPC publish chạy riêng với receipt và hết hạn độc lập.
Với backend DHCP thường, DNS đổi khi renew làm thu hồi lease theo
policy NT02. API ẩn dữ liệu cũ rồi cho thấy DNS mới sau khi apply và
đọc lại thành công.
[Hành vi API và ca HTTPS](web-ui-v14-foundation-api.md#mạng-v2-và-dữ-liệu-đang-chạy).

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

## Checkpoint WAN/LAN QEMU 256 MiB

Guest x86_64 boot từ rootfs Release C1 và chạy preflight profile 256 MiB trước khi tạo store của Manager. QEMU cấp đúng hai NIC virtio trên hai segment user-mode cách ly, không có bridge hoặc chuyển tiếp cổng host. Fixture đối chiếu MAC của NIC nhận diện được với ID `eth_1` (WAN) và `eth_2` (LAN) trong file JSON.

Runtime, Manager và net-agent chạy đồng thời trong guest. Net-agent giữ guard N3 và làm việc với hai cặp `veth` có danh tính được pin. WAN lab nhận DHCP/DNS từ dnsmasq ở namespace upstream. LAN lab dùng `198.51.100.2/24`. Bài kiểm dừng dnsmasq và kết thúc đúng DHCP child để kích hoạt `lease_lost`. Nó kiểm WAN mất địa chỉ, default route và file DNS. Sau khi dnsmasq lên lại, Manager giao apply mới cho cùng revision và kiểm lại lease, DNS và default route. LAN trả lời ARP qua veth ở ba thời điểm trước mất lease, đang mất lease và sau apply lại.

Tải IPC yêu cầu đủ 40 snapshot Runtime và 40 lần đọc `GetOwnerStatus` từ Manager, với client hoạt động qua cả hai chuyển trạng thái. Trình đo dùng principal `observer`, dành phiên principal `network` cho net-agent theo giới hạn của profile 256 MiB. Sampler ghi `MemAvailable` thấp nhất và PSS cao nhất của từng dịch vụ theo ba giai đoạn. Điều kiện đạt là còn ít nhất 25% `MemTotal` khả dụng trong mỗi mẫu, swap bằng 0, không có OOM và ba dịch vụ dừng sạch. Bài kiểm chạy chế độ DHCP, không khởi động daemon IPsec. Điều khiển trực tiếp NIC virtio và tích hợp trên board thuộc checkpoint adapter sau. [Runner](../../tools/qemu/README.md#wanlan-trên-qemu-x86_64-256-mib).

Checkpoint x86_64 đạt **1/1**. Ghi nhận 100 mẫu tải với `MemAvailable` thấp nhất **123.656 KiB**. Runtime, Manager và net-agent duy trì phản hồi trong chu kỳ mất lease và apply lại. Trình đo kiểm lifecycle Runtime giữ trạng thái `degraded` của mẫu C1 trong cả 40 snapshot. [Bảng RAM và evidence](board-256mib-ethernet-ipsec-capacity-plan.md#kết-quả-cp2-x86_64-ngày-29112026).

Image ARM64 gọi `serve-256mib` cho Runtime và Manager đã cross-build. Chế độ này bật profile IPC giới hạn RAM và giới hạn Ethernet khi nạp phần cứng. Manager nhận thư mục fixture tường minh. Cùng kịch bản kiểm hai vai trò theo MAC, DHCP và ARP trên topology N3. `dnsmasq` chọn đường dẫn thư viện theo kiến trúc guest. Sampler đọc `MemAvailable` mỗi 100 ms và PSS khi vào từng giai đoạn rồi mỗi giây trong giai đoạn. Đồng hồ ảo của QEMU ARM64 phục vụ đánh giá hành vi và bộ nhớ trong lab.

## Net-agent lab điều khiển NIC virtio

Chế độ `dhcp-virtio` dùng cùng executor, transaction, readback, DHCP child, file resolver và cleanup của backend Linux. Agent yêu cầu namespace đã pin, MAC từ hardware JSON, bus và thiết bị cha `virtio` do rtnetlink trả về, alias fixture, IPv6 bị tắt và NIC không có master hoặc peer ngoài namespace. Số link trong namespace phải tương ứng với toàn bộ inventory Ethernet tối đa hai cổng cộng loopback. Mỗi lần đọc trước write hoặc cleanup đối chiếu lại identity của link. N3 vẫn dùng kiểm peer veth và namespace upstream.

Runner direct tạo hai TAP trong một namespace host tạm, mỗi TAP nối đúng một NIC guest. DHCP/DNS peer chỉ listen trên TAP WAN. TAP LAN có địa chỉ `198.51.100.3/24`. Trong guest, supervisor chuyển hai NIC đã đối chiếu bus/MAC vào namespace DUT riêng. Kịch bản ping peer qua chính NIC LAN trước, trong và sau mất lease WAN. WAN nhận lease từ peer qua virtio, dọn địa chỉ, route và DNS khi DHCP child dừng, rồi lấy lease mới sau apply. Khi agent dừng, fixture đối chiếu snapshot mạng DUT với baseline. [Kế hoạch và evidence](qemu-direct-virtio-plan.md).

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

## VP02.3B.1 lifecycle IPsec với backend giả

Participant chỉ nhận network v2 khi backend cung cấp `IpsecLifecycle`. Nó đối chiếu digest của delivery, hardware profile và toàn bộ danh sách port ID rồi chuyển `DeliveryKey` cùng policy v2 đầy đủ cho executor. `DeliveryKey` mang phiên Manager, apply ID, version đủ các trường, digest và deadline monotonic. Deadline và lease vẫn được kiểm qua `OperationWindow`. Backend Linux lab hiện chạy với capability v1. Sau khi backend có lifecycle bắt đầu áp v2, cùng instance từ chối apply v1 để tránh đi vòng qua policy bảo vệ. Wire và schema giữ từ VP02.2. [Contract IPC](manager-config-ipc.md#network-v2-của-vp022).

Executor preflight Ethernet rồi xác minh VPN guard đóng trước các lần ghi. Guard giữ hợp của prefix protected hiện tại và candidate. `observe` phải trả về ảnh chụp nhất quán trong socket epoch hiện hành và chứng minh quyền sở hữu. `reconcile` dùng đúng ảnh chụp đó, chờ xác nhận các attempt cũ đã dừng rồi đọc lại trạng thái sạch cả connection, CHILD SA và XFRM. Bước này chạy kể cả khi lần đọc đầu rỗng vì thao tác phía daemon có thể kết thúc muộn. Sau đó mới ghi Ethernet, áp policy và route, load connection và gọi initiate tối đa một lần nếu bật tunnel. Callback chỉ nhận metadata và tham chiếu credential trong plan.

Receipt `applied` yêu cầu Ethernet, guard, policy và route khớp. Khi IPsec bật, connection phải có bằng chứng ACK load cho đúng `DeliveryKey` trong cùng socket epoch. Nếu đã có CHILD, hợp đồng backend yêu cầu xác minh IKE/CHILD và peer/selector. Lifecycle đối chiếu interface ID cùng SPI inbound và outbound giữa daemon và XFRM. Nếu cả hai nguồn đều chưa thấy CHILD, receipt vẫn có thể xác nhận cấu hình cục bộ. Khi IPsec tắt hoặc thiếu cấu hình tunnel, cả connection, attempt và đường SA phải rỗng. Trước mỗi lần gửi `applied`, executor lặp readback và coordinator kiểm lại epoch/generation quan sát, deadline và lease. Journal chỉ được bỏ sau ACK đúng receipt.

Khi lệnh lỗi, kết quả không rõ, mất receipt admission hoặc bị hủy, executor thử xác minh guard đóng bằng ngân sách dọn riêng, rồi hủy chờ phía client và vô hiệu epoch. Daemon có thể vẫn chạy. Nếu guard đã được xác minh, executor hoàn tác Ethernet và báo `contained` để biểu thị đã giữ bảo vệ trong khi trạng thái IPsec còn cần reconcile. Nếu chưa xác minh được guard, executor giữ Ethernet hiện tại và báo rollback thất bại. Lần apply v2 mới phải đi qua readback/reconcile trong phiên socket đang sở hữu, kể cả khi IKE ID trùng số với phiên cũ.

Mốc này kiểm transaction và receipt bằng fake. Phần mở quyền truyền VPN, client VICI, kernel XFRM/nftables, retry tự động sau commit và kiểm lưu lượng nằm ở các bước tích hợp sau. [Kế hoạch adapter Linux](vp02-vici-spike.md#vp023b--kế-hoạch-adapter-linux).

## VP02.3B.2 backend IPsec Linux lab

Backend v2 được bật bằng `SBK_EDGE_ENABLE_IPSEC_LAB=ON` cùng `BUILD_TESTING=ON` và chỉ được nối khi caller cung cấp `IpsecLabConfig`. Cấu hình lab cung cấp socket `charon`, đường dẫn nft, `if_id` và ánh xạ tham chiếu credential/trust sang chứng thư công khai. Fixture nạp private key vào daemon riêng. Agent gửi chứng thư công khai DER trong `load-conn` để daemon giữ AppArmor hiện hành. Việc áp cấu hình diễn ra trong namespace DUT đã pin và một instance chọn một owner nftables. Cấu hình được chọn từ projection có `DeliveryKey` đã xác minh. WAN IPv4 tĩnh và DHCP dùng chung lifecycle IPsec. LAN dùng IPv4 tĩnh. Hai chế độ WAN dùng chung schema và wire v2 hiện có.

Client VICI phía Linux dùng archive `davici` 1.7 tại commit `c8f55cc8df7d2333422dc9233b30bd0eb9917883` và SHA-256 đã khóa. CMake tạo bản build lab giới hạn frame nhận 512 KiB và dùng `MSG_NOSIGNAL` khi gửi. Socket nằm trong thư mục root mode `0700`. Client kiểm `SO_PEERCRED` cùng namespace của PID peer, chỉ chờ một command trên mỗi socket, giới hạn số event và dữ liệu decode rồi ngắt kết nối khi trao đổi hết hạn hoặc mất xác minh.

Guard nftables chặn protected CIDR trong cả OUTPUT và FORWARD trước khi net-agent sửa Ethernet, XFRM, route hoặc connection. Một lần chạy nft của IPsec lab có trần 750 ms và vẫn bị giới hạn bởi deadline của thao tác đang gọi. Lifecycle lấy inventory từ `get-conns`, `list-conns` và `list-sas`, so tên riêng do net-agent sở hữu và dọn đúng IKE ID vừa đọc trong cùng socket epoch. Thu hồi connection và SA là hai thao tác riêng. `terminate` có thể trả `success=no` sau khi quá hạn chờ peer, kể cả khi đã dọn cưỡng bức tại chỗ. Backend dùng readback của cùng socket epoch và kernel để xác nhận trạng thái rỗng. Nếu một attempt tồn tại chưa xác định và cùng daemon chưa có IKE ID để xác minh, backend giữ chặn. Supervisor lab có thể khởi động lại daemon trong namespace riêng để thiết lập lại bằng chứng.

`load-conn` được gắn với đủ `DeliveryKey` và socket epoch. Route tới peer phải nằm trên WAN. Route protected phải đi interface XFRM đã xác minh theo `if_id`, parent, alias và địa chỉ nguồn LAN. Metadata dùng cho quyết định gồm selector, tunnel endpoints, reqid, direction và SPI. Kernel có thể đặt material của SA trong datagram netlink, parser chỉ trích metadata và xóa buffer sau đọc. Private key và khóa SA vắng trong API/lỗi/evidence của backend.

VPN ACL được xét sau ACK của receipt và một vòng đọc lại SA/policy/route. Ruleset kiểm đúng interface XFRM, source/destination và protocol. Các flow VPN dùng gate conntrack có thời hạn dành cho ruleset đã xác minh. Luồng chính sách Internet của v2 giữ NAT theo rule khai báo. Đổi hoặc mất proof làm ngừng gia hạn và đóng gate, giữ bảo vệ protected. Shutdown dọn SA và route khi còn xác minh được owner, giữ guard tới khi supervisor hủy namespace fixture. Đưa daemon và phần cứng qua reboot, vận hành provisioning credential và recovery của Manager thuộc các checkpoint sau.

```sh
cmake --preset linux-debug -DSBK_EDGE_ENABLE_IPSEC_LAB=ON
cmake --build --preset linux-debug --target sbk-edge-vici-version sbk-edge-ipsec-vp02-lab
bash tools/qemu/run-vp01-smoke.sh davici
bash tools/qemu/run-vp01-smoke.sh backend
```

VP02.4 cho phép net-agent mới nhận lại guard của lần dừng sạch nếu snapshot nftables trùng chính xác model guard, marker trong namespace đúng, không có mark cấp quyền và forwarding đã tắt. Guard có phạm vi khác hoặc ruleset còn chứa quyền từ tiến trình cũ làm preflight từ chối. Net-agent mới phải mở phiên IPC mới và nhận delivery mới. [Recovery của Manager](config-owner.md#phục-hồi-cấu-hình-mạng-v2-ở-vp024).

## VP02 WAN DHCP cho IPsec trong lab

- Profile dùng `ipv4.mode=dhcp` trên port có role `wan`. IPsec backend dựng guard OUTPUT/FORWARD và cho UDP DHCP trên đúng veth WAN đã pin trước khi client bắt đầu discover. Linux network backend tiếp tục sở hữu client, lease, route, địa chỉ và file resolver trong lab.
- Trước IKE, backend đối chiếu địa chỉ cùng prefix, gateway và lifetime của lease với netlink, kiểm default route thuộc owner, kiểm route tới peer ra đúng WAN và xác minh route XFRM. Subnet WAN nhận qua DHCP phải tách khỏi LAN và các CIDR protected của guard. Sau `initiate`, backend đọc lại trong tối đa một giây và trong deadline của apply để chờ CHILD trong charon khớp XFRM của kernel. Receipt `applied` còn đòi hỏi lease hợp lệ và đủ thời gian đến hạn gate nftables. Quyền VPN mở sau ACK Manager và readback mới. TTL cấp quyền WAN/VPN bị giới hạn bởi hạn lease đã xác minh trên `CLOCK_BOOTTIME`.
- Gia hạn cùng địa chỉ, prefix và gateway cập nhật lifetime của địa chỉ, đồng thời cập nhật file resolver nếu DNS thay đổi. Lease ngắn hơn buộc hạ quyền WAN trước khi cập nhật lifetime, rồi kiểm lại để cấp quyền cho SA đang có. Đổi địa chỉ, prefix, gateway hoặc mất lease thu hồi VPN và các quyền WAN thông thường trước khi dọn địa chỉ, route và DNS. Guard giữ quyền quản trị LAN cục bộ theo ACL đã áp cùng DHCP bootstrap. IKE/CHILD cũ được đối soát và dọn ở lần apply kế tiếp hoặc khi shutdown.
- Sau khi dọn WAN, Manager cần gửi một apply mới. Có thể áp lại cùng revision để nhận lease mới và thương lượng SA theo địa chỉ mới. Quy trình apply đi qua guard đóng trước khi ghi như apply tĩnh, nên phiên quản trị có thể gián đoạn trong lúc thực hiện apply. Trạng thái `applied` của Manager lưu receipt theo lần apply và không phản ánh sức khỏe tunnel tức thời.

```sh
cmake --build --preset linux-debug --target sbk-edge-vici-version sbk-edge-ipsec-vp02-lab sbk-edge-manager-config-lab
bash tools/qemu/run-vp01-smoke.sh dhcp
```

Chế độ `dhcp` dùng preset Debug đã bật IPsec lab và BusyBox đã chuẩn bị cho NT02. Dnsmasq và charon chạy trong namespace của guest QEMU. PCAP bắt trên WAN của DUT, thử cả probe từ gateway và probe chuyển tiếp từ LAN. [Quy trình và evidence QEMU](vp02-ipsec-integration-plan.md#12-checkpoint-wan-dhcp-cho-ipsec).

## VP02 guard sau reboot trong lab

Fixture reboot dùng WAN/LAN tĩnh và giữ file cấu hình của Manager trên overlay QEMU. Net-agent lab chặn receipt `applied` của candidate tại ranh giới gọi IPC sau khi backend xác minh cấu hình đã ghi. Lần boot mới dựng lại namespace, daemon và IPC. Trước khi fixture cấp địa chỉ hay default route trên WAN, net-agent dùng `IpsecTransaction::close` để cài và đọc lại guard OUTPUT/FORWARD cho protected CIDR đã khai báo trong fixture.

Fixture chỉ dùng route tạm để kiểm guard đầu boot. Giai đoạn này là deny-only với IP forwarding tắt, cả probe từ gateway và LAN đều bị chặn. Sau khi gỡ route và địa chỉ kiểm thử, Manager phục hồi file mạng từ generation confirmed và phát delivery mới. Net-agent xác minh route, connection và CHILD/XFRM trước receipt `applied`. Kết quả CP2 trên QEMU x86_64 ghi nhận 0 protected plaintext và 0 gói rơi tại bộ bắt trong cả ba PCAP. Cấu hình production cần cơ chế boot guard lấy phạm vi bảo vệ từ dữ liệu tin cậy và dựng guard trước uplink. [Quy trình và kết quả reboot](vp02-ipsec-integration-plan.md#13-checkpoint-reboot-khi-apply-chưa-ack).

## VP02 từ chối chứng thư IKE trong lab

Charon xác thực chứng thư hub theo CA và danh tính đã nạp cho connection. Backend IPsec Linux lab dùng cùng quy tắc readback cho WAN tĩnh và DHCP khi bật IPsec. Sau `initiate`, nó chờ tối đa một giây trong giới hạn của apply, kiểm connection, peer, selector, CHILD SA, tuyến và metadata XFRM. Readback ngay trước receipt cũng yêu cầu đầy đủ bằng chứng đó. Quyền VPN chỉ mở sau khi Manager ACK receipt và backend kiểm lại trạng thái.

Khi hết ngân sách chờ CHILD mà vẫn chưa có bằng chứng, backend giữ guard chặn đích protected và trả lỗi apply. Net-agent gửi receipt thất bại nếu phiên IPC và deadline apply vẫn hợp lệ. Điều này bao gồm cả hub offline. Lý do chi tiết về chứng thư nằm trong log charon. Fixture `auth` kiểm sai CA, hết hạn và hub offline trên các guest riêng, rồi thử apply mới trên cùng revision sau khi lab supervisor khởi động lại charon và đưa hub về chứng thư hợp lệ. [Checkpoint xác thực IKE](vp02-ipsec-integration-plan.md#14-checkpoint-xác-thực-chứng-thư-ike).

Fixture `auth` bật trace trong executable lab. Trace ghi thứ tự receipt, thời gian monotonic tính từ lúc net-agent khởi động, thời lượng RPC, mã lỗi codec hoặc Manager, và trạng thái delivery tại thời điểm fence. Runner dùng bốn vCPU cho ca `auth`, chép base image vào thư mục tạm trên filesystem Linux và đối chiếu SHA-256 của bản chép với manifest đã xác minh chữ ký trước khi tạo overlay. Các ngưỡng timeout và điều kiện receipt giữ theo hợp đồng hiện hành.

QEMU x86_64 đã xác nhận receipt thất bại và guard trong cả ba ca. Sau khi nạp chứng thư hợp lệ, cả ba ca có ESP hai chiều và confirm revision 1. Lượt ca hết hạn có một lần fence trước delivery, sau đó net-agent đăng ký lại và hoàn thành luồng. [Evidence và kết quả xác thực](vp02-ipsec-integration-plan.md#receipt-sau-xác-thực-trong-backend-ipsec-linux-lab).

## VP02 bảo trì firewall và xử lý lỗi trước receipt

Executor ghi nhận riêng năm trạng thái firewall gồm chưa xác minh, guard thuần, policy LAN/WAN với VPN đóng, VPN mở và policy chỉ còn LAN cùng DHCP bootstrap. Gia hạn VPN cần trạng thái VPN mở đã xác minh và proof mới cho cùng CHILD/XFRM. Nếu thay ruleset hoặc kích hoạt chưa được xác minh, executor thu hồi mark rồi dựng lại policy phù hợp. Thao tác đóng có thể để lại ruleset cũ trong kernel. Lần bảo trì sau chỉ gia hạn khi đã xác minh đúng model hiện hành.

Guard tính hợp CIDR từ phạm vi bảo vệ đã xác minh và candidate, bỏ mục trùng hoặc đã được CIDR rộng hơn bao phủ trước khi kiểm trần 32. Bản mới được ghi nhận sau khi đọc lại guard. Nếu restart nhận lại đúng guard đã đóng, phạm vi đã nhận được giữ trong bookkeeping ngay cả khi lần stage tiếp theo thất bại. Guard cũ khác hình dạng vẫn yêu cầu supervisor lab xử lý trước khi tiếp quản. File `network.json`, version schema và IPC giữ nguyên.

Trong maintenance của WAN DHCP, executor kiểm lại binding và lease qua netlink trước khi đợi VICI/XFRM. Thiếu proof VPN sẽ đóng VPN. WAN và LAN vẫn có thể hoạt động theo ACL khi binding còn khớp và lease còn hạn. Lease hết hoặc mất binding WAN vẫn đi qua thu hồi WAN trước cleanup. Mark WAN/VPN chỉ được cấp với TTL nằm trong hạn lease đã xác minh.

Readback local trước receipt v2 dùng tối đa 750 ms, cắt theo deadline apply và lease của phiên. RPC tiếp tục dùng 300 ms. Khi readback thất bại trước lần gửi `applied` đầu, executor contain và hoàn tác trong khi coordinator tiếp tục poll. Coordinator gửi receipt `failed` với cùng delivery và sequence dự kiến nếu phiên và deadline vẫn hợp lệ. Với lần gửi `applied` có kết quả chưa rõ, retry vẫn dùng đúng body khi proof còn hợp lệ. Mất proof, mất phiên hoặc hết deadline ở trường hợp đó dẫn tới fence. [Kế hoạch và phạm vi hồi quy](vp02-ipsec-integration-plan.md#15-rà-soát-trước-xuất-bản-ngày-27112026).

Ca QEMU `dhcp` bật trace IPC trong executable lab và dùng cùng cấu hình bốn vCPU, base image trên filesystem Linux như `auth`. Sau khi kiểm reapply cùng revision và nhận ACK Manager, fixture mô phỏng thiếu snapshot VICI, lỗi sau khi thay ruleset VPN và lỗi sau khi gate VPN đã kích hoạt. Khi thiếu proof, phép kiểm yêu cầu bỏ rules VPN, giữ địa chỉ, default route, DNS và traffic WAN/LAN được phép, chặn probe protected từ gateway lẫn LAN và giữ nguyên SPI kernel. Fixture mở lại proof để kiểm tunnel phục hồi, rồi dừng client để kiểm mất lease. Các điểm mô phỏng chỉ hoạt động trong lab có callback tương ứng.

Đợt A đạt 38/38 bài Debug tập trung, 9/9 bài TSan participant và 8/8 ca QEMU DHCP. Evidence, lệnh build và giới hạn của từng lượt nằm ở checkpoint. [Kết quả đợt A](vp02-ipsec-integration-plan.md#triển-khai-đợt-a-đã-duyệt).

## VP02 hạn cấp quyền và tiếp quản guard sau restart

Khi cấp mark nft, executor lấy phần còn lại của quyền provisional và lease DHCP, rồi chọn TTL tối đa 2 giây. Deadline ghi được rút ngắn theo thời gian còn lại sau khi trừ TTL và 200 ms dự phòng. Ví dụ với 1,45 giây còn lại, TTL 1 giây chỉ đi cùng cửa sổ ghi 250 ms. Nếu ACK quá muộn, hết hạn hoặc thiếu xác minh, executor thử flush mark. Guard protected của ruleset vẫn giữ. Readback nft 1.0.9 kiểm timeout chính xác và dùng cận trên từ `expires` làm tròn lên một giây để đối chiếu mốc cấp quyền. Cận này có thể từ chối khi cửa sổ còn quá sát. Hạn receipt cục bộ lấy theo thời điểm sớm nhất mark có thể hết hạn.

Net-agent mới đọc tập CIDR từ guard thuần đã đóng, dựng lại model đối chiếu cả hai bảng, marker, gate rỗng và forwarding tắt. Sau khi xác minh, nó tính hợp với CIDR của revision mới và giữ chặn trong lúc chuyển giao. Snapshot còn policy cấp quyền hoặc khác model bị từ chối. File cấu hình và IPC wire giữ nguyên.

Proof receipt v2 mang cửa sổ hiệu lực riêng của firewall cho cả WAN tĩnh và DHCP. Coordinator kiểm stamp và hạn theo `CLOCK_BOOTTIME` ngay trước gửi. Ruleset không có mark dùng cửa sổ của apply và phiên hiện hành. Những trường hợp proof hết hạn hoặc thay đổi vẫn dùng đường contain, retry hoặc fence hiện có.

Fixture recovery có ca tách thời điểm Manager nhận receipt và net-agent nhận ACK. Manager lab có thể lưu `confirm` trong khoảng đó nếu có grant, còn gate VPN mở sau ACK. Ca này ghi nhận hành vi hiện tại để thiết kế riêng điều kiện confirm production. [Kế hoạch và giới hạn](vp02-ipsec-integration-plan.md#16-rà-soát-lần-hai-ngày-27112026).

Kết quả lab xác minh agent mới nhận guard cũ và apply revision mở rộng, hai ca thời hạn mark đạt trên WSL và QEMU, và cửa sổ confirm trước ACK tồn tại. QEMU ghi 0 protected plaintext trong cả năm PCAP. [Checkpoint R9–R13](vp02-ipsec-integration-plan.md#triển-khai-r9r12-và-phép-kiểm-r13).

## VP02 xác minh route, binding và rollback LAN

Backend Linux lab xác minh route protected trên snapshot kernel mới sau readback VICI/XFRM. Model lab dùng ba rule IPv4 mặc định của kernel. Với model đó, OUTPUT và FORWARD cùng tra bảng local/main. Backend kiểm mỗi route protected đúng một lần trên interface XFRM thuộc owner, chặn bằng chứng khi có route local chồng lấn hoặc route main cùng prefix hay cụ thể hơn tranh quyền chọn. Lookup tới IKE peer kiểm underlay WAN. Backend đọc lại route và RPDB sau lookup để từ chối drift còn tồn tại trong cửa sổ xác minh. Bằng chứng này kiểm chọn đường ở tầng routing, độc lập với việc CHILD SA đã sẵn sàng truyền gói. Policy routing tùy chỉnh bị từ chối trong lab. Vòng bảo trì kiểm lại route sau khi apply.

Trong fixture VP02, `charon.install_routes = no` giao quyền ghi route cho net-agent và `charon.routing_table = 0` ngăn daemon tạo rule cho bảng route riêng khi khởi động. Cấu hình lab tự dựng cần dùng cả hai thiết lập. [Khởi tạo rule trong strongSwan 5.9.13](https://github.com/strongswan/strongswan/blob/5.9.13/src/libcharon/plugins/kernel_netlink/kernel_netlink_net.c#L3021) · [Rule IPv4 mặc định Linux 6.8](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_rules.c#L371).

Policy đã cài được gắn với identity cổng và địa chỉ đã đọc từ kernel. Với WAN tĩnh cần đồng thời khớp địa chỉ và default gateway nếu khai báo. WAN DHCP tiếp tục dùng bằng chứng lease. Nếu mất xác minh binding, agent thu hồi gate phụ thuộc WAN và đánh giá lại ACL riêng từng LAN dựa trên identity và địa chỉ hiện hành. Giữ DHCP bootstrap trên WAN đã nhận diện khi cần phục vụ lease. Khi binding còn hợp lệ nhưng route VPN hoặc VICI/XFRM mất proof, LAN/WAN thông thường vẫn giữ ACL và gate VPN đóng. Guard protected giữ hợp CIDR kể cả khi rút quyền WAN hoặc LAN.

Rollback v2 đi theo thứ tự xác minh guard đóng, hoàn tác và xác minh journal cổng, rồi xét khôi phục các rule **INPUT quản trị LAN** từ bản policy mà agent này đã nhận ACK `applied` trước đó. Baseline nằm trong RAM và dùng đúng identity, địa chỉ, ACL đã ghi nhận. Việc xác minh `confirmed` trên file vẫn thuộc Manager. Agent giữ guard và ghi `rollback_lan_unverified` khi thiếu baseline hoặc binding LAN hợp lệ. Khi LAN phục hồi được, executor xác minh lại và gia hạn riêng gate quản trị LAN. WAN, VPN, forwarding và DHCP bootstrap của candidate vẫn đóng trong trạng thái rollback. Phục hồi cả cấu hình mạng dùng apply/recovery hiện có. Schema config, định dạng file và wire IPC v1/v2 giữ nguyên.

## VP02 phục hồi VICI, crash và hạn receipt

VICI lab phân biệt epoch socket và epoch daemon. Adapter giữ `pidfd` của peer đã xác minh root, PID và namespace khi socket mất. Thay tiến trình chỉ được chấp nhận khi `pidfd` cũ báo đã thoát. Lab cần kernel hỗ trợ `pidfd_open`. Sau khi socket mở lại vào đúng daemon còn sống, chỉ revision đã commit được tiếp tục sau khi đọc lại và xác minh connection, CHILD, metadata XFRM, route, binding và firewall. Daemon mới cần một lần apply có delivery mới để nạp lại cấu hình.

Lệnh `initiate` dùng thời gian chờ phía `charon` 250 ms. Backend nhận diện kết quả `FAILED` đầy đủ của strongSwan 5.9.13 cho đúng CHILD. Lần apply sau vẫn phải xác minh VICI và XFRM đã sạch. Phản hồi theo nhánh hết thời gian chờ hoặc mất reply giữ dấu attempt bất định. Nếu thiếu IKE ID để dọn trên cùng daemon, agent giữ guard và ghi `uncertain_initiate_needs_supervisor`. Supervisor có thể kết thúc daemon cũ rồi mở daemon mới trong cùng namespace trước apply. [Kết quả điều khiển IKE của strongSwan 5.9.13](https://github.com/strongswan/strongswan/blob/5.9.13/src/libcharon/plugins/vici/vici_control.c#L198).

Phục hồi crash lab do supervisor sở hữu namespace thực hiện. Fixture đặt net-agent và helper nft vào process group riêng. Supervisor kiểm group đã dừng trước khi gọi chế độ `contain-crashed-owner`. Tool xác minh marker của hai bảng nft và cùng tập CIDR guard trong OUTPUT/FORWARD. Nó thay cả hai bảng trong một transaction bằng guard đóng, kiểm gate rỗng và tắt forwarding. Sau khi `charon` cũ dừng và inventory SA/policy sạch, supervisor chỉ xóa interface, địa chỉ và route đã đối chiếu với topology lab. Guard giữ nguyên trong suốt quá trình. Agent mới nhận guard đóng và áp bằng delivery mới. Khi retry hoặc bàn giao với cùng mẫu guard, agent xác minh lại ruleset và gate đóng rồi dùng tiếp mẫu đó. Quy trình này áp dụng cho namespace lab với supervisor duy nhất và topology đã biết. Quyền sở hữu trên board và bàn giao tự động sau reboot là phạm vi riêng.

Với receipt `applied` v2, coordinator dùng cutoff tuyệt đối từ proof firewall để chặn cả deadline của RPC, cùng hạn apply, phiên và ngân sách RPC. Quy đổi lấy mẫu steady trước `CLOCK_BOOTTIME` để khoảng trễ lấy mẫu chỉ rút ngắn hạn. Nếu proof đã hết hạn, lần chưa gửi đi theo nhánh contain rồi `failed`. Khi kết quả lần gửi trước còn bất định, agent fence và hoàn tác theo journal. Receipt body và wire giữ nguyên.
