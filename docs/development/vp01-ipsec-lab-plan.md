# VP01 IPsec lab qua WAN Ethernet

Bước 1 đã chốt topology, môi trường và tiêu chí nghiệm thu ngày 26/11/2026 dựa trên rà soát thiết kế và kiểm tra chỉ đọc trên WSL. Baseline NT03 đã đạt Linux lab và GitHub CI. Bước 2 đạt smoke hai peer ở mục 5. Bước 3 đạt kiểm thử bốn nút trong guest x86_64 ở mục 6. [Kế hoạch IPsec P0](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#5-tích-hợp-vpn-ipsec) · [Baseline firewall NT03](nt03-firewall-lab-plan.md#14-checkpoint-sau-rà-soát-lần-hai).

## 1 Topology đã chốt

PoC dùng một tunnel site-to-site IKEv2/ESP, IPv4 split-tunnel. Bốn nút nằm trong network namespace riêng bên trong cùng một Linux guest. WAN lab là kết nối cách ly giữa gateway và peer trung tâm. LAN giữ hai binding theo ID phần cứng của NT03.

```mermaid
flowchart LR
    lan["LAN host<br/>198.51.100.10"] --- gw["Gateway DUT<br/>LAN 198.51.100.2<br/>WAN 192.0.2.2"]
    gw ---|"WAN lab 192.0.2.0/24"| hub["Peer IPsec trung tâm<br/>WAN 192.0.2.1<br/>LAN 203.0.113.129"]
    hub --- svc["Dịch vụ trung tâm<br/>203.0.113.145"]
```

| Phần | Địa chỉ và quy ước |
| --- | --- |
| LAN công trình | `198.51.100.0/24`. LAN host dùng gateway `198.51.100.2`. |
| WAN Ethernet | `192.0.2.0/24`. DUT chủ động kết nối IKE đến `192.0.2.1`. Route underlay đến peer đi qua `eth_wan`. |
| Mạng được bảo vệ | `203.0.113.128/25`. Dịch vụ `203.0.113.145` dùng peer trung tâm `203.0.113.129` làm gateway để có đường trả về. |
| Traffic selector | `198.51.100.0/24` ↔ `203.0.113.128/25`. Truy vấn phát từ DUT chọn nguồn LAN `198.51.100.2` để nằm trong selector. |
| Xác thực | CA lab riêng, chứng thư X.509 và identity riêng từng đầu. Kiểm UTC và thời hạn chứng thư trước khi khởi chạy. Private key và socket quản trị nằm trong thư mục lab riêng, với quyền truy cập giới hạn. |
| Lưu lượng đối chứng | Dịch vụ lab trên địa chỉ WAN của peer dùng để xác nhận underlay vẫn đi được khi đường VPN bị chặn. Dịch vụ trung tâm là đối tượng kiểm end-to-end. |

## 2 Môi trường chạy

Đích thực thi PoC là **Linux VM x86_64 có XFRM interface**, với Ubuntu 24.04 làm cấu hình tham chiếu. Image được xác minh bằng manifest Ubuntu có chữ ký. Lượt chạy ghi phiên bản kernel, strongSwan và các công cụ để truy vết. VM này dùng cho bằng chứng Linux lab. QEMU ARM64 và BSP board có checkpoint ABI, kernel, driver và networking riêng.

| Kiểm tra chỉ đọc trên máy phát triển | Kết quả ngày 26/11/2026 |
| --- | --- |
| Ubuntu WSL | Ubuntu 24.04.5 LTS, kernel `6.18.33.2-microsoft-standard-WSL2`, x86_64, iproute2 `6.1.0`. |
| XFRM cơ bản | Kernel có `CONFIG_XFRM=y`, `CONFIG_XFRM_USER=m` và `CONFIG_INET_ESP=m`. Hai truy vấn đọc bảng XFRM state và policy đều trả exit 0. |
| XFRM interface | `/proc/config.gz` ghi `CONFIG_XFRM_INTERFACE` chưa bật. Đây là điểm chặn cụ thể đối với PoC route-based trên kernel WSL hiện tại. |
| Công cụ | WSL có `ip` và OpenSSL. `swanctl`, `ipsec` và `qemu-system-aarch64` vắng mặt trên PATH. Probe package chưa tìm thấy `strongswan-charon`, `charon-systemd` hoặc `strongswan-swanctl` đã cài. Binary `nft` và `tcpdump` của fixture NT03 có trong evidence cục bộ. |
| Linux VM | Tại thời điểm kiểm ban đầu, chưa dựng guest x86_64. QEMU ARM64 trong repo hiện ở mức khung profile và test. [Profile QEMU](../../board_profiles/qemu-arm64/README.md). |

Trên VM được chọn, kiểm trực tiếp khả năng tạo XFRM interface và thiết lập IKE SA cùng CHILD SA rồi mới chốt package. Policy-based được đánh giá riêng nếu BSP đích cần phương án đó. [Yêu cầu kernel strongSwan](https://docs.strongswan.org/docs/latest/install/kernelModules.html) · [Route-based VPN và XFRM interface](https://docs.strongswan.org/docs/latest/features/routeBasedVpn.html).

## 3 Quyền sở hữu route và chính sách chặn plaintext

- Harness VP01 sở hữu route, XFRM interface, firewall fixture và vòng đời namespace. Hai instance `charon` sở hữu IKE/CHILD SA. Dùng socket VICI, thư mục cấu hình và runtime riêng từng instance. Harness là nguồn duy nhất cài route thí nghiệm. [VICI của strongSwan](https://docs.strongswan.org/docs/latest/plugins/vici.html).
- Cài guard trước khi bật forwarding và trước khi khởi tạo tunnel. Đích được bảo vệ chỉ được đi qua XFRM interface đã bind với policy và CHILD SA tương ứng. Guard trên WAN giữ chặn plaintext cho cả gói phát từ gateway và gói chuyển tiếp, kể cả khi lookup chọn default route. Lưu lượng protected giữ nguyên địa chỉ LAN qua tunnel. [Route-based VPN](https://docs.strongswan.org/docs/latest/features/routeBasedVpn.html) · [Forwarding, đường trả về và NAT](https://docs.strongswan.org/docs/latest/howtos/forwarding.html).
- Dùng chính sách lab độc lập để xác minh dataplane. Baseline NT03 hiện có guard deny cho protected destination. Khi sang VP02, tích hợp đường cho phép qua XFRM với firewall và lifecycle của net-agent trong cùng thiết kế, qua bước duyệt riêng. [Phạm vi NT03](nt03-firewall-lab-plan.md#4-backend-và-thứ-tự-áp-dụng).

## 4 Tiêu chí nghiệm thu PoC

| Kịch bản | Bằng chứng cần có |
| --- | --- |
| Khởi động trước khi có SA | Truy vấn phát từ DUT và LAN thực sự được thử, có đường underlay đối chứng hoạt động. Capture WAN vắng gói plaintext đến mạng được bảo vệ. |
| Tunnel up | IKE SA và CHILD SA đúng identity/selector. Route chọn đúng XFRM interface và bộ đếm SA tăng. Dịch vụ đích xác nhận IP nguồn LAN. Lưu lượng thử đi được hai chiều. Capture WAN thấy gói ESP ngoài giữa hai peer. |
| Mất tunnel hoặc route | Thử peer dừng và mất route protected có đối chứng default route qua WAN. Kết quả ghi rõ lúc peer mất phản hồi và lúc CHILD SA thực sự biến mất. Capture WAN tiếp tục vắng plaintext protected. Đường LAN tại chỗ và lưu lượng underlay đối chứng vẫn hoạt động. |
| Kết nối lại | Xác minh CHILD SA và route, sau đó lặp phép thử hai chiều. Capture WAN xác nhận lưu lượng protected trở lại qua ESP. |

Mỗi capture dùng điểm quan sát WAN, đối chiếu gói thử và báo kernel drop bằng 0. Lưu log của hai peer, route, trạng thái SA đã loại dữ liệu nhạy cảm, PCAP, bộ đếm capture và version/hash của image, tool và fixture liên quan. Đối chiếu trạng thái mạng của supervisor trước và sau, dọn đúng các tiến trình thuộc fixture. Dùng các ca mục tiêu VPN-T01, VPN-T05 và VPN-T07 cho checkpoint lab. NAT-T, rekey, Wi-Fi/4G, đo hiệu năng và board/HIL có checkpoint riêng. [Ma trận IPsec](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#122-ma-trận-ipsec).

## 5 Smoke test trong guest x86_64

Phạm vi đã duyệt gồm launcher [run-vp01-smoke.sh](../../tools/qemu/run-vp01-smoke.sh) và fixture [ipsec_vp01_smoke.sh](../../tests/integration/ipsec_vp01_smoke.sh). Launcher giải nén công cụ QEMU từ gói Ubuntu vào thư mục tạm, xác minh image gốc rồi khởi động guest từ overlay QCOW2 với seed cloud-init NoCloud. Mạng QEMU user-mode dùng để guest lấy gói APT. Hai peer chạy trên cặp veth riêng trong guest. [Ubuntu Cloud Images](https://cloud-images.ubuntu.com/releases/noble/release/) · [QEMU](https://www.qemu.org/docs/master/system/invocation.html) · [NoCloud](https://docs.cloud-init.io/en/latest/reference/datasources/nocloud.html).

Fixture đặt địa chỉ protected trên loopback ở hai peer, giữ nguyên traffic selector trong mục 1. Mỗi peer có XFRM interface `vpvpn` với `if_id=42`. Hai instance `charon` mở VICI riêng và nạp file cấu hình, chứng thư cùng khóa lab theo các đường dẫn chuẩn trong mount namespace riêng. Fixture giữ profile AppArmor của gói Ubuntu. Launcher và fixture dọn tài nguyên tạm khi kết thúc, giữ log cùng checksum đầu vào trong thư mục evidence. [Cấu hình strongSwan](https://docs.strongswan.org/docs/5.9/config/strongswanConf.html) · [Nạp cấu hình và credential](https://docs.strongswan.org/docs/5.9/swanctl/swanctlLoadAll.html).

Chạy từ workspace trên Ubuntu x86_64 với `bash tools/qemu/run-vp01-smoke.sh`. Cache `build/vp01-qemu/` chứa `ubuntu-24.04-server-cloudimg-amd64.img`, `SHA256SUMS`, `SHA256SUMS.gpg` và thư mục `debs/` chứa các gói host `qemu-system-x86`, `qemu-utils`, `genisoimage` cùng dependency, firmware đi kèm. Host cần Ubuntu Cloud Image keyring và quyền dùng KVM nếu khả dụng. Guest cần truy cập kho APT ở bước provision. Phiên bản gói guest có thể thay đổi theo kho APT. Launcher lưu console boot trong `serial.log` và kết quả fixture qua cổng serial riêng trong `guest.log`. Mỗi lượt có một thư mục dưới `build/evidence/vp01-smoke/`.

### Kết quả ngày 27/11/2026

**Smoke đạt trên Ubuntu 24.04.5 x86_64**, QEMU `8.2.2` với KVM, kernel `6.8.0-147-generic`, `strongswan-charon` và `strongswan-swanctl` `5.9.13-2ubuntu4.24.04.5`. Hai script vượt qua `bash -n`. Các lượt chuẩn bị đã phát hiện lỗi ROM VGA, chồng output với console đăng nhập và AppArmor chặn đọc file ở `/tmp`. Lượt đạt dùng console serial riêng cho fixture và các đường dẫn cấu hình chuẩn của strongSwan trong mount namespace riêng.

| Phép kiểm | Kết quả |
| --- | --- |
| Image và đầu vào | Xác minh chữ ký manifest Ubuntu, SHA-256 image và đối chiếu 33/33 file trong `inputs.sha256`. |
| Underlay và XFRM interface | Ping đối chứng 1/1. Cả hai peer tạo `vpvpn` với `if_id=42` và route protected qua interface này. |
| IKEv2 và CHILD SA | Hai peer báo trạng thái của cùng một IKEv2 SA và một CHILD SA `protected`, chế độ tunnel, `ESP:AES_GCM_16-256`. |
| Lưu lượng protected | `198.51.100.2` ↔ `203.0.113.145` đạt 2/2 ping mỗi chiều. Mỗi peer có hai ESP state và mỗi state ghi `336 bytes`, `4 packets`. |
| Cleanup | Snapshot link, địa chỉ, route ổn định, namespace, nftables và XFRM của mạng chung trong guest khớp trước/sau. Guest và launcher trả exit `0`. |

Evidence local ở `build/evidence/vp01-smoke/20261126T175332Z-659/`. Bằng chứng này xác nhận tunnel giữa hai peer trên guest x86_64. Kết quả forwarding từ LAN host và capture WAN khi mất tunnel/route nằm ở mục 6. QEMU ARM64 và board thật có checkpoint riêng.

## 6 VP01 bước 3 — Kiểm packet với topology bốn nút

Người dùng đã duyệt mở topology bốn nút trong mục 1. Chạy từ workspace trên Ubuntu x86_64 với `bash tools/qemu/run-vp01-smoke.sh packet`. Launcher dùng cùng image và cache gói với bước 2, cài thêm `tcpdump` trong guest. Chế độ mặc định tiếp tục chạy smoke hai peer. [Fixture packet](../../tests/integration/ipsec_vp01_packet.sh) · [Launcher](../../tools/qemu/run-vp01-smoke.sh).

Fixture tạo `eth_lan`, `eth_wan` và `vpvpn` trong namespace của DUT và hub. nftables chặn gói đích protected nếu đường ra khác `vpvpn`, áp dụng cho cả gói phát tại chỗ và gói forward. Hai chiều forward chỉ được phép giữa LAN và XFRM với cặp subnet đúng. Guard được cài trước khi bật IPv4 forwarding. Route protected do fixture cài, route mặc định của DUT đi qua hub trên WAN. [Route-based VPN](https://docs.strongswan.org/docs/latest/features/routeBasedVpn.html).

Mỗi ca thu một PCAP IPv4 trên `eth_wan` của DUT. Ca tunnel up và reconnect thu thêm PCAP ở `eth_lan` phía dịch vụ để xác nhận gói ICMP giữ nguồn LAN ban đầu. Capture dùng `--immediate-mode` để các thử nghiệm ngắn có thể quan sát được cặp ping đối chứng trước khi dừng. Bộ đếm đối chứng chỉ tính echo request và echo reply đúng chiều giữa hai địa chỉ WAN. Chứng cứ gồm PCAP, bộ đếm drop của `tcpdump`, trạng thái VICI/XFRM, route, nhật ký tiến trình và `summary.tsv`. Guest chuyển archive qua cổng serial riêng. Launcher kiểm SHA-256 từng tệp sau khi trích xuất vào `build/evidence/vp01-packet/<run>/packet/`.

Ở ca mất peer, fixture dừng cưỡng bức `charon` của hub, dọn state XFRM của namespace hub và tiếp tục capture qua thời điểm DPD thu hồi SA trên DUT. Ca chặn IKE dùng rule UDP 500/4500 riêng trong namespace của hub và đếm gói IKE thực tế trên WAN. DPD `3s`, hai lần retransmit với timeout ban đầu `1s` và hệ số `1.5` là tham số của fixture. Kịch bản khởi động lại dừng và bật lại `charon` trên DUT, sau đó xác minh đến lúc initiate lại. [Retry của strongSwan](https://docs.strongswan.org/docs/5.9/config/retransmission.html) · [Cấu hình DPD](https://docs.strongswan.org/docs/5.9/swanctl/swanctlConf.html).

### Checkpoint packet ngày 27/11/2026

Ma trận đạt **7/7 ca** trên Ubuntu x86_64 QEMU/KVM, kernel `6.8.0-147-generic`, strongSwan `5.9.13-2ubuntu4.24.04.5` và `tcpdump` `4.99.4-3ubuntu4.24.04.1`. Cả 7 ca có một cặp ping đối chứng WAN và ping LAN tại chỗ thành công. Mạng chung trong guest khớp trước và sau khi dọn fixture.

| Ca | ESP trên WAN DUT → hub / hub → DUT | Gói protected plaintext trên WAN | Kết quả nổi bật |
| --- | ---: | ---: | --- |
| Boot trước SA | 0 / 0 | 0 | Probe từ DUT và LAN đều bị chặn. |
| Tunnel hoạt động | 4 / 4 | 0 | Một IKE SA và một CHILD SA. Ping LAN ↔ dịch vụ 2/2 mỗi chiều, PCAP phía dịch vụ thấy nguồn LAN `198.51.100.10`. |
| Mất route protected | 0 / 0 | 0 | SA vẫn tồn tại. Cả probe DUT và LAN đều chọn default route qua WAN. Hai bộ đếm drop `output` và `forward` cùng tăng từ 0 lên 1. |
| Mất peer | 1 / 0 | 0 | Probe LAN mất phản hồi khi DUT còn SA. DPD dọn IKE và CHILD SA sau khoảng 5,37 giây kể từ khi hub dừng và state hub đã được dọn. |
| Chặn IKE | 0 / 0 | 0 | Một lần initiate thất bại sau ba gói UDP/500 bị chặn, gồm lần gửi đầu và hai lần retransmit. |
| Restart `charon` trên DUT | 0 / 0 | 0 | Guard vẫn chặn probe từ DUT và LAN trước khi kết nối lại. |
| Kết nối lại | 4 / 4 | 0 | CHILD SA phục hồi và ping LAN ↔ dịch vụ đạt 2/2 mỗi chiều, giữ nguồn LAN. |

Evidence local ở `build/evidence/vp01-packet/20261126T180718Z-847/`. Đối chiếu độc lập số đếm của **9/9 PCAP**, mỗi capture báo 0 gói bị kernel drop. Cả **33/33** hash đầu vào và **51/51** hash tệp xuất khớp. Smoke mặc định trên launcher mới trả exit 0, evidence ở `build/evidence/vp01-smoke/20261126T180501Z-550/`.

Lượt đầu phát hiện capture còn rỗng khi bộ lọc đã nhận gói đối chứng. Lượt sau ghi được ICMP báo lỗi từ hub nên bộ đếm đối chứng được giới hạn vào cặp echo. Checkpoint dùng fixture IPv4 trong guest. NAT-T và lưu lượng UDP/4500, rekey, vòng đời net-agent, QEMU ARM64 và board/HIL có mốc tích hợp riêng.
