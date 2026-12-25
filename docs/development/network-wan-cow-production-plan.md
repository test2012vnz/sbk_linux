# Kế hoạch nối ConfigOwner và net-agent vào launcher production

Mục tiêu là đổi WAN DHCP ↔ IP tĩnh qua HTTPS từ máy LAN khi `network.json`
dùng schema 2 và Manager đang chạy trên nhánh COW đã được phép ghi. Cùng
launcher phải mở lại đúng store và xử lý giao dịch WAN bị gián đoạn, giữ
firewall/IPsec khi chờ, phục hồi hoặc mất tunnel. Nghiệm thu bằng bộ cài
Linux x86-64 trong Ubuntu VMware. Giao diện, ảnh firmware và board thật
thuộc đợt sau.

Đã có hai mốc đầu vào. WAN schema 2 đã kiểm DHCP, strongSwan và rollback
qua HTTPS ở composition lab. Launcher P3 đã kiểm UID/capability, CURVE,
HTTPS v3 và restart, còn manifest chỉ khởi động Runtime và Manager Web.
`run-config-cow` từ chối `wan_write`. Boot handoff chọn đúng store nhưng
không cấp quyền ghi WAN. Backend Linux đang build dưới `BUILD_TESTING`,
nên phần triển khai cần entrypoint cài đặt riêng.
[WAN schema 2 trên VMware](../../build/evidence/network-wan-schema2-vmware-20261216-r1/report.md) ·
[Capability và P3](../../build/evidence/network-wan-production-launcher-vmware-caps-r1/report.md) ·
[Khởi động COW](config-branch-startup.md).

## Manifest và thứ tự khởi động

- Tạo biến thể manifest production opt-in cho bốn service `runtime`,
  `manager-web`, `manager-config`, `net-agent`. Giữ cách đọc manifest P3
  hiện có. Supervisor kiểm binary cài đặt, UID/GID, vị trí config, quyền
  file, socket và allowlist peer trước exec. Chỉ net-agent giữ capability
  mạng đã khai báo. Bootstrap Root thực hiện phần xác minh boot cần đặc
  quyền trước khi ConfigOwner mở IPC dưới UID riêng. Dùng CURVE/Protobuf
  hiện có. Khóa đọc của Web, khóa ghi WAN và khóa của network participant
  có quyền riêng. Runtime tiếp tục là owner I/O và feed trạng thái cổng.
- Tạo bộ cài ConfigOwner và net-agent với `BUILD_TESTING=OFF`. Tái dùng
  ConfigOwner, `WanWorkflow`, participant và logic Linux đã kiểm. Adapter
  production xác minh binding theo hardware profile và dữ liệu provision
  tin cậy. Fixture DHCP, CA lab và lệnh tiêm lỗi nằm trong runner. Dùng
  `charon` với VICI và kho credential theo tham chiếu đã provision.
- Giữ WAN forwarding đóng đến khi net-agent xác minh guard từ policy
  đã provision hoặc từ store đã xác thực. ConfigOwner mở đúng nhánh và
  phát baseline. Net-agent áp mạng, kiểm IP/gateway/DNS, nftables và
  XFRM/CHILD SA khi VPN bật rồi gửi proof mới sau ACK. Thành phần sở hữu
  cấu hình site kiểm và gửi receipt cho đúng apply. Manager Web chỉ bind
  vào địa chỉ LAN đã xác minh, và dùng trạng thái readiness hiện có để
  từ chối ghi trong lúc chưa đủ điều kiện. Khi net-agent khởi động lại,
  chỉ tiếp quản tài nguyên kernel có bằng chứng thuộc deployment. Nếu
  quyền sở hữu bất định, giữ guard và báo cần phục hồi.

## Quyền ghi COW và rollback

- Bổ sung quyền nội bộ ngắn hạn, có thể thu hồi, dành riêng cho WAN trên
  nhánh đang boot đã được xác nhận. Root dùng nguồn boot, kết quả xác nhận
  và registry hiện có để ràng buộc quyền với boot/slot, release/install
  generation, branch ID, store, binding, reset epoch/generation và hàng
  rào maintenance. Chỉ mở khi quyền và baseline cùng hợp lệ. Trial,
  fallback chưa xác nhận hoặc còn hold, reset và maintenance đều chặn
  quyền ghi. Grant WAN chỉ cho đổi `ipv4` của cổng WAN. API Web không
  chọn nhánh/slot hay cung cấp cờ để tự mở quyền.
- Nối quyền vào `AdmissionLease` của ConfigOwner và kiểm lại lúc nhận job,
  ngay trước commit, khi xác nhận và khi rollback. Thu hồi trước khi
  maintenance/đổi nhánh dùng store. Nếu thu hồi trước commit thì dừng
  ghi. Nếu ứng viên đã commit, giữ trạng thái operation và guard, rồi
  xử lý journal khi chính nhánh đó lại có quyền. Nếu đã đổi nhánh hoặc
  mất quyền sở hữu, giữ `recovery_required`. Quyền Root của các job OTA,
  confirm slot và fallback giữ hợp đồng hiện có.
