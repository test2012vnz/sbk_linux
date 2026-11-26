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

Log, JUnit, checksum công cụ và source tại `build/evidence/nt02-n3/`. Truy vấn kiểm health DNS nằm trong fixture. QEMU, board thật, production IPsec và phục hồi sau khi net-agent bị kill hoặc mất nguồn chưa được kiểm. Thay đổi hiện ở worktree. [Kết quả R1–R6 và O1–O2 sau CP2](nt02-post-cp2-review.md#kết-quả-triển-khai-và-kiểm-thử) ghi hồi quy và số đo bổ sung.
