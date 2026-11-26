# NT03 — Kế hoạch firewall, forwarding và NAT theo zone

Ngày 26/11/2026. Người dùng đã duyệt F0–F3 và NT03 đã đạt CP2 WSL trong phạm vi Linux lab. Kết quả từng bước ở mục 7–9. Baseline NT02 tại `552c6a3` đã đạt bốn job Native Linux. [Checkpoint NT02](../../SESSION.md) · [Technical net-agent](net-agent-lab.md) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#43-định-tuyến-và-firewall).

## 1. Mục tiêu và phạm vi

- Net-agent áp policy IPv4 trong Linux namespace dành riêng cho lab. Zone WAN/LAN lấy từ revision mạng của Manager và ID cổng trong `hardware.json`. Profile mẫu có một WAN và một LAN. Nhiều LAN, cổng disabled hoặc không có WAN được xử lý theo danh sách thực tế.
- Mặc định chỉ cho phép luồng đã khai báo. LAN ra WAN và masquerade là tùy chọn riêng của từng luồng. Mỗi luồng xác định cặp ID LAN/WAN, phạm vi nguồn và đích IPv4, giao thức và cổng đích. Việc bật forwarding không tự cấp Internet cho LAN.
- Đích được đánh dấu bắt buộc qua VPN bị chặn trong lab ở cả traffic sinh từ gateway và traffic chuyển tiếp. Dùng packet capture để kiểm chứng guard. VPN mới được phép đi qua đường XFRM sau khi có thiết kế và checkpoint IPsec riêng.
- Checkpoint này dùng IPv4, một uplink Ethernet và veth. Tích hợp firewall vào image production, Wi-Fi/4G, nhiều uplink, VPN thật, port forwarding từ WAN, UI, GPIO reset, QEMU và board thật có phạm vi riêng. Phạm vi NT03 dưới đây chỉ khép vòng từ compile policy đến readback, rollback và kiểm lưu lượng lab.

## 2. Cấu hình và tương thích OTA

`network.json` v1 hiện lưu Ethernet, role và IPv4. Projection IPC `manager.network.v1` hiện truyền danh sách cổng. ConfigOwner cũng kiểm metadata version khi lưu và mở lại bundle. Việc chỉ thêm trường firewall vào v1 sẽ làm thay đổi nội dung và cách đọc của revision cũ. [Contract ConfigOwner](../architecture/config-owner-contract.md) · [Technical Manager config IPC](manager-config-ipc.md).

| Đầu vào | Phương án NT03 lab |
| --- | --- |
| `hardware.json` | Nguồn ID và binding. Resolve và xác minh lại identity trước khi áp policy. |
| `network.json` v1 | Giữ nguyên file, schema, revision và owner Manager. Role và IPv4 đến net-agent qua projection hiện hành. |
| Fixture policy JSON v1 | Chỉ target lab nạp một lần khi khởi động. Trường đề xuất gồm `schema_version`, allowlist dịch vụ nội bộ, allowlist forwarding, cờ masquerade theo luồng và danh sách CIDR bắt buộc qua VPN. Nuôi cùng test fixture, không phải cấu hình công trình thứ hai. |

Nếu chế độ NT03 được bật, file policy thiếu, schema lạ, kiểu sai, key trùng, CIDR chưa chuẩn, port ID không đúng zone hoặc allowlist direct giao CIDR protected đều làm preflight thất bại. Bản mẫu mặc định có các allowlist rỗng. CIDR LAN phải thuộc prefix đã bind. Profile có LAN DHCP ngoài capability hiện hành sẽ bị từ chối khi yêu cầu chính sách dựa trên subnet đó. Kiểm lại các ràng buộc với IPv4/route WAN đã xác minh, đặc biệt khi WAN nhận DHCP. Ngân sách đề xuất để đo ở F0 gồm file 16 KiB, tối đa 32 mục dịch vụ, 32 mục forwarding, 16 CIDR protected, batch 64 KiB và readback 256 KiB. Vượt trần trả lỗi, không cắt ngầm policy. Policy của một phiên lab được cố định từ lúc khởi động, nên mỗi kết quả áp dụng truy vết được cả revision Manager và digest fixture.

Khi chuyển sang công trình, đề xuất lưu phần firewall trong `network.json` v2 do Manager sở hữu, đưa vào projection mạng version mới và giữ wire envelope hiện hành nếu tương thích. Kế hoạch production cần chốt reader floor, gate kích hoạt v2, reset defaults và đường đọc v1/v2. Dữ liệu v1 được giữ nguyên khi chưa opt-in, với forwarding/NAT mặc định tắt ở thiết kế mới. Consumer cũ phải từ chối policy version không hỗ trợ. Chỉ bật v2 khi build rollback cũng đọc được cấu hình đang active hoặc có bản v1 tương ứng đã được kiểm với cơ chế OTA. Không tự hạ v2 bằng cách bỏ rule firewall. Phần migration và phát hành schema sẽ được trình riêng.

## 3. Ma trận lưu lượng lab

| Luồng | Hành vi dự kiến |
| --- | --- |
| WAN → dịch vụ gateway | Chặn kết nối mới. Cho DHCPv4 reply đúng WAN ở mode DHCP và lưu lượng trả về phù hợp với luồng local đã được cho phép. |
| LAN → dịch vụ gateway | Cho phép đúng ID cổng, CIDR nguồn, giao thức và cổng đích trong allowlist. Lab dùng socket thử. |
| Gateway → peer LAN/WAN | Loopback hoạt động. Trên zone quản lý, khai báo rõ luồng DHCP, DNS và endpoint thử cần thiết. Chặn đích protected trên mọi egress vật lý được quản lý trước khi xét allow và state. |
| LAN → WAN | Mặc định chặn. Cho luồng IPv4 đúng cặp cổng, CIDR, TCP/UDP và cổng đích đã khai báo khi WAN và route sẵn sàng. NAT chỉ khi luồng đó yêu cầu. |
| WAN → LAN | Chỉ cho chiều trả về đúng cặp zone và đúng state của luồng được phép. Chặn kết nối mới. |
| LAN → LAN, cổng disabled hoặc binding lạ | Chặn forwarding. Chặn traffic mới đến gateway từ cổng disabled hay binding lạ. |
| IPv6 trên cổng lab | Chặn INPUT/OUTPUT/FORWARD IPv6 ngoài loopback và kiểm điều kiện IPv6 của từng link theo lab hiện hành. IPv6 sản phẩm cần policy riêng trước khi bật. |