- Mở journal từ vùng durable đã provision cho đúng branch/store/binding.
  Giữ nguyên format journal, `network.json` schema 2, wire IPC và HTTP.
  ETag/CAS tiếp tục dùng full version. Yêu cầu thử lại dùng cùng
  `Idempotency-Key`. Rollback chỉ phục hồi IPv4 WAN thành revision mới sau
  CAS, giữ cấu hình LAN, firewall, IPsec và credential references. Cần
  proof mới sau ACK để trả `confirmed` hoặc `rolled_back`. Manifest P3 và
  client schema 1 không cần di trú. Nếu CP0 phát hiện cần đổi format
  storage hoặc contract OTA, trình phạm vi bổ sung trước khi sửa.

## Các mốc kiểm trên Ubuntu VMware

| Mốc | Thay đổi dự kiến | Điều kiện qua mốc |
| --- | --- | --- |
| **CP0 · Hợp đồng và preflight** | Rà `packaging/service/`, `apps/manager/config_branch_startup.cpp`, `linux_config_branch_bootstrap.cpp`, `config_branch_broker.cpp`, `config_owner.cpp`, `wan_workflow.*` và adapter `apps/net-agent/`. | Chốt manifest opt-in, nguồn chứng minh boot được xác nhận, cách thu hồi quyền khi hold/reset và quyền journal. Kiểm cache build, namespace, hai veth WAN/LAN, CA thử, nftables, Netlink/XFRM, DHCP và strongSwan/VICI. Dùng bộ dependency được khóa riêng nếu bộ cài mặc định của VM chưa đủ. |
| **CP1 · Bộ cài và quyền ghi** | Sửa supervisor/provisioner/mẫu manifest trong `packaging/service/`. Nối entrypoint ConfigOwner và net-agent, CMake/component install, cùng điểm nối grant COW trong Manager và bootstrap Root. | Chạy cả bốn service qua CLI từ prefix cài sạch. Xác minh UID/GID/capability và CURVE. Kiểm nhánh đã xác nhận mở ghi sau proof, nhánh trial/maintenance hoặc sai binding bị chặn. Đổi trạng thái ngay giữa admission và commit để kiểm lease thu hồi. So sánh hai store và journal để phát hiện ghi chéo. Hồi quy manifest P3 cũ. |
| **CP2 · HTTPS LAN, DHCP/IPsec và phục hồi** | Bổ sung một bài end-to-end gọi launcher, tái dùng `tests/integration/network_wan_v2_scenario.py` và client trong `tests/pl10/`. | Client ở namespace LAN riêng truy cập bằng IP gateway, kiểm CA và SAN của IP. Chạy DHCP ↔ IP tĩnh, đọc IP/gateway/DNS, kiểm quyền admin, `If-Match`, retry cùng key và conflict. Chạy policy firewall với IPsec tắt và policy IPsec bật với peer strongSwan. Cắt DHCP, mất VICI/CHILD SA, mất ACK, kill Manager/net-agent sau commit và trước proof, rồi khởi động lại cả launcher với cùng store. Đối chiếu revision rollback, LAN/ACL, NAT và PCAP có ESP hai chiều khi tunnel hoạt động, **0 gói protected plaintext và 0 gói capture bị kernel bỏ** trong cửa sổ lỗi/phục hồi. Đổi nhánh COW giữa các lượt để xác minh journal nhánh cũ không phát lại. |
| **CP3 · Hồi quy và bàn giao** | Build native Debug/Release, sanitizer theo vùng C++ có thay đổi, cập nhật tài liệu kỹ thuật và `SESSION.md`. | Chạy `p3-production-launcher-validation`, `gateway-service-credentials`, `supervisor-config-cow-job`, `manager-config-process`, API mạng v1/v2, `pl10-network-observed-netns`, `pl10-network-wan-write-netns` và `pl10-network-wan-schema2-*` theo phạm vi. Lưu SHA-256, log CLI, trace branch/revision/rollback, capture đối chứng và kết quả so sánh mạng VM trước/sau. Ghi rõ ca chưa đủ môi trường và các gate còn chờ target. |

Fixture COW có hai nhánh và dữ liệu durable riêng để kiểm bind và rollback
qua khởi động lại. Kết quả chứng minh hành vi của bộ cài trong VM. Sau
mỗi mốc, lưu evidence rồi dừng tiến trình và dọn namespace, veth, CA/khóa
thử, tệp chuyển và build tạm do mốc tạo. Giữ cache còn dùng cho incremental
và bằng chứng nghiệm thu. Chỉ báo tiến độ trong chat hiện tại.

## Kiểm tra trước manifest schema 2

`sbk-edge-supervisor.py --validate-production-wan MANIFEST` dùng prefix đã
cài của chính supervisor để xác minh bốn binary có tên cố định. Các UID
và primary GID phải khác nhau. Runtime và ConfigOwner không có group bổ
sung. Manager Web có group của Runtime và ConfigOwner. Net-agent có group
IPC của ConfigOwner và tối thiểu `net_admin`. Manifest mẫu dùng hai
capability bổ sung cho backend DHCP khi triển khai.
[Mẫu manifest](../../packaging/service/production-wan.example.json).

ConfigOwner dùng file startup root `0600`. File net-agent là root-owned
`0640`, group là GID của net-agent. Cả hai cấu hình có object
`ipc`. ConfigOwner khai báo `endpoint_directory`, `secret_key_file` và
`peers`, với ba role `network_read`, `wan_write` và `network_owner`. Mỗi
client khai báo endpoint chung và đường dẫn bộ khóa của nó. Preflight
kiểm owner/mode của socket directory, vault và file khóa, cùng việc tách
đường dẫn theo role. CURVE chịu trách nhiệm xác thực khi dịch vụ chạy.

CLI trả `production_wan_preflight_passed` sau kiểm tĩnh. Nó dừng trước
exec và trước khi tạo socket hoặc status. `--run-production-ports` vẫn
nhận manifest schema 1.

## Chạy launcher WAN trong giai đoạn CP1

`sbk-edge-supervisor.py --run-production-wan MANIFEST` chạy lại toàn bộ
preflight schema 2 và lấy deployment lock trước khi exec. Cài
`Runtime`, `ManagerWeb`, `ProductionService`, `ProductionConfigOwner` và
`ProductionNetAgent` vào cùng prefix. Build với
`SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION=ON`, `SBK_EDGE_ENABLE_MANAGER_WEB=ON`
và `BUILD_TESTING=OFF`. Component `ProductionService` cài script với
newline LF để shebang chạy trực tiếp trên Linux khi nguồn đến từ Windows.

Supervisor khởi động Runtime, ConfigOwner và net-agent. ConfigOwner vào
bootstrap với Root, giới hạn bounding set còn `DAC_OVERRIDE`, `SETGID` và
`SETUID`, sau đó hạ UID/GID theo startup đã kiểm. Net-agent chạy dưới
UID/GID khai báo và nhận đúng các capability mạng của manifest. Cấu hình
net-agent là một object `ipc` chứa bốn đường dẫn như IPC client đã nêu ở
trên. Binary từ chối UID Root, tệp ngoài mode `0640`, cấu hình mơ hồ và
đường dẫn không tuyệt đối.

Net-agent probe `GetOwnerStatus` qua CURVE, công bố `config_owner_available`
khi ConfigOwner đang chạy và đã mở cấu hình có version, rồi báo lại khi
mất owner. Với guard, nó đọc `GetDesired` và đối chiếu lại owner instance
và version sau khi lấy mẫu kernel. `ipv4_readback` gồm revision được lấy
mẫu, `lan_verified` và `static_wan_verified`. Netlink xác minh cổng theo
tên hoặc MAC của hardware profile, IPv4/prefix và default gateway tĩnh
nếu khai báo. Thiếu cổng, sai địa chỉ hoặc route cạnh tranh làm dấu xác
minh về `false`. DHCP cần lease của network owner. Các trường này chưa
xác minh DNS, firewall đang cho lưu lượng hoặc CHILD SA.

`dataplane_ready` vẫn là `false`. Web LAN chờ các service phụ thuộc đạt
readiness. Probe đọc và xác minh IPv4 không mở cổng HTTPS hoặc phát
receipt apply cho ConfigOwner.

### Guard trong launcher schema 2

Manifest có thể thêm `boot_network_guard` với `device` và `inode`, là hai
số nguyên nhận từ `stat /proc/self/ns/net` trong network namespace do
Root provision. Launcher phải chạy trong đúng namespace đã pin và từ
chối namespace của PID 1. Sau deployment lock, Root dùng `/usr/sbin/nft`
để tạo nguyên tử bảng riêng `inet sbk_wan_boot_guard`. `input`, `output`
và `forward` mặc định drop. `input` và `output` chỉ cho loopback.
Launcher đọc lại cấu trúc chính xác từ kernel trước khi exec bất kỳ
service nào và giữ lock theo namespace. Nó cấp memfd đã seal cho riêng
net-agent, gồm snapshot mẫu của guard và hardware profile Root đọc từ
startup ConfigOwner. Net-agent so khớp bảng đang có, thay bảng bằng một
giao dịch nftables nguyên tử để gắn nhãn owner, rồi đọc lại. Cả hai trạng
thái đều giữ `drop` và loopback. Khi net-agent restart, nó chỉ tiếp quản
bảng đúng dạng đã gắn nhãn. Rule ngoài mẫu làm tiếp quản thất bại. Stop
để lại bảng đóng trong kernel tới khi namespace được giải phóng.

Các mẫu manifest schema 1 và 2 hiện có tiếp tục dùng contract cũ. Với
`SBK_TEST_WAN_GUARD=1`, runner launcher kiểm readback trước exec, giữ
guard sau stop và từ chối ruleset bị sửa.

### Backend WAN có quản lý

Bật `SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION=ON` cùng
`SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION=ON`. Component
`ProductionNetAgent` cài net-agent và hook nhận sự kiện DHCP
`libexec/sbk-edge/dhcp-event`. Cấu hình production dùng davici tĩnh
theo phiên bản đã khóa. Hook chuyển kết quả DHCP về qua descriptor
nội bộ. Net-agent xác minh lease và tự thực hiện cập nhật Netlink,
resolver trong thư mục provision, nftables và VICI.

Manifest schema 2 có thể thêm object `wan_backend` khi đã khai báo
`boot_network_guard`. Object có đúng các trường sau.