Guard đích protected, sai zone và state invalid chạy trước accept theo trạng thái. Luồng đã mở dưới policy cũ phải mất quyền khi kết quả apply mới thu hồi rule. F0 kiểm cách ràng buộc state với cặp zone, điều kiện hiện hành và generation của policy, ví dụ bằng vùng mark dành riêng trong namespace. Không dùng một `established,related` chung cho mọi cổng. Không flush conntrack toàn namespace khi đổi policy. DHCP bootstrap không phụ thuộc WAN đã có địa chỉ. Fixture phải kiểm ARP, DHCP renew và lỗi ICMP cần thiết cho luồng cho phép.

## 4. Backend và thứ tự áp dụng

- Dùng nftables lab qua binary từ fixture đã kiểm version. Chọn giao diện `nft` theo batch và JSON readback cho F0, với argv cố định, không qua shell. Chỉ sinh rule từ kiểu dữ liệu đã validate. Giới hạn stdin/stdout/stderr, deadline, cancel, kill và reap. Đối chiếu namespace, quyền, alias và identity theo NT02 trước khi ghi. [Tài liệu `nft(8)` của Netfilter](https://netfilter.org/projects/nftables/manpage.html).
- Net-agent quản lý tên bảng filter `inet` và NAT `ip` riêng trong DUT. Thay cả policy đã xác minh trong một batch nftables. Rule, set, hook, priority và policy được đối chiếu bằng JSON có giới hạn, bỏ qua counter và handle biến động. Không ghi/xóa bảng khác, không flush ruleset. Nếu thấy bảng cùng tên không xác minh được ownership hoặc hook ngoài dự kiến có thể làm sai ma trận, dừng apply và báo conflict.
- Kiểm `net.ipv4.ip_forward` trong namespace trước khi bật. Sysctl này có tác dụng phụ lên cấu hình IPv4 Linux. F0 sẽ đo các giá trị bị ảnh hưởng trên kernel lab. Khởi động với forwarding tắt. Chỉ bật sau khi guard đã cài và xác minh, rồi mở các luồng đã duyệt. Khi ngừng hoặc phục hồi lỗi, đóng đường chuyển tiếp trước khi tháo policy và kiểm sysctl về baseline. [Tài liệu IP sysctl của Linux](https://www.kernel.org/doc/html/latest/networking/ip-sysctl.html#ip-forward-boolean).
- Dùng cùng executor hiện có cho firewall, link/address/route, lease và resolver. Preflight lấy baseline của tất cả thành phần và chuẩn bị undo trước lần ghi. Đưa guard về trạng thái chặn trong lúc đổi topology hoặc WAN. Sau khi xác minh port, address, route và lease, nạp policy, xác minh lại kernel rồi mới gửi `applied` cho đúng revision. Giữ undo đến ACK cuối. Chuẩn bị riêng bước firewall toàn topology thay vì ánh xạ nó vào một `PortIntent`.
- Nếu ghi, readback, deadline hoặc ACK bị lỗi, khóa forwarding trước, hoàn tác IPv4/route/DNS khi baseline còn hợp lệ, rồi phục hồi policy trước đó nếu xác minh được. Nếu không thể xác minh lại, giữ trạng thái chặn, báo lỗi qua đường apply/rollback hiện hành. Trạng thái lab chỉ ghi lý do hữu hạn và digest phù hợp, không xuất toàn bộ rule hay dữ liệu nhạy cảm qua IPC.
- Khi mất lease, đổi địa chỉ/route hoặc thay link, đóng forwarding và NAT trước khi dọn WAN. F0 cần kiểm chứng guard hết hạn trong kernel khi tiến trình chết hoặc không thể làm mới trạng thái. Trong lúc chờ ACK cuối, mọi policy candidate chỉ được mở luồng trong deadline của apply. Với WAN DHCP, kể cả sau ACK, guard phải hết hạn không muộn hơn lease. Sau restart, chỉ mở lại luồng khi xác minh được ownership, revision, binding và WAN hiện tại. Nếu thiếu capability để giữ các deadline này, khóa nhánh tương ứng và trình thiết kế bổ sung trước khi mở.
- Khi có IPsec thật, chỉ mở protected flow qua XFRM đã xác minh. Không NAT protected traffic. Gate plaintext ở OUTPUT và FORWARD vẫn áp dụng khi peer, route hoặc SA mất. Kiểm thứ tự hook, exemption NAT và packet capture trong milestone VPN. [Forwarding và NAT của strongSwan](https://docs.strongswan.org/docs/latest/howtos/forwarding.html) · [XFRM interface và routing của strongSwan](https://docs.strongswan.org/docs/latest/features/routeBasedVpn.html).

## 5. Các bước đề xuất để duyệt

| Bước | Công việc và file/component dự kiến | Điều kiện hoàn thành |
| --- | --- | --- |
| **F0 — Xác minh kernel lab** | Spike tách biệt trong `build/` và báo cáo ở kế hoạch này. Probe `nft` batch/check/JSON, `inet` filter, `ip` NAT, sysctl, state cũ sau khi thu hồi rule, timeout guard DHCP và packet capture. Ghi phiên bản, quyền, thời gian, kích thước và kernel features. | Batch lỗi không để nửa policy. Readback so được semantic. Đo được giới hạn thời gian thực tế và hành vi khi mất process. Snapshot ở ngoài namespace nguyên trạng. |
| **F1 — Policy thuần và fixture JSON** | `apps/net-agent/firewall_policy.*`, `apps/net-agent/CMakeLists.txt`, `tests/unit/net_agent/`, `tests/fixtures/config/net-agent/`, `tests/CMakeLists.txt`. Parse typed policy, ghép port ID và compile rule có thứ tự xác định từ topology hiệu lực. Tách triển khai phần đọc/kernel sang F2. | CP1 kiểm deny mặc định, allowlist, nhiều LAN, không WAN, cổng disabled, protected conflict, dữ liệu sai và giới hạn. Cùng input sinh cùng policy, kể cả khi thứ tự port trong file khác. |
| **F2 — Backend nftables và apply/restore** | `apps/net-agent/nftables_lab.*`, `apps/net-agent/linux_network_backend.cpp`, `apps/net-agent/include/sbk_edge/net_agent/linux_network_backend.hpp`, `network_apply` và contract nội bộ. Target lab nối adapter với sysctl trong namespace và dùng executor NT02. `tests/unit/net_agent/net_agent_lab.cpp` bổ sung tùy chọn fixture. | CP1 backend kiểm preflight, per-stage fault, timeout, readback và rollback. Cùng revision/digest đã xác minh không ghi thừa khi state còn khớp. NT02 không có tùy chọn firewall vẫn chạy theo hành vi trước đây. |
| **F3 — Kiểm tích hợp và chốt lab** | `tests/integration/net_agent_firewall_netns_test.py`, fixture WAN/LAN và đăng ký test. Cập nhật `docs/development/net-agent-lab.md`, `apps/net-agent/README.md`, kế hoạch này và `SESSION.md`. | CP2 có bằng chứng Manager → net-agent → nftables → packet capture, phân biệt lỗi, skip và trường hợp quyền thấp. Bản hoàn tất ghi command, phiên bản, digest, revision và giới hạn đã kiểm. |

Thư viện/app dùng dependency C++ hiện có. `nft` và công cụ capture chỉ là điều kiện môi trường cho spike và fixture, ghi rõ phiên bản khi chạy. Build/testing-off giữ target lab ngoài gói production. Thay đổi schema runtime, IPC, dependency lock hoặc workflow cần kế hoạch riêng nếu spike phát hiện phụ thuộc bắt buộc.

## 6. Checkpoint và nghiệm thu

- **CP0** dùng incremental build cùng regression trực tiếp. `cmake --build --preset linux-debug --target sbk-edge-net-agent-tests` và `ctest --preset linux-debug -N -L net_agent` là điểm bắt đầu hiện có. Sau discovery, chọn các ca thay đổi bằng filter có `--no-tests=error`.
- **CP1** gom test component cuối F1 và F2. Dùng test runner hiện có để kiểm rejection và packet behavior trên fixture. Các bài đặc quyền ghi skip riêng ở runner thiếu capability. Lượt đủ quyền tại checkpoint là điều kiện hoàn thành.
- **CP2** chỉ chạy một lượt Debug đầy đủ khi chốt tích hợp, Release build/smoke và sanitizer có mục tiêu. ASan/UBSan kiểm parser và lifetime của helper, TSan kiểm đường stop/fence/executor nếu bị thay đổi. Dùng lại CP0/CP1 theo fingerprint. Chưa mở CP3 ở mốc thiết kế. [Quy tắc checkpoint](testing-checkpoints.md).
- **Ma trận packet** dùng ba namespace gateway/LAN/WAN, địa chỉ lab, upstream thử và không bridge sang LAN thật. Quan sát cả hai phía khi kiểm source NAT, allow/deny, traffic protected, IPv6, traffic đã established sau revoke và rollback/restart. Kiểm capture bằng cả luồng cho phép làm đối chứng, không chỉ dựa trên counter hay timeout của client. Phải có ca static và DHCP renew/loss. Nhánh bị chặn ở F0 là hạng mục còn mở tại CP2.
- **Ma trận lỗi** gồm batch lỗi, backend timeout, process bị dừng giữa hai bước, mất lease trước/sau receipt, Manager mất phiên, bảng cùng tên, readback lệch và binding bị thay. Bên ngoài DUT không thay đổi link, route, resolver, sysctl hay firewall. Điều kiện production được kiểm riêng trên QEMU và board thật.

## 7. Checkpoint F0–F1 trên WSL

### F0 — Xác minh cơ chế kernel

Lượt cuối dùng kernel WSL2 `6.18.33.2-microsoft-standard-WSL2`, `nft` 1.0.9 và tcpdump 4.99.4. Gói Ubuntu và thư viện được xác minh theo SHA-256 của APT rồi giải nén vào `build/`. Probe tạo ba network namespace ẩn danh dành cho gateway, LAN và WAN. Các lần sửa rule và sysctl chỉ diễn ra trong namespace gateway, còn packet capture chạy ở peer WAN. Snapshot supervisor gồm link, address, route IPv4/IPv6, ruleset, `ip_forward` và resolver khớp trước/sau.

| Kiểm tra | Quan sát ở lượt cuối |
| --- | --- |
| `nft -c`, apply và JSON | Dry-run để bảng rỗng. Apply cài hai bảng filter/NAT. JSON xác nhận family, hook, chain policy và số rule. Batch có lệnh tạo bảng trùng tên giữ nguyên snapshot và không tạo bảng đầu tiên. Batch mẫu 808 B, readback 3.264 B, ba bước 460 ms. |
| NAT và đích protected | PCAP ở WAN có đúng ba cặp UDP request/reply đã NAT sang IPv4 WAN. Route đến CIDR protected có thật, nhưng capture không có gói protected từ gateway hoặc LAN. |
| Revoke và timeout | Gỡ phần tử của set làm luồng UDP đang mở bị chặn. Với phần tử timeout 1.500 ms, luồng qua được trước kỳ hạn và bị chặn ở lần gửi sau kỳ hạn dù `ip_forward` vẫn bằng 1 và writer đã thoát. Cả hai lần đều dùng lại socket đã có flow. |
| Ngân sách batch và readback | Mẫu 220 rule trong chain không gắn hook chiếm 25.785 B đầu vào và 157.897 B JSON. Một lần apply mất 156 ms và readback mất 164 ms. Giữ trần 64/256 KiB làm mục tiêu để F2 đo lại với ruleset thật. |
| `ip_forward` | Bật forwarding làm đổi `conf/all/accept_redirects` và `forwarding` ở `all`, `default`, `lan0`, `wan0`. Tắt forwarding phục hồi các giá trị đã chụp ở baseline này. F2 phải đối chiếu snapshot trên topology thực tế trước khi báo rollback thành công. |

Kết quả timeout là kiểm chứng cơ chế nftables với UDP. Kiểm lease DHCP thật, boot-time/suspend, TCP established khi đổi generation, đánh dấu rule theo cặp zone, độ trễ ở tải cao và ranh giới Manager receipt thuộc F2–F3. F2 cần tính margin cho thời gian batch từ deadline đã xác minh, giữ generation mới khi đổi quyền và đo readback riêng trong cửa sổ receipt. Log, source probe, policy đọc lại và PCAP nằm trong `build/evidence/nt03-f0/`. Chạy lại từ root repo bằng `bash build/evidence/nt03-f0/run.sh` trong Ubuntu WSL với các gói fixture và quyền tạo namespace.

### F1 — Bộ đọc và compiler policy

Đã triển khai parser và compiler nội bộ của target Linux lab, hai fixture JSON và 11 regression mới. Compiler nhận binding và IPv4 hiệu lực do bên gọi xác minh, rồi trả danh sách rule có kiểu, đã sắp xếp cùng các đích protected và interface DHCP. Chi tiết field, lỗi và lệnh kiểm ở [technical của net-agent](net-agent-lab.md#nt03-f1-policy-firewall-v1-cho-lab).

Debug CP1 đạt **28/28 trong 8,31 giây**, gồm 27 ca C++ và `net-agent-process`. Hai bài namespace của NT02 ở ngoài lượt chọn lọc này. CP1 lưu log, JUnit, toolchain và fingerprint tại `build/evidence/nt03-f1/`. F0 kiểm cơ chế trực tiếp trong kernel. F1 kiểm dữ liệu đầu vào và kết quả compile. F2 mới nối hai phần vào vòng apply/rollback của net-agent.

## 8. Checkpoint F2 trên WSL

Net-agent lab đã nối policy NFT vào executor và journal dùng cho cổng mạng. Mỗi lần đổi topology, backend cài guard chặn trước, áp cổng, kiểm kernel, mở các luồng đã cấu hình và kiểm lại trước receipt. Sau fence hoặc lỗi, baseline chỉ được mở lại khi network và policy đều đã xác minh. [Technical F2](net-agent-lab.md#nt03-f2-nftables-lab-và-hoàn-tác).

| Nhóm | Kết quả bản cuối |
| --- | --- |
| Debug `net_agent` | **29/29 trong 16,30 giây** gồm C++, process smoke và bài namespace static NT02. |
| nftables thật trong namespace | **11/11 trong 21,70 giây**. Có apply/reapply, lỗi sau guard và sau install, phục hồi revision trước bằng mark mới, fence Manager, foreign hook, helper timeout, process crash, readback drift, sysctl drift và policy đủ số mục tối đa. |
| DHCP với firewall bật | **3/3 trong 9,51 giây**. Có cấp lease và DNS sau restart sạch, renew rút ngắn lifetime trong kernel và mất client rồi apply lại. |

Mẫu 32 mục local, 32 mục forwarding và 16 CIDR protected cho readback **251.982 byte** và 64 mark có timeout trên fixture hai cổng. Trần 256 KiB vẫn có hiệu lực. Kích thước có thể tăng theo topology và tên interface. Khi vượt trần, backend dừng apply và chạy đường hoàn tác. Các ca có đặc quyền chạy trong namespace riêng. Snapshot link, address, route, nftables, forwarding và resolver của supervisor trong nhóm nftables giữ nguyên.

Evidence bản cuối ở `build/evidence/nt03-f2/`, gồm lệnh build/test, JUnit, log, readback và checksum. Mốc F3 mới đăng ký fixture tích hợp packet, kiểm allow/deny, NAT, IPv6, TCP đang mở sau revoke và capture protected trên cả LAN lẫn WAN. F3 dùng CP2 ở bản chốt tích hợp.

## 9. Checkpoint F3 trên WSL

`net-agent-firewall-netns` đã đăng ký trong CTest. Fixture dùng Manager IPC thật với file cấu hình mạng v1 và policy lab SHA-256 `a6b4c3236f938a59a20137a60490926c5656be5d1e659ab3165fe7d482785dbe`. Mỗi kịch bản chạy DUT, LAN và WAN trong namespace mới, đối chiếu trạng thái supervisor sau lượt. [Luồng, fixture và lệnh kiểm](net-agent-lab.md#nt03-f3-ma-trận-packet-lanwan).

| Nhóm | Kết quả bản cuối | Thời gian CTest | Packet F3 |
| --- | ---: | ---: | ---: |
| Debug đầy đủ | 677/677 | 296,00 s | 3/3, 20,68 s |
| Release chọn lọc | 13/13 | 24,27 s | 3/3, 19,98 s |
| ASan/UBSan chọn lọc | 13/13 | 51,03 s | 3/3, 29,98 s |
| TSan chọn lọc | 8/8 | 32,49 s | 3/3, 22,64 s |
| Quyền thấp, UID/GID 65534 | Skip 77 đúng kỳ vọng | | |

Debug chạy một lượt đầy đủ. Release và các sanitizer build lại target được chọn trong cache `g034-release`, `g034-asan`, `g034-tsan`; giữ cấu hình Release, ASan/UBSan và Clang 19 TSan tương ứng. Lượt Release cold dừng ở bước build dependency và không phát sinh kết quả test. Lệnh, logs, JUnit, checksum và 20 PCAP LAN/WAN của lượt Debug cuối nằm trong `build/evidence/nt03-f3/`.

NT03 hoàn thành checkpoint Linux native/lab. QEMU, board/HIL, suspend và tunnel IPsec thật có điều kiện nghiệm thu riêng. Source của F0–F3 và kết quả CP2 nằm trong worktree trên baseline đã push của NT02.

## 10. Phạm vi xuất bản NT03

Mục tiêu là đưa F0–F3 cùng R1–R11 và O1–O3 vào một commit trên `main`, theo dõi Native Linux CI của đúng SHA và cập nhật kết quả vào `SESSION.md`. Preflight ngày 26/11/2026 xác nhận local và remote đều ở `f07ae63`, index trống và 24/24 đầu vào build/test khớp SHA-256 của checkpoint lần hai. `AGENTS.md` thay đổi theo yêu cầu về cách báo cáo tệp.

| Nhóm | Tệp đề xuất đưa vào commit |
| --- | --- |
| Net-agent, 11 tệp | Trong `apps/net-agent/` gồm `CMakeLists.txt`, `README.md`, `firewall_policy.cpp/.hpp`, `nftables_lab.cpp/.hpp`, `linux_network_backend.cpp`, `network_apply.cpp`, `network_participant.cpp`, `include/sbk_edge/net_agent/linux_network_backend.hpp` và `include/sbk_edge/net_agent/network_apply.hpp`. |
| Test và fixture, 7 tệp | `tests/CMakeLists.txt`, `tests/unit/net_agent/net_agent_lab.cpp`, `tests/unit/net_agent/firewall_policy_test.cpp`, `tests/integration/net_agent_firewall_netns_test.py` và ba policy `nt03-firewall-v1.json`, `nt03-firewall-deny-v1.json`, `nt03-firewall-packet-v1.json` trong `tests/fixtures/config/net-agent/`. |
| Tài liệu, 3 tệp | `docs/development/net-agent-lab.md`, kế hoạch này và `SESSION.md`. |

1. Stage đúng 21 tệp trên. Với `tests/CMakeLists.txt`, chỉ lấy phần test NT03 và giữ block thử nghiệm AF_UNIX trong workspace. Bản stage của `SESSION.md` dùng các tham chiếu có mặt trong commit. Các thay đổi quy tắc ở `AGENTS.md`, thử nghiệm AF_UNIX, UI/PDF và evidence cục bộ vẫn thuộc các phần việc tương ứng.
2. Kiểm staged diff, danh sách tệp và hash của các đầu vào. Khác biệt CMake so với checkpoint giới hạn ở việc loại target AF_UNIX `EXCLUDE_FROM_ALL` khỏi bản xuất bản. Đối chiếu checkpoint đã ghi cho R1–R11 và O1–O3. Dùng lại CP2 cho các đầu vào ngoài vùng thay đổi đã khớp. Phát hành giữ `network.json` v1, Manager IPC v1, dependency lock và workflow hiện hành. Policy firewall là fixture lab và chưa cần migration dữ liệu.
3. Tạo commit NT03, push fast-forward lên `origin/main` và xác nhận remote SHA. Dò Native Linux CI theo SHA, chờ kết luận của Debug, Release, ASan/UBSan và TSan. Ghi riêng những bài runner bỏ qua. Các case namespace có kết quả đủ quyền ở CP2 WSL, còn preset TSan của GitHub lọc theo label `concurrency`.
4. Ghi SHA, run CI và kết quả thực tế vào `SESSION.md`. Nếu CI phát hiện lỗi cần sửa ngoài phạm vi xuất bản, trình riêng kế hoạch sửa theo `AGENTS.md`.

Phạm vi trên đã được duyệt ngày 26/11/2026. Kết quả xuất bản và CI được ghi trong [SESSION.md](../../SESSION.md).

## 11. Rà soát trước khi xuất bản

Đối chiếu source với evidence F2 và F3 ngày 26/11/2026. Kết quả CP2 ghi ở mục 9 vẫn là bằng chứng của các luồng đã kiểm. Các phát hiện dưới đây dựa trên đường thực thi trong source hoặc giới hạn đo được. Lượt này chưa chạy ca tái hiện mới. Đề xuất xử lý R1–R6 và đo O1–O2 trước khi xuất bản.

| Mục | Phát hiện và kế hoạch sửa |
| --- | --- |
| **R1 — Gate có thể đóng vô thời hạn khi renew gặp apply lại** | Nhánh apply lại giữ nguyên policy đặt `active_firewall`, rồi bỏ qua ghi port nên không đặt `active`. Nếu lease rút ngắn khi đang chờ receipt, maintenance có thể đóng gate và cập nhật lifetime, nhưng `maintain_firewall(..., true)` bị chặn bởi `active_firewall`. Đóng gate đặt `refresh_due` về vô hạn. Hoàn tác của nhánh reuse không phục hồi lịch này. Cần giữ yêu cầu refresh hoãn và chỉ mở lại policy đã commit sau khi kiểm lease, identity và readback. Thêm ca receipt đang chờ, lease rút ngắn, sau đó kết thúc lượt apply và kiểm forwarding tự phục hồi. [Apply và maintenance](../../apps/net-agent/linux_network_backend.cpp) · [Gate deadline](../../apps/net-agent/nftables_lab.cpp). |
| **R2 — Một lỗi đọc tạm thời có thể bỏ luôn policy đã commit** | `maintain_firewall()` xóa `committed_firewall` sau mọi lỗi verify/refresh. Timeout tool hoặc readback tạm thời làm gate mất lịch mở lại, kể cả khi kernel và lease vẫn đúng ở lượt tiếp theo. Phân biệt drift, mất lease, lỗi ghi chưa rõ kết quả và lỗi đọc tạm thời. Đóng gate khi không còn xác minh được. Chỉ retry có giới hạn với lỗi tạm thời và mở lại sau khi cả ruleset, topology và lease khớp. Ca drift vẫn giữ chặn và yêu cầu xử lý theo trạng thái. [Maintenance net-agent](../../apps/net-agent/linux_network_backend.cpp). |
| **R3 — Trần readback có thể làm rollback mất dữ liệu xác minh** | Mẫu 64 luồng allow và 16 CIDR protected đo được 251.982 B, còn 10.162 B trước trần 256 KiB. Tên link đến 15 ký tự và cấu trúc CIDR có thể làm snapshot hợp lệ lớn hơn mẫu. `replace()` kiểm trần batch trước khi ghi, còn trần stdout chỉ được biết khi đọc lại sau khi kernel đã nhận batch. Khi `close()` cũng không đọc được snapshot, nó thử hạ forwarding nhưng trả lỗi và rollback cổng không chạy. Cần preflight giới hạn theo model thực và giữ đường xác minh đóng/hoàn tác có ngân sách độc lập. Ca giáp trần phải chứng minh từ chối trước đột biến hoặc hoàn tác về đúng baseline. [Trần parser](../../apps/net-agent/firewall_policy.cpp) · [Trần helper và replace](../../apps/net-agent/nftables_lab.cpp) · [Bằng chứng F2](#8-checkpoint-f2-trên-wsl). |
| **R4 — Ngân sách shutdown không khớp số thao tác nftables** | Coordinator cấp 1 giây cho shutdown. Backend đóng gate, dọn network rồi gọi `remove()` và đóng/đọc lại lần nữa trước khi xóa bảng. Đường này có thể gọi bảy helper, mỗi helper tối đa 250 ms, chưa tính dọn port và DHCP. Mỗi helper có thể đạt deadline của nó mà cả shutdown vẫn lỗi. Cần giảm xác minh trùng trong chuỗi `close → remove`, định nghĩa ngân sách hữu hạn theo backend và kiểm thứ tự đóng gate trước cleanup. [Shutdown coordinator](../../apps/net-agent/network_participant.cpp) · [Shutdown net-agent](../../apps/net-agent/linux_network_backend.cpp) · [Close và remove](../../apps/net-agent/nftables_lab.cpp). |
| **R5 — Kiểm số packet drop bằng khớp chuỗi con** | Kiểm `0 packets dropped by kernel` có thể khớp bên trong thông báo số drop lớn hơn như `10`. Các assertion về gói vắng mặt cần capture hợp lệ. Parse bộ đếm thành số và yêu cầu đúng 0. Lưu bộ đếm cùng PCAP. Cho assertion đích protected kiểm địa chỉ IP độc lập với việc đọc được cổng TCP/UDP. [Fixture packet](../../tests/integration/net_agent_firewall_netns_test.py). |
| **R6 — Timeout kịch bản có thể để lại tiến trình lab** | Supervisor dùng `subprocess.run(..., timeout=29)` cho từng DUT. Khi DUT bị kết thúc ở timeout, `addCleanup` trong DUT không còn bảo đảm chạy, còn echo server và packet capture nằm ở tiến trình con. Cần quản lý nhóm tiến trình của fixture và xác nhận cả child, capture và namespace đã được thu hồi, kể cả child có vòng đời riêng. Ca hồi quy chỉ tác động các PID và namespace của fixture. [Supervisor và worker](../../tests/integration/net_agent_firewall_netns_test.py). |

| Mục | Tối ưu đề xuất và cách đo |
| --- | --- |
| **O1 — Giảm I/O theo chu kỳ duy trì gate** | Mỗi lượt refresh theo lịch 650 ms đọc netlink, gọi hai lần readback JSON và một lần ghi qua `nft`, đồng thời đọc sysctl ở preflight, `set_forward()` và verify. Dùng lại snapshot sysctl trong cùng thao tác khi chưa ghi sysctl và đã xác minh không có drift. Nếu tách readback gate khỏi ruleset đầy đủ, phải có cách phát hiện thay đổi ruleset và giữ kiểm đầy đủ trước receipt. Đo số lần spawn, byte readback và p95 trên fixture nhỏ và sát trần, kèm kiểm revoke, renew và drift. [Refresh nftables](../../apps/net-agent/nftables_lab.cpp). |
| **O2 — Giảm snapshot lặp quanh apply và shutdown** | `install()` đã verify gate sau ghi. `FirewallChange::verify()` và `may_report()` lại đọc kernel. Giữ kiểm sát lúc gửi `applied`. Tận dụng snapshot được đọc trong cùng thao tác nếu không có lần ghi hoặc sự kiện lease xen giữa. Đo số snapshot và thời gian apply, reapply, rollback và shutdown. Giữ fault test cho drift giữa verify và receipt. [Apply và receipt](../../apps/net-agent/linux_network_backend.cpp). |

Nếu được duyệt, phạm vi sửa gồm `linux_network_backend.cpp`, `nftables_lab.cpp/.hpp`, contract nội bộ `network_apply.hpp` và `network_participant.cpp` khi cần ngân sách shutdown, fixture `tests/integration/net_agent_firewall_netns_test.py`, test lab liên quan và tài liệu kỹ thuật. Giữ schema JSON v1, IPC v1, dependency và workflow hiện hành. Không cần migration. CP0 chạy ca trực tiếp khi sửa. Gom CP1/CP2 chọn lọc cho đường nftables, DHCP và packet, dùng lại phần kết quả ngoài vùng thay đổi theo fingerprint. Chỉ giữ tối ưu nếu số đo cải thiện và các kiểm fail-closed vẫn đạt.

## 12. Checkpoint sau rà soát

Ngày 26/11/2026 đã duyệt và triển khai R1–R6, O1–O2 trong worktree. Hành vi firewall lab, giới hạn và quy trình xác minh được đồng bộ trong [technical net-agent](net-agent-lab.md#nt03-f2-nftables-lab-và-hoàn-tác).

### Hồi quy WSL

- Debug CP1 đạt **31/31** bài nhóm `net_agent`. Sau khi hoàn thiện kiểm ngân sách object và điều kiện capture, lượt Debug cuối đạt **3/3** kịch bản packet và **4/4** ca kernel chọn lọc gồm policy gần trần, drift sysctl, drift trước receipt và shutdown. Evidence có 22 PCAP cùng bộ đếm. Tất cả báo 0 gói kernel drop.
- ASan/UBSan và TSan mỗi cấu hình đạt **7/7** bài đã chọn, gồm sáu bài participant và fixture chạy đủ ba kịch bản packet. Release và full matrix giữ kết quả lịch sử của mốc F3. QEMU, board/HIL và IPsec thật thuộc checkpoint riêng.
- R1 và R2 đều xác nhận forwarding tắt trong khi chưa đủ điều kiện, sau đó NAT tự phục hồi. R3 từ chối apply trước write khi model đầy đủ và 37.605 B thuộc bảng không hook cùng dùng ngân sách. Model 64 mark riêng vẫn được chấp nhận, readback 251.980 B.
- Kiểm trực tiếp fixture phân biệt 0 và 10 packet drop, đọc IPv4 không có port và IPv6 có port, đồng thời timeout thu hồi tiến trình fixture có process group và network namespace riêng. Snapshot supervisor trước và sau các lượt kernel/packet khớp.
- Log và manifest lưu ở `build/evidence/nt03-review/`. Khi chạy lại F2, harness cũ ghi lại sample `nt03-f2/active-rules.json`, nên checksum lịch sử của riêng sample đó đã lệch. Log lịch sử F2 giữ nguyên. Runner mới ghi sample thường vào thư mục evidence của lượt chạy.

### Số đo WSL

Đo trước và sau bằng hai binary Debug, `nft` 1.0.9 và `strace` 6.8 trong namespace riêng. Policy nhỏ có bốn mark và policy gần trần có 64 mark. Mỗi biến thể được quan sát khoảng 5 giây ở trạng thái ổn định sau apply, apply lại và hoàn tác. Evidence ở `build/evidence/nt03-review/probe.log`.

| Mục | Trước → sau |
| --- | --- |
| O1, mỗi chu kỳ refresh hoàn chỉnh | Mở `ip_forward` **4 → 2** lần trên cả hai policy. Mỗi chu kỳ vẫn gọi ba helper, gồm hai lần đọc đầy đủ, xấp xỉ 17,3 KB và 252 KB mỗi lần đọc theo kích thước policy. |
| O1, p95 của chuỗi helper | Policy nhỏ **211,09 → 192,89 ms** qua 6 chu kỳ mỗi biến thể. Policy gần trần **381,33 → 340,54 ms** qua 5 chu kỳ mỗi biến thể. Thời gian này gồm overhead tracing và chỉ mô tả mẫu WSL. |
| O2, số lần đọc ruleset | Apply **8 → 7**, apply lại **4 → 3**, hoàn tác **9 → 8** trên cả hai policy. Shutdown policy nhỏ **5 → 4**. |
| O2, thời gian apply, apply lại, hoàn tác | Policy nhỏ **971 → 848**, **425 → 468**, **1.138 → 1.088 ms**. Policy gần trần **1.742 → 1.725**, **860 → 757**, **1.869 → 1.889 ms**. Mỗi ô là một lần đo. |
| R4, shutdown dưới tracing | Policy nhỏ **606 → 537 ms**, cả hai exit 0. Policy gần trần mất khoảng 1.104 ms và exit 3 ở baseline. Bản mới hoàn tất trong khoảng 1.462 ms và exit 0, trong ngân sách 2,5 giây. |

Giữ O1 và O2 theo số lần đọc giảm. Đường receipt vẫn đọc lại kernel, bao gồm hồi quy drift giữa verify và receipt. Schema, IPC, dependency và workflow GitHub giữ phiên bản hiện hành.

## 13. Rà soát lần hai trước khi xuất bản

Ngày 26/11/2026. Đối chiếu source hiện tại với fingerprint checkpoint mục 12, khớp 24/24 đầu vào mã nguồn, cấu hình build và fixture đã ghi. Các phát hiện dưới đây dựa trên đường thực thi. Checkpoint cũ vẫn là bằng chứng cho các kịch bản đã chạy. Lượt rà soát chưa chạy fault test mới.

| Mục | Phát hiện |
| --- | --- |
| **R7 · P1 · Receipt DHCP có thể còn hiệu lực sau khi executor đã xử lý mất lease** | Apply lại cùng cấu hình bỏ qua ghi port, nên có `active_firewall` nhưng không có `active`. Sau khi executor xác minh để gửi receipt, maintenance có thể phát hiện mất lease và đi vào `lose_wan()`. Hàm này đóng gate và thu hồi WAN nhưng không vô hiệu `report_until` trước cleanup. Coordinator có thể thấy kết quả xác minh cũ và vẫn gửi `applied` khi cutoff cũ chưa tới. Nếu ACK sau đó tới, `FirewallChange::confirm()` còn có thể đưa candidate reuse trở lại state đã commit. Ca R1 đã kiểm lease rút ngắn khi receipt đang chờ, chưa kiểm mất lease giữa admission và gửi. [Backend và receipt](../../apps/net-agent/linux_network_backend.cpp) · [Coordinator](../../apps/net-agent/network_participant.cpp). |
| **R8 · P2 · Policy chỉ chặn không có lịch xác minh định kỳ** | Nhánh `marks.empty()` trong `activate()` xác minh một lần rồi trả về, giữ `refresh_due` ở giá trị vô hạn. Policy deny mặc định và policy chỉ có bootstrap DHCP vì vậy không được phát hiện drift nftables/sysctl qua đường audit định kỳ. Việc mất hoặc thay ruleset sau `applied` có thể không được net-agent báo. [Lịch nftables](../../apps/net-agent/nftables_lab.cpp) · [Policy deny mẫu](../../tests/fixtures/config/net-agent/nt03-firewall-deny-v1.json). |
| **R9 · P2 · Đọc recovery vẫn dùng tiêu chí từ chối của apply** | Trần byte recovery đã tăng lên 512 KiB. Cả hai đường vẫn dùng cùng parser với giới hạn 1.024 object và từ chối cả snapshot khi gặp hook hoặc flowtable ngoài scope. Nếu các bảng của net-agent còn nguyên, recovery vẫn mất khả năng đọc để xác minh và đóng gate của mình. Kernel timeout là lớp chặn dự phòng. Bài F2 về foreign hook mới kiểm tình huống từ chối trước apply. [Parser và close](../../apps/net-agent/nftables_lab.cpp). |
| **R10 · P2 · Shutdown bỏ dọn route và DNS sau một lỗi đóng gate tạm thời** | `shutdown()` gọi `close()` một lần. Nếu helper lỗi tạm thời, nó dừng DHCP client rồi trả lỗi ngay, trước khi dọn route, resolver và cổng. Ngân sách 2,5 giây có thể vẫn còn. R2 đã kiểm retry khi duy trì firewall, còn R4 mới đo ngân sách trên đường stop bình thường. [Shutdown và cleanup WAN](../../apps/net-agent/linux_network_backend.cpp). |
| **R11 · P2 · Supervisor fixture thiếu đường dọn khi chính nó nhận SIGTERM** | DUT cài handler nhưng supervisor để SIGTERM mặc định. Khi runner hủy supervisor, kịch bản được mở bằng session riêng có thể còn sống và đường reaper không chạy. Budget 85 giây cũng chưa bao trùm cleanup và snapshot cuối trong trường hợp chậm, vì snapshot gọi nhiều subprocess với deadline riêng, trong khi CTest giới hạn tổng 100 giây. [Supervisor](../../tests/integration/net_agent_firewall_netns_test.py) · [Snapshot](../../tests/integration/net_agent_dhcp_netns_test.py) · [CTest](../../tests/CMakeLists.txt). |

**O3 · Giảm chi phí decode readback.** Parser sao chép JSON từng object với `auto value = *member` rồi mới chuyển vào snapshot. Với object ngoài scope, nó còn serialize JSON để đo dung lượng trong cả lượt verify, dù kết quả chỉ được dùng khi quyết định admission. Đề xuất chuyển ownership của body đã kiểm kiểu và chỉ tính dung lượng foreign ở đường cần admission. Giữ nguyên kiểm ruleset, gate và cut-off trước receipt, các trần và cách từ chối input. Đo thời gian decode và allocation trên policy nhỏ và policy 64 mark, rồi đo lại refresh với cùng fixture nếu kết quả có cải thiện. [Đường decode](../../apps/net-agent/nftables_lab.cpp).

### Phạm vi đề xuất sửa

- **R7** cập nhật `linux_network_backend.cpp` để thu hồi admission trước khi cleanup lease và chặn commit reuse từ candidate đã mất hiệu lực. Giữ ngữ nghĩa ACK đã được Manager ghi nhận. Dùng test điều phối với thời điểm cố định cho mất lease sau admission, trước gửi receipt, và kiểm nhánh ACK đến sau khi local state đã bị thu hồi. Chỉ chạm `network_participant.cpp` nếu cần đồng bộ ở ranh giới gửi.
- **R8–R10** cập nhật `nftables_lab.cpp/.hpp` và `linux_network_backend.cpp`. Đặt lịch audit read-only cho policy không có mark. Tách tiêu chí đọc để đóng gate đã xác minh quyền sở hữu khỏi tiêu chí được phép apply hoặc refresh. Mỗi đường có trần tài nguyên hữu hạn. Retry lỗi đóng gate tạm thời trong ngân sách shutdown, giữ nguyên thứ tự gate trước cleanup. Hồi quy cho deny/bootstrapping, recovery khi có thay đổi ngoài scope và shutdown với một lỗi đọc tạm thời. Sau cùng kiểm quyền sở hữu trước khi xóa bảng.
- **R11** cập nhật `tests/integration/net_agent_firewall_netns_test.py` và chỉ sửa `tests/CMakeLists.txt` nếu cần đồng bộ deadline. Dùng một deadline bao trùm việc dừng và kiểm baseline, xử lý SIGTERM của supervisor và kiểm riêng đường hủy trong fixture cách ly. Các regression của backend dùng fixture hiện có và `tests/unit/net_agent/net_agent_lab.cpp` khi cần điều phối fault.
- **O3** thực hiện sau khi chốt đường đọc của R9. Giữ nếu phép đo trước/sau giảm chi phí. Cập nhật `net-agent-lab.md`, mục này và `SESSION.md` khi có kết quả.

Giữ schema file v1, Manager IPC v1, các phiên bản dependency và workflow hiện có. Phạm vi Linux native/lab và định dạng policy giữ nguyên. Không cần migration. CP0 chạy hồi quy trực tiếp, sau đó gom CP1/CP2 các ca firewall, DHCP, packet và stop. Chạy sanitizer chọn lọc cho decoder và receipt khi thay các ranh giới này. Phạm vi R7–R11 và O3 đã được duyệt.

## 14. Checkpoint sau rà soát lần hai

R7–R11 đã được triển khai trong worktree trên baseline `f07ae63`. Mất hoặc rút ngắn lease làm mất hiệu lực admission trước khi dọn WAN. ACK đã ghi ở Manager giữ ngữ nghĩa IPC hiện hành. ACK của lượt reuse không cài lại policy. Audit đọc snapshot mỗi 650 ms kể cả với policy không có mark. Recovery dùng trần riêng 512 KiB và 2.048 object với xác minh quyền sở hữu. Shutdown thử lại một lần sau lỗi đóng gate tạm thời. Fixture dừng DUT và reap tiến trình con khi supervisor nhận SIGTERM, với thời gian dành riêng cho cleanup và snapshot cuối. [Technical net-agent](net-agent-lab.md#nt03-f2-nftables-lab-và-hoàn-tác).

### Hồi quy trên Ubuntu WSL

- Debug **18/18** bài chọn lọc, ASan/UBSan **7/7**, TSan **7/7**. Fixture trong mỗi cấu hình chạy đủ **5/5** kịch bản. Debug lưu 22 PCAP và 22 file bộ đếm, đều có 0 kernel drop.
- F2 **2/2** ca kernel chọn lọc. Policy 64 mark còn dưới trần với readback 251.980 B. Ca drift trước receipt tiếp tục chặn ghi đè ruleset ngoài phạm vi.
- Ca DHCP bootstrap không có mark nhận lease và phát hiện forwarding drift. Ca SIGTERM khi fixture đang chạy thu hồi đủ **9** tiến trình con đã quan sát. Snapshot mạng, firewall, forwarding và resolver của supervisor khớp trước/sau các ca này.
- Lượt Debug đầu gặp DAD IPv6 của relay đang tự hoàn tất khi đối chiếu baseline ca DHCP. Fixture chuyển ca DHCP sang đối chiếu link, địa chỉ IPv4, route IPv4 và resolver được backend quản lý. Snapshot supervisor vẫn kiểm cả hai họ địa chỉ.

### O3 trên readback nftables thật

Benchmark lấy hai body decoder trước và sau tối ưu, dùng cùng JSON từ nftables WSL. Mỗi mẫu đo chín nhóm, mỗi nhóm 100 lượt, đổi thứ tự hai biến thể giữa các nhóm. Đầu ra kiểm có cùng ruleset và gate. Đường admission vẫn trả cùng số object và kích thước của phần foreign.

| Mẫu | Median trước → sau | Lần cấp phát mỗi decode | Byte cấp phát mỗi decode |
| --- | --- | --- | --- |
| 13.192 B, 3 mark | 300 → 232 µs | 4.948 → 2.941 | 272.259 → 153.447 |
| 252.333 B, 64 mark | 8.865 → 6.370 µs | 95.412 → 56.654 | 5.302.515 → 2.991.495 |

Giữ O3 theo thời gian decode và khoảng 41% lượt cấp phát giảm trên cả hai mẫu. Đo refresh trong namespace với `strace` vẫn thấy hai snapshot và ba lượt gọi helper mỗi chu kỳ. Median của chuỗi helper là 207 → 197 ms trên policy nhỏ và 350 → 337 ms trên policy 64 mark. Mỗi biến thể có 6 và 5 chu kỳ tương ứng. Thời gian gồm overhead tracing và chỉ mô tả mẫu WSL.

Evidence local ở `build/evidence/nt03-review2/` gồm log, JUnit, packet capture, số đo và checksum. Release của snapshot này được kiểm theo Native Linux CI khi xuất bản. QEMU, board/HIL và IPsec thực thuộc checkpoint riêng. Phạm vi xuất bản 21 tệp ở mục 10 đã được duyệt.