| Trường | Đầu vào do Root provision |
| --- | --- |
| `tag`, `upstream_pid`, `upstream_index` | Tag cài đặt 32 ký tự hex thường, PID của peer trong namespace riêng, ifindex phía upstream của cặp veth. Backend kiểm lại tag, namespace và link trước khi sửa. |
| `resolver_directory` | Thư mục riêng mode `0700`, thuộc UID/GID net-agent. |
| `dhcp_client` | Đường dẫn tuyệt đối tới BusyBox do Root sở hữu, không có bit setuid/setgid. |
| `vici` | `pid`, `socket`, `certificate`, `authority`, `credential_ref`, `trust_ref` và `interface_id`. Cert và CA công khai có mode `0644`. |

Net-agent chạy bằng UID riêng với đúng `net_admin`, `net_raw` và
`net_bind_service`. VICI lắng nghe trong namespace đích. Thư mục VICI
có mode `0750`, socket `0660`, cả hai do Root sở hữu với group riêng
của net-agent. Launcher đối chiếu namespace và danh tính tiến trình
charon qua pidfd. Net-agent kiểm lại PID sống và UID Root qua
`SO_PEERCRED` khi kết nối. Nếu charon được thay thế, launcher phải pin
lại danh tính. Private key vẫn ở charon.

Launcher truyền descriptor riêng cho net-agent. Chế độ này chỉ nhận
delivery schema 2 qua CURVE có hỗ trợ policy proof. Khi nhận apply,
net-agent cài và đọc lại guard theo policy với chiều chuyển tiếp còn
đóng. Trong lúc chuyển giao, bộ kiểm ruleset chỉ chấp nhận bảng boot
guard khớp nguyên dạng đã xác minh từ memfd. Net-agent chỉ bỏ bảng
đóng lúc boot sau bước đọc lại guard theo policy. Nếu tiến trình
thoát, supervisor dựng lại guard khởi động. Trạng thái khởi
động của net-agent luôn có `dataplane_ready: false`. Việc đăng ký
participant chỉ xác nhận kết nối IPC.

Phạm vi backend này là namespace riêng với veth WAN đã provision.
Manifest cũ tiếp tục chạy ở chế độ đọc và giữ guard đóng. Tích hợp
cổng Ethernet vật lý cần xác minh ownership và readback trên target.

### Xác minh Ethernet vật lý ở chế độ đọc

Manifest WAN schema 2 có thể bật `"wan_physical_probe": true` cùng
`boot_network_guard`. Net-agent của chế độ này chỉ khai `net_admin` để
tiếp quản guard. Launcher từ chối manifest bật đồng thời `wan_backend`.
Launcher xác minh guard đóng trong namespace đã pin trước khi đối chiếu
hai cổng bắt buộc từ profile `hardware_config` của ConfigOwner. Profile
có thể chọn theo tên hoặc MAC. Launcher kiểm selector duy nhất trong
namespace, MAC unicast, ifindex và thiết bị cha từ sysfs. Chỉ chấp nhận
hai thiết bị Ethernet độc lập có bus `platform` hoặc `pci`. Link ảo,
bridge member, Wi-Fi, MAC trùng và selector thiếu làm launcher dừng
trước khi exec. Khi lỗi, các chain của boot guard vẫn mặc định drop.

Launcher đưa ID logic, tên, ifindex, MAC, tên thiết bị cha và bus vào
`physical_ports` trong memfd đã seal. Net-agent tự đối chiếu bằng
rtnetlink trong namespace đã pin, kể cả thiết bị ảo được tạo lại cùng
tên. Trạng thái `physical_ports_verified` mô tả danh tính cổng. Mất
carrier đơn thuần không đổi danh tính. Khi bằng chứng mất hoặc sai,
`ipv4_readback` không còn revision hay kết quả xác minh. Net-agent không
đăng ký participant ghi, không cấp receipt apply, giữ `dataplane_ready`
là `false` và launcher giữ cổng Web ghi WAN đóng. Owner của cấu hình,
firewall/IPsec, wire IPC và schema của `hardware.json` giữ contract cũ.

Kiểm component `PhysicalEthernetProbe.*` trong `sbk-edge-net-agent-tests`.
Ca kiểm NIC PCI dùng `SBK_TEST_PHYSICAL_ETHERNET_EVIDENCE` trỏ tới JSON
quan sát từ `physical_ethernet_link()` của launcher, có kèm `id` logic.
Chạy `production_launcher_test.py` với `SBK_TEST_PHYSICAL_WAN=1` bằng
Root trong network và mount namespace riêng, với sysfs phản ánh đúng
namespace thử. Runner tạo veth và đối chiếu launcher từ chối trước khi
exec, đồng thời đọc lại các chain drop. Lượt kiểm DHCP/IPsec và rollback
trên Horus cần hồ sơ ánh xạ RJ45 đã xác minh và một mốc riêng.

### Backend ghi trên Ethernet vật lý

Đặt `physical_roles` trong `wan_backend` để chọn đúng hai ID bắt buộc
của `hardware.json`. Ví dụ profile Horus dùng `{"wan":"eth_wan",
"lan":"eth_lan"}`. Bỏ `upstream_pid` và `upstream_index` trong chế độ
này. Launcher ghim VICI như cũ, mở memfd có danh tính hai cổng và kiểm
interface HTTPS của Web trùng tên cổng LAN đã ghim. Manifest dùng veth
giữ nguyên các trường peer hiện có. `wan_physical_probe` vẫn là chế độ
đọc riêng và không thể bật đồng thời với backend ghi.

Provision namespace riêng trước khi chạy launcher. Hai cổng Ethernet
phải thuộc namespace này, không nằm trong bridge, và đã tắt IPv6.
Namespace cần sysfs hiển thị đúng các interface đã được chuyển vào.
Ngừng owner mạng khác trên hai cổng trước lượt kiểm. Launcher không tự
chuyển cổng, gỡ địa chỉ hoặc thay chính sách của owner đó. Net-agent xác
minh cặp cổng, IPv6 và đúng vai trò trước khi nhận công việc ghi, trước
thao tác Netlink, khi đọc lại và khi chuyển guard sang policy đã xác minh.
DHCP bind vào WAN đã ghim. VICI, XFRM và nftables dùng cùng danh tính
cổng. Khi không còn bằng chứng, backend chặn ghi và rút quyền chuyển
tiếp. Đường LAN phục hồi chỉ dùng binding đã xác minh. Quyền ghi vẫn
qua ConfigOwner và lease Root của nhánh COW đang hoạt động.

Fixture `tests/integration/horus_wan_provision.py --physical` chuẩn bị
manifest và thông tin xác thực thử cho Horus sau khi namespace, VICI và
peer ở hai đầu Ethernet đã sẵn sàng. Cấu hình và khóa của bench được cấp
riêng lúc chạy. Khi board ở B đã confirm, kiểm một yêu cầu WAN qua HTTPS
LAN, đọc trạng thái cùng operation, rồi đối chiếu revision, IP/gateway/DNS
và hash cấu hình mạng của cả hai nhánh. Phép thử mất phản hồi DHCP phải
trả `rolled_back`, khôi phục nhánh đang chạy, giữ nguyên hash nhánh dự
phòng và xác minh lưu lượng protected không đi plaintext. Bằng chứng
VMware và log RJ45 trên board ghi riêng.

Dùng `WAN2_MANAGED_PREFIX` trỏ tới prefix đã cài khi chạy hai ca
`test_wan_schema2_firewall` và `test_wan_schema2_ipsec` trong
`tests/integration/net_agent_dhcp_netns_test.py`. Biến này chọn
net-agent production, dùng helper cấp quyền và guard của supervisor
với ConfigOwner fixture và HTTPS LAN cách ly. Nghiệm thu đầy đủ qua
launcher cần khởi động từ boot COW đã xác nhận, rồi so sánh hai branch
store.

Runner `production_launcher_test.py` nhận `SBK_TEST_WAN_PREFIX` trỏ tới
prefix đã cài. Trong mount/network namespace riêng có `/run` `0755`,
runner kiểm `/proc` của net-agent và xác nhận supervisor giữ Web dừng khi
ConfigOwner từ chối boot. Runner `manager_config_test.py` nhận
`SBK_TEST_NET_AGENT` trỏ tới binary đã cài để chạy probe CURVE với
ConfigOwner fixture dưới hai UID khác nhau. Hai runner cần Root để bố
trí ownership của fixture.

## ConfigOwner production và WAN workflow

Build native bật `SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION=ON` cùng
`SBK_EDGE_BUILD_VARIANT=production` và `BUILD_TESTING=OFF`. Component
`ProductionConfigOwner` cài `bin/sbk-edge-manager-config`. Binary dùng
phần xác minh installed bootstrap dùng chung. Phần đánh giá bản OTA mới
vẫn nằm với catalog development.

`sbk-edge-manager-config --config FILE` bắt đầu bằng Root. `FILE` là
startup schema 1 có đúng `schema_version`, `hardware_config`, `store`,
`config_branches` và `ipc`. `hardware_config` là file root-owned,
`store` là anchor legacy, còn các đường dẫn và UID/GID trong
`config_branches` theo contract boot COW. Preflight đối chiếu UID/GID
trong `config_branches` với manifest và từ chối trường cấu hình Root
writer trong entrypoint này. [Cấu hình boot COW](config-branch-startup.md#manager-foreground-trên-linux).

Bootstrap xác thực actual boot, signed executable, installed context và
selection. Nó hạ UID/GID trước khi mở branch store và kiểm binding đúng
với kết quả handoff. Thiếu bằng chứng làm tiến trình dừng trước khi tạo
IPC. Khi branch đã mở nó phát `production_config_listening` với
`wan_write_ready: false`. Nếu thiếu admission hoặc cấu hình workflow,
peer tiếp tục đọc theo role, WAN operation trả `unavailable` và
network participant chưa được cấp role apply.

Để mở workflow, startup khai báo thêm `wan_journal_root` cùng
`root_wan_archive`. Launcher yêu cầu manifest có `wan_backend`
và Web LAN có địa chỉ IPv4 rõ ràng. Provisioner tạo thư mục cha
`wan_journal_root` do Root sở hữu mode `0755`, và một thư mục con
mode `0700` thuộc UID ConfigOwner cho mỗi branch được duyệt. Tên thư
mục con là branch ID lấy từ boot handoff. `wan-operations.json` giữ
format hiện có, kiểm lại store ID, binding và config epoch trước khi
cleanup hoặc phát lại. Client không gửi branch ID hoặc đường dẫn journal.

Khi có lease Root, chỉ peer CURVE `network_owner` được mở participant,
nhận delivery và gửi receipt/policy proof. Site participant chạy trong
ConfigOwner và xác nhận đúng envelope site đã validate. Worker xử lý
journal còn dang dở trước. Nếu active trùng revision đã confirm và
không còn journal cần phục hồi, nó phát lại đúng baseline, giữ nguyên
revision durable. Readback sau receipt phải khớp full version,
hardware digest, apply ID, IPv4 LAN/WAN, gateway, DNS và policy
firewall/IPsec. Khi baseline đạt, `production_wan_baseline_verified`
báo địa chỉ LAN đã xác minh. Launcher chỉ mở Web khi địa chỉ đó
trùng với cấu hình HTTPS LAN, Runtime sẵn sàng và net-agent đã đăng ký
session. Boot hoặc session mới phải chứng minh lại baseline.

Khi API nhận thao tác, nó kiểm ETag, baseline hiện tại và phần thời
gian lease đủ cho apply và rollback. Trạng thái đang ghi giữ qua restart
trong journal của chính nhánh đó. Lease bị thu hồi dừng việc ghi hoặc
phát lại. Khi chưa xác minh được nhánh sau restart, Web tiếp tục bị chặn.

ConfigOwner kiểm lại hàng rào reset, source hold và lease của thao tác
schema 2. FileConfigStore dùng lại phép kiểm ngay trước atomic rename của
binding. Nếu admission hết hiệu lực trước rename, store ghi
`not_committed` trong journal. Ca hồi quy đưa yêu cầu reset vào sau khi
journal đã ghi intent và file binding tạm đã được viết, rồi đối chiếu
bytes của binding đang active.

Với COW, `CowWanWriteAdmission` là quyền chuyển nội bộ theo branch ID,
store ID, binding và config epoch. ConfigOwner yêu cầu lease còn hiệu lực
ở save, apply, giao apply cho participant, recover và confirm của schema
2. Version của giao dịch tiếp tục kiểm CAS theo đúng revision/generation.
Fixture thu hồi lease ở điểm trước atomic rename.

### Issuer Root cho slot eMMC đã xác nhận

Khi manifest schema 2 có guard, startup ConfigOwner có thể khai báo
`root_wan_archive` với `mount`, `uuid` và `partition`. `partition` gồm
`number`, `start_sector` và `sectors`, cùng nghĩa với policy eMMC hiện
có. Root xác minh archive ext4 nằm trên chính thiết bị đang boot. Issuer
chỉ nhận eMMC ở trạng thái stable, hết trial, có đủ hai archive đã xác
minh chữ ký và receipt `last-good` khớp Root journal hiện có. Sau khi đo
media, bootstrap đối chiếu lại boot ID, slot, release, generation,
operation/job, selection, registry, reset epoch/generation và nhánh
đang mở. Reset barrier hoặc source hold chặn handoff. NOR và boot VMware
thông thường tiếp tục không có lease.

Supervisor giữ đầu ghi pipe thu hồi. ConfigOwner chỉ nhận đầu đọc
nonblocking do Root mở. Pipe không truyền quyền hay dữ liệu. Có dữ liệu,
EOF hoặc lỗi polling làm lease hết hiệu lực. Phiên CP1 tối đa 120 giây
để đủ ngân sách chuyển WAN và rollback. Lease hết hạn làm ConfigOwner
dừng để launcher chạy lại xác minh boot, và Web đóng trong lúc chờ.
Supervisor đóng đầu ghi trước khi dừng ConfigOwner.
ConfigOwner giữ lock misc, Root records và durable selection cho đến khi
worker dừng. Việc thu hồi pipe đã được kiểm native. Ca cấp quyền dương
tính từ một slot eMMC thật chưa được kiểm trên VMware. Kiểm hai store với
lease fixture và kiểm qua launcher có boot COW là hai ca riêng.

### Cặp ảnh bench NB01/NB02 trên Horus

Bản dựng bật đồng thời `SBK_EDGE_ENABLE_HORUS_OTA_BENCH`,
`SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION` và `SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION`
liên kết điểm vào `--config` của ConfigOwner vào Manager đang được đo và
ký trong mỗi slot, `/usr/bin/sbk-edge-manager-config-lab`. Chế độ này yêu
cầu eMMC Horus, cấu hình Root archive, thư mục journal và descriptor thu
hồi. Launcher vẫn giữ các kiểm tra executable, chứng cứ boot và inode.
Launcher WAN và launcher OTA tranh cùng khóa
`/run/horus/ota/manager-owner.lock`, nên khi chạy chế độ WAN bench cần
chuyển giao quyền sở hữu Manager trước khi khởi động.

Issuer yêu cầu manifest của release đang boot khai đúng format
`sbk.config.network`, owner `manager.site`, processor `manager`, miền
đọc gồm schema 1 và 2 và miền ghi gồm schema 2. Release fallback cũng phải
khai và có reader cho cả schema 1 và 2. Chế độ COW chuẩn của Manager trong
bản dựng này bật khả năng đọc cả hai schema. Quyền ghi WAN vẫn qua Root lease
của entrypoint trên. Ảnh r21 đã phát hành khai chỉ schema 1 nên không đủ
điều kiện cấp lease cho phép ghi WAN schema 2.
Khi đóng đúng Manager đã bật tùy chọn đó, dùng `bundle-content
--wan-schema2` cho cả bản factory, B1 và A2 trước khi ký. Mặc định
`bundle-content` vẫn khai phạm vi đọc và ghi schema 1.

Mốc ghép ảnh cần đo rootfs từng slot, file `update.img`, layout flash và
`MemAvailable` tối thiểu khi chạy B1/A2 trên guest giới hạn 256 MiB.
Giữ hash các artifact dùng để kiểm. Sau khi đạt VMware mới dùng cùng
artifact trên Horus. Ca WAN cần nhánh đang active đã xác nhận có baseline
schema 2, net-agent và guard đúng namespace, Web có WAN API, client HTTPS
LAN xác minh CA/SAN, DHCP và VICI/IPsec. Đối chiếu branch ID, revision,
hash của cả hai store trước và sau lỗi, cùng IP/gateway/DNS và policy firewall
đang áp dụng. Web OTA r21 chỉ xuất API OTA. Tích hợp HTTPS WAN và provisioning
baseline trên cùng recipe là bước riêng cần kiểm qua launcher. Profile
headless hiện có nftables và iproute2. Cần đưa DHCP client có event hook
và strongSwan/VICI vào ảnh bench nếu dùng backend này để kiểm DHCP/IPsec.

Phép đo [checkpoint ghép ảnh](../../build/evidence/wan-nb-cohort-cp1-20261223/report.md)
cho thấy ba executable bổ sung vượt phần trống trên r22. Thay cách
đóng thêm tiến trình bằng tích hợp trong các tiến trình có sẵn:

Với hai cờ build Horus OTA và managed WAN, ảnh dùng chung
`sbk-edge-horus-web` và `sbk-edge-runtime-service`. Cấu hình OTA giữ
HTTPS/upload/install và redirect HTTP. Cấu hình WAN yêu cầu LAN, IPC
Runtime, network reader và WAN writer cùng cổng 443. Nó mở API Mạng và WAN
qua bộ kiểm xác thực, Origin, revision và CA/SAN của PL10.

Manifest launcher schema 2 bật `horus_wan_bundle: true` để kết hợp đúng
Web, Runtime, Manager ký và net-agent. Web giữ quyền bind cổng 443.
Runtime chế độ `--horus-wan-ports HARDWARE IPC` chỉ đọc và công bố snapshot
P3 từ Netlink. IPC dùng một peer Web được cấp quyền riêng và profile
256 MiB. Cấu hình WAN và OTA được chạy lần lượt bằng cùng các binary.
Chế độ OTA tiếp tục dùng polling, history và maintenance của Runtime.
Snapshot cổng của bài WAN dùng API capabilities v2. API Mạng giữ yêu cầu
`identity_verified` hiện có và nguồn IP/gateway/DNS là net-agent.

Công cụ offline `sbk-edge-config-branch-factory-lab --horus-wan-bench
FIXTURES MANAGER_STATE` xác thực network schema 2 rồi tạo store và registry
factory dưới UID/GID 1101. Lượt seed không tạo receipt đã áp mạng. Khi
active đã confirm boot, startup ConfigOwner có thể cấp
`factory_wan_baseline_sha256` trong file Root bảo vệ. Giá trị này là
SHA-256 của `network.json` trong generation factory. Chỉ nhánh được boot
chọn, chưa có phiên bản WAN confirmed, không có thao tác WAN trong
journal và khớp digest mới đi qua lượt áp baseline đầu tiên. ConfigOwner
chỉ đánh dấu confirmed sau receipt của hai participant và readback đúng
revision, đúng policy. Mọi bước vẫn qua lease Root có thể thu hồi.

CA và credential IPC/IPsec cấp riêng khi dựng môi trường bench. Tạo
journal root mode 0755 và thư mục theo ID nhánh hiện hành mode 0700
thuộc UID/GID Manager trên ext4. Không cài công cụ seed factory vào ảnh.
Backend kiểm WAN này yêu cầu cặp veth thuộc namespace đã pin. DHCP ARM64
dùng BusyBox có `CONFIG_UDHCPC` và `CONFIG_FEATURE_UDHCPC_ARPING` cho
tham số `-a250`, cùng hook và strongSwan/VICI của SDK Horus.

Đầu vào cho ảnh chung dùng nftables 1.0.9 bật `--with-json`, đúng phiên
bản parser net-agent xác minh. ELF dùng Jansson 2.14 liên kết tĩnh và
libmnl/libnftnl của SDK Horus. Đóng tệp thật `/usr/sbin/nft` thuộc root,
mode 0755, cùng các thư mục cha thuộc root và không cho nhóm hay người
dùng khác ghi. Launcher đối chiếu quy tắc chặn và các ngoại lệ loopback
từ JSON kernel trả về. Trên QEMU ARM64, bản 1.0.9 đã đọc lại khớp cả bảng
ban đầu và bảng có nhãn chủ sở hữu net-agent. Phép thử này dùng initramfs
riêng. Gate tích hợp vẫn cần xác nhận trên SquashFS đã ký, kèm cả luồng
DHCP/IPsec và rollback qua HTTPS trên bản sao đĩa B1 đã ổn định.

`tests/integration/horus_wan_provision.py` tạo manifest và khóa IPC
riêng trong `/run` cho bài kiểm WAN. Chạy sau khi có namespace WAN,
upstream, VICI và Web CA/SAN fixture, cùng ID nhánh lấy từ selection
của slot đã confirm. Bài kiểm cần truyền digest baseline từ báo cáo
đóng ảnh và UUID filesystem của archive đang mount. Helper lấy số phân
vùng và offset archive từ sysfs của eMMC đang mount. Launcher vẫn kiểm
lại identity boot, namespace, executable, socket, profile và quyền.
Chỉ journal theo nhánh nằm trên `/data`. Tệp TLS private và CURVE fixture
được giữ trong cây thử trên `/run` và dọn cùng namespace sau bài kiểm.

Kernel QEMU cho phép thử WAN cần veth, XFRM interface, IPv4 ESP, nhiều bảng
IPv4 và dấu conntrack để áp đủ policy. ConfigOwner chỉ cấp quyền ghi sau
khi net-agent xác nhận cả IP, route và policy của baseline. Ở lượt r24,
đã đọc config từ kernel LZ4 trong boot FIT của hai slot đã ký. Kernel
đích thiếu `CONFIG_VETH`, `CONFIG_XFRM_INTERFACE`, `CONFIG_INET_ESP` và
`CONFIG_IP_MULTIPLE_TABLES`. Bộ này chỉ có bằng chứng OTA/NB trên VMware
và chưa đủ điều kiện cho ca WAN trên Horus. Ảnh tiếp theo dùng trên Horus
cần đo lại boot FIT, rootfs, layout và RAM sau khi bổ sung kernel. Ca dùng
cổng vật lý còn cần adapter kiểm quyền sở hữu Ethernet và kiểm đọc lại
trên board. Hai việc đó cần đi cùng một bộ ký mới nếu nằm trong cùng lượt
nghiệm thu.

Để lặp bài VMware, clone đĩa B1 sau khi confirm, kiểm hash và dùng kernel
QEMU trong hồ sơ kiểm. Dùng credential riêng có SAN VP02 và cả hai dải
protected từ baseline đã ký. Client LAN có CA/SAN của IP thử và dùng
thư viện `http` Python trong đĩa fixture. Relay AF_PACKET tắt TX checksum
offload ở các đầu veth thử. Client tôn trọng hai request mỗi giây của
một phiên. Để peer upstream không trả DHCP rồi gửi một lần POST có
`If-Match` và `Idempotency-Key`. Đối chiếu revision 1 → 2 → 3 qua HTTPS,
IP/gateway/DNS sau phục hồi và hash binding, cấu hình của hai nhánh.
Khi xảy ra lỗi, log ghi revision đã lưu, revision đã xác nhận, trạng thái
journal và metadata XFRM không chứa khóa để phân biệt lỗi lưu và áp.

Hai bản sao B1 r24 liên tiếp ghi được `rolled_back` đúng nhánh qua HTTPS
với lỗi mất phản hồi DHCP trên QEMU. Các lượt trước từng ghi revision
phục hồi nhưng Web dừng khi net-agent đăng ký lại. Ca hồi quy reconnect
còn mở. [Kết quả và điểm cần xử lý](../../build/evidence/wan-nb-reuse-20261223/report.md).

Trên bộ ký r25, bài WAN dùng đĩa B1 đã confirm qua Root và đã replay
A2/B8. Kiểm hash đĩa, FIT và rootfs B trước khi boot bằng kernel fixture
QEMU. Lượt đầu Web restart trong giao dịch, eMMC và journal xác nhận
rollback nhưng cookie hết hiệu lực trước khi client đọc receipt. Sau
khi nhận HTTP 202, client thử xử lý 401 bằng đăng nhập lại rồi GET cùng
operation. Nó dùng cùng CA/SAN và chỉ gửi POST WAN một lần. Phép kiểm
riêng xác nhận chuỗi GET, đăng nhập, GET. Trên clone sạch r25, ca WAN
qua HTTPS đạt với revision 1 → 2 → 3 và giữ đúng cấu hình hai nhánh.
Lượt đạt không phát sinh 401. [Serial và hash](../../build/evidence/wan-nb-reuse-20261223/report.md#kiểm-lại-wan-trên-bộ-ký-r25).

### Phạm vi đề xuất cho Horus

1. Thêm các tùy chọn IPsec, routing và conntrack vào cấu hình kernel BSP
   của Horus. Đối chiếu mã driver và đích trong DTB, giữ ABI module đã
   dùng. Xác minh tính năng từ config đã trích trong boot FIT mới.
2. Nối adapter Ethernet vật lý trong net-agent và launcher, lấy vai trò
   WAN/LAN từ `hardware.json`. Giữ quyền ghi theo lease COW, kiểm danh
   tính cổng và chứng cứ IPsec trước khi mở Web ghi. Bổ sung hồi quy
   mất phiên net-agent trong lúc apply hoặc rollback.
3. Đóng và ký lại factory/B1/A2. Đo cả layout, `update.img` và RAM. Kiểm
   lại B1/A2, NB và ca WAN trên VMware trước khi thử IP của Horus qua
   HTTPS LAN bằng cùng bộ ký. Trên Horus đối chiếu route, DNS và hai
   hash nhánh sau lỗi DHCP. Phiên này chưa đổi BSP hay nạp board.
