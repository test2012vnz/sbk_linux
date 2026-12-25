# DHCP và SSH lab OK3562-C

Phạm vi bước 1 đã được người dùng **duyệt** ngày 08/12/2026.
Đây là bootstrap của image `sbk-dev` trên board thử OK3562-C BSP R2;
không phải policy WAN/LAN của sản phẩm. Source, config và script canonical
ở repository Windows; Ubuntu VM chỉ chạy build và kiểm trong build mirror.

## Cấu hình và quyền sở hữu

Input mẫu: [lab-network/example.json](../../../packaging/buildroot/board/sbk-edge-horus/lab-network/example.json).
Input lần build lab nằm tại `.cache/boards/sbk-edge-horus/lab-access/network.json`
và `client.pub` trong repo Windows. Đường dẫn được truyền bằng
`--lab-config` và `--lab-public-key`, không hard-code trong runner.
Hai input phải đi cùng nhau, chỉ chấp nhận cho profile `sbk-dev`.

```json
{
  "schema_version": 1,
  "mode": "lab-dhcp",
  "management_cidr": "192.168.3.0/24",
  "ports": [
    {"id": "ethernet-gbit", "interface": "eth0", "route_metric": 100},
    {"id": "ethernet-fast", "interface": "eth1", "route_metric": 200}
  ]
}
```

Renderer [lab_network.py](../../../tools/boards/sbk-edge-horus/lab_network.py)
kiểm schema/version, unknown/duplicate field, kích thước input, kiểu,
RFC1918 CIDR /16–/30, port ID/selector/metric duy nhất và public key
Ed25519 đúng wire format. Private key hoặc authorized_keys có options
không được dùng làm input. UUID connection suy từ ID logic ổn định;
đổi khóa client không đổi UUID hoặc hash policy mạng.

Một input sinh policy, keyfile NetworkManager và luật nftables.
Không khai báo thêm port count. NetworkManager là owner link/DHCP/DNS/
route; dùng DHCP client internal, timeout 30 giây/attempt, autoconnect
retries 3, IPv6 disabled cho connection lab, không fallback APIPA/static.
MAC được giữ nguyên. Metric 100 ưu tiên eth0; metric 200 cho eth1.
Cắm hai cổng cùng router không tạo bridge, NAT hoặc DHCP server.
`no-auto-default=*` tiếp tục chặn tự tạo profile cho interface khác.

Đây là lab hai cổng cùng subnet, không thay hardware.json/site config.
Khi tích hợp net-agent sản phẩm phải chuyển quyền trong maintenance;
không để bootstrap lab và owner sản phẩm cùng ghi policy mạng.

## Boot, persistent state và lỗi

| Thành phần | Hành vi thực tế |
| --- | --- |
| `sbk-lab-network.service` | Requires/After `sbk-data.service`, Before NetworkManager; timeout 20 giây |
| `lab-network-prepare.sh` | Chỉ seed directory connection rỗng; install root:root 0600 và atomic rename |
| `/data/os/network-manager/system-connections` | State persistent; marker `.sbk-lab-policy` nhận diện policy đã seed |
| `/run/sbk-edge-lab/network-ready` | Chỉ tồn tại khi state khớp policy; mất khi boot lại |
| `lab-provision-key.sh` | Cấp public authorization riêng sau khi kiểm auth state; không sửa password/user key |
| `lab-ssh-listen.sh` | Kiểm UUID active và IPv4 nằm trong management CIDR; ghi file listen atomic dưới `/run` |
| NM dispatcher `90-sbk-lab-ssh` | Event up/down/dhcp4-change/reapply chạy helper, timeout 25 giây, yêu cầu reload-or-restart SSH không chờ job |

Seed lặp lại không đổi nội dung. NM timestamp được bỏ qua khi đối chiếu;
mọi thay đổi khác hoặc connection người dùng có sẵn đều được giữ lại,
báo maintenance và không cấp remote binding lab. Owner/mode/symlink sai
bị từ chối. Lỗi lab network không nằm trong dependency của console getty/
enrollment; không làm mất kênh console để xử lý.

Đổi CIDR, metric hoặc danh sách port sau khi đã seed **không tự migration**.
Cần maintenance/reconcile các connection persistent, kiểm profile/marker
và recovery qua console trước apply. Không xóa cả `/data` để đổi mạng.
Tương tự, key rotation gặp public lab authorization khác sẽ dừng SSH
pre-start và yêu cầu maintenance, không tự ghi đè key trên thiết bị.

## SSH và firewall

- `/var/empty` root:root 0755 được tạo trước chụp var-template; vì boot
  dùng `/var` tmpfs, chỉ có directory trong ext4 gốc là chưa đủ.
- BusyBox có `groups`, `flock`, `timeout`; giữ UID/GID sbk-maint 1104,
  không thêm sudo/root login hoặc quyền đọc toàn bộ journal.
- SSH key-only, AllowUsers sbk-maint; password/root/forwarding tắt.
  Loopback luôn có; remote listen chỉ thêm IPv4 active của profile lab
  đúng UUID và thuộc management CIDR. Lỗi truy vấn NM chỉ giữ loopback.
- Public lab key có `from="CIDR",restrict,pty`, được lưu riêng tại
  `/data/os/console-auth/lab-authorized_keys`, root:root 0644, dưới parent
  root-owned. Đây là refinement của kế hoạch: root không đọc/ghi đua với
  file authorized_keys do user sở hữu. File cũ
  `/data/maintenance/authorized_keys` vẫn được sshd chấp nhận và giữ nguyên.
- nftables giữ input/forward default-drop. Chỉ cho DHCP reply UDP67→68
  trên các port lab, và TCP22 từ management CIDR trên các port đó.
  Binding SSH và firewall đều được suy từ cùng input. Luật established/
  related giữ session đang tồn tại; key và source policy vẫn áp dụng khi
  thiết lập connection mới.
- Host identity ở `/data/os/ssh` được giữ qua rootfs update. Helper chỉ
  xuất **public** host key tại `/run/sbk-edge-lab/ssh_host_ed25519_key.pub`
  và in fingerprint lên COM9; private host/client key không vào log/image.

Khóa client lab riêng của lượt này nằm ngoài repo tại
`%USERPROFILE%\.ssh\sbk_ok3562_lab_ed25519`, ACL giới hạn người dùng Windows.
Fingerprint public client:
`SHA256:VX8xSNZlzRZ02I4A6OPqDBX6K92ixoPQ9pjwvSbdjco`.
Không nhầm fingerprint **client** này với **host key** phải kiểm trên COM9.

## Build và quản lý artifact

Dùng [quy trình build](build-image.md) và [SDK/config](sdk-config.md).
Bổ sung hai cờ sau vào `run-sbk-build.sh` khi build image lab:

```sh
--lab-config /mnt/hgfs/sbk_ok3562_repo/.cache/boards/sbk-edge-horus/lab-access/network.json \
--lab-public-key /mnt/hgfs/sbk_ok3562_repo/.cache/boards/sbk-edge-horus/lab-access/client.pub
```

Không truyền private key. Candidate overlay được render trong scratch
rồi freeze; snapshot chứa input public, policy/keyfile/firewall sinh ra,
source renderer và hash. Retry thay overlay/hook cần `--refresh-profile`;
không dùng refresh để đổi package/toolchain/ABI. Không bỏ lab input khỏi
work directory đã provision để vô tình quay về profile khác.

Full build xuất cùng lượt `update.img`, `rootfs.img`, SDK, cấu hình/license,
`rootfs-flash.json`, manifest và SHA256SUMS. Runner kiểm rootfs riêng trùng
byte với rootfs trong rockdev trước publish. Rootfs-only tiếp tục có guard
base đã verify, kernel/layout và tám component được bảo toàn.

Artifact bàn giao: `build/boards/ok3562-c/artifacts/b2-sbk-net-02/`.
Chỉ dùng sau khi receipt kiểm đạt; xem checkpoint bên dưới để biết trạng
thái thực tế. `update.img` có userdata khởi tạo; để giữ mật khẩu, identity
và cấu hình hiện có, dùng **rootfs.img riêng** theo `rootfs-flash.json` và
[hướng dẫn nạp rootfs](console-lab-rootfs.md). Không Upgrade Firmware/Erase.
Đối chiếu partition table hiện tại trong Loader trước ghi rootfs;
layout R2 lab rootfs bắt đầu LBA `0x78000`, PARTUUID
`614e0000-0000-4b53-8000-1d28000054a9`. Không coi địa chỉ này là layout
cho board sản phẩm hoặc flash 256 MB.

Build `b2-sbk-net-02` đã hoàn tất. Windows đọc lại SHA256SUMS cho cả sáu
artifact đạt; kernel.config trùng b2-sbk-full-01 đang chạy trên board.
Manifest vẫn ghi `application_integrated=false`, `production_admission=false`.

| Artifact | Dung lượng byte | SHA-256 |
| --- | ---: | --- |
| `rootfs.img` | 135266304 (129 MiB) | `11b84dc7ec960731c4c5d294c62a98abac29bf2a3c2ddc4d34e4e3fdf7cb6945` |
| `update.img` | 511752778 | `b98b29ff699f36fb164e060eacafe50ff1def419f67f75226065e94bfd190754` |
| `application-sdk.tar.gz` | 242557204 | `db7b1e752ed21ea38d1b4a59c35547f8f4ee58e52ccddff2aa649bba514aa0ee` |

129 MiB là kích thước file rootfs lab, chưa bao gồm boot/slot/data/staging
và không chứng minh hệ thống phù hợp flash 256 MB.

## Kiểm thử và giới hạn

CP1: 7/7 renderer tests và 26/26 runner/hook/guard tests đã đạt; log ở
`build/boards/ok3562-c/artifacts/b2-network-checkpoint/`.
Verifier ARM kiểm snapshot, ELF/dependency closure, SDK C++20, crypto/TLS,
SSH config, boot/auth utilities, seed lặp, bảo toàn config/user key và
daemon thực trên `/var` seed như boot. Đối chứng thiếu `/var/empty` phải
exit255; có directory phải listen. Không suy sshd -T thành daemon pass.

`check_lab_dhcp.py` chạy trong user/PID/mount/network namespaces riêng,
ghim namespace identity trước thao tác ip/nft, assert chỉ có loopback lúc
khởi tạo. Router fixture/DHCP server chỉ tồn tại trong namespace thử.
QEMU user-mode không hỗ trợ đủ generic/netfilter netlink của target:
packet fixture dùng **host NM 1.36.6/native nft**, keyfile của image,
ARM nmcli/helpers/sshd. Đây không phải kiểm target NM 1.32.2/ARM nft.
Kết quả và log từng lần ở `checks/`, receipt tổng ở
`lab-network-verification.json`. Không thay mạng/firewall Windows/VM host.

Verifier ARM/SDK trên net02 đã đạt, evidence `checks/sbk-ayp0nd3c/`.
Packet fixture trên đúng rootfs net02 cũng đã đạt tại `checks/dhcp-jn0d9xim/`:
hai lease, route metric, renew, carrier reconnect, DHCP absent không fallback,
SSH binding/source allow-deny và bootstrap sau NM lifecycle. Các địa chỉ
192.168.3.2/.3 trong report là lease của **fixture**, không phải IP board thật.
Archive 57 file cấu hình, gồm sáu file generated, đã đối chiếu lại bằng
renderer từ đúng input public Windows; `generated-input-verification.json`
lưu kết quả. `windows-verification.json` lưu checksum và delta test harness:
14/15 frozen tool files khớp source hiện tại; riêng packet checker được sửa
sau build để đọc hash component rootfs cho cả gói tổng/rootfs-only. Bản
checker thực thi được freeze riêng trong evidence packet; không thay image
hoặc sửa snapshot build gốc để che khác biệt.

Checkpoint artifact CP2 đạt; board smoke DHCP/SSH đạt, eth1 lên100Mbps sau
đổi dây. Board acceptance bước1 còn lifecycle/two-port và kiểm ổn định dài hơn.
Các verifier/test namespaces đã kết thúc và scratch tự dọn; giữ build/cache
đang dùng cùng artifact/evidence. Không chạy full C++/sanitizer matrix vì
đợt này chỉ đổi packaging/runtime image lab. Chưa commit hoặc chạy CI.

Đã có kiểm SSH/session và board chạy bản sửa như mục kết quả target bên dưới.
Reboot với hai cáp đồng thời đã kiểm ở checkpoint log11:56 bên dưới.
DHCP renew thật và bài tải lâu dài chưa kiểm.
Giới hạn flash 256 MB và backend eMMC/NAND vẫn ở bước 2–3 chưa triển khai.

## Kết quả board thật ngày 08/12/2026

Người dùng tự nạp và boot, cung cấp log COM9 cùng public host key.
Agent đối chiếu Ed25519 fingerprint
`SHA256:+TfaFJHiCr1VzWsh56CDH8mkjdWV1Nj/u/ahCX+xr6c`, pin key ở
`build/boards/ok3562-c/board-known-hosts`, StrictHostKeyChecking=yes.
SSH từ Windows192.168.3.102 tới eth1 192.168.3.100 đã thành công bằng
client lab, UID/GID1104. Release đọc thật là `b2-sbk-net-02`, policy hash
khớp artifact. PTY được cấp; một khóa ngẫu nhiên sai bị từ chối publickey.
Khóa âm được tạo ngoài repo và dọn ngay sau thử.

| Mục | Kết quả thực |
| --- | --- |
| DHCP từng cổng | Log COM9: eth0 có .103; sau đổi cáp eth0 down, eth1 nhận .100/24. Agent đọc lease eth1 từ NM, DHCP server/gateway .1, metric200 |
| SSH binding/event | File runtime chỉ listen remote .100; systemd ghi ExecReload thành công sau đổi cáp, sshd đang chạy |
| Services | sbk-data, sbk-lab-network, NetworkManager, nftables, sshd active; systemctl --failed có0 unit |
| Privsep/groups | /var/empty và template root:root0755; groups chạy được |
| Mount | / ext4 ro; /data ext4 rw,nosuid,nodev,noexec; /var tmpfs32MiB, /run16MiB |
| Link eth1 | Autoneg on, hỗ trợ10/100, hiện10Mbps Full; COM9 ghi100Mbps Up/Down nhiều lần trước khi lên10 |
| Theo dõi eth1 | Sáu mẫu trong30s: carrier_changes14 không tăng, rx_errors/tx_errors0; ping router5/5, mất0% |

Evidence tại artifact net02: `board-check-01.log`, `board-link-01.log`,
`board-wrong-key.log`, `board-pty.log`, `board-verification.json`.
Tốc độ10 chỉ là trạng thái quan sát được; không coi đoạn30s là nghiệm thu
ổn định hoặc suy nguyên nhân từ việc có DHCP. Chưa sửa PHY/clock/DTS hoặc
ép tốc độ. Sau khi user chỉ đổi dây tốt, giữ eth1 và cổng router,
agent SSH đo lại: **100Mbps Full Duplex**, autoneg on, IP .100 và metric200
giữ nguyên. Sáu mẫu30s carrier_changes16 không tăng, RX/TX errors0,
ping router5/5, failed0. Counter tăng14→16 giữa hai lượt phù hợp một lần
rút/cắm dây; không có thay đổi trong cửa sổ đo mới. Evidence
`board-cable-02.log`. Kết quả nghiêng về dây cũ/tiếp xúc đầu cắm, chưa phân
biệt chắc hai nguyên nhân đó và chưa là bài tải độ bền. Eth1 PHY hỗ trợ10/100,
100Mbps là tốc độ tối đa được target báo; eth0 hỗ trợ10/100/1000.
Nếu tái diễn với dây tốt, thử router port khác rồi đối chiếu eth0/eth1 trên
cùng dây/port trước khi đề xuất scope driver/hardware.

PCIe timeout và journal rotation trong log là các mục riêng; chưa có bằng
chứng chúng gây link flap Ethernet. Không tự sửa kernel/DTS từ log này.
Ettool đọc một số netlink thuộc tính bị hạn chế với sbk-maint; speed/duplex
và carrier đã đọc được qua cả ethtool/sysfs, không nâng quyền.

Board lab đo940MiB RAM usable, không phải bài tải RAM256MiB. SSH command
session/PTY remote-command có HOME=/home/sbk-maint; console login shell
trước đó dùng profile HOME=/data/maintenance. Không nhận hai loại session
có cùng startup shell behavior. Không đổi account/credential trong lượt kiểm.

## Rà log11:56 và kiểm hai cáp sau RESET — 08/12/2026

File user `log.txt.txt` mới72840 byte, SHA256
`a0934928def3ecf25320f5cd0f6d043b903dc917e4a5ad260dac9025c498f77f`.
Lưu bản đọc tại artifact net02 `console-dual-reboot-03.log`. Log cũ trong
[review07/12](boot-log-review.md) là checkpoint khác, không dùng kết luận
boot emergency cũ cho bản này. Lượt này chỉ đọc log/SSH và cập nhật
docs/evidence; không sửa source/config hoặc build/nạp lại.

Agent đã SSH riêng vào **cả .103 và .100** bằng host key/client key đã pin
sau lần RESET vật lý của người dùng. Release vẫn net02, fingerprint host
không đổi; không enrollment lại trong log. NetworkManager có hai connection
active, DHCP server .1, lease86400s, profile UUID giữ nguyên.

| Cổng | IPv4 | Link full duplex | Default route metric |
| --- | --- | --- | ---: |
| eth0 | 192.168.3.103/24 | 1000Mbps | 100 |
| eth1 | 192.168.3.100/24 | 100Mbps | 200 |

`ip route get 192.168.3.1` chọn eth0/.103 đúng priority. SSH listen cả hai
IPv4; services data/labnetwork/NM/nft/sshd active, failed0. Hai cổng có
carrier_changes2 giữ nguyên qua sáu mẫu30s, RX/TX errors0. Ping router
bind từng interface đều3/3. Root vẫn ro, /data rw, host identity và network
state persistent dùng lại. Đây là smoke sau reset với hai NIC, chưa là
bài endurance/target lease renew hoặc network security acceptance toàn bộ.
Evidence `board-dual-reboot-03.log`, `board-eth1-reboot-03.log` và report.

### Lỗi/cảnh báo còn lại và ảnh hưởng

| Nhóm | Bằng chứng trong log mới | Nhận xét/phạm vi tiếp theo |
| --- | --- | --- |
| PCIe | invalid prsnt-gpios/resource; failed to initialize host tại12,46s | Peripheral chưa lên; nếu không dùng cần profile disable đúng live DT/fixup U-Boot. Chưa chứng minh ảnh hưởng Ethernet |
| Camera/touch/display/media | OV5645/Goodix I2C lỗi, graph CIF thiếu sensor, DSI panel và clock/devfreq MPP lỗi | Đối chiếu inventory headless, tắt đúng node/package không dùng sau duyệt; không tắt provider/shared clock hàng loạt |
| RTC | PCF8563@51 probe lỗi; RX8010@32 đăng ký rtc0 và set giờ | Cần chốt RTC theo revision để bỏ node không hiện diện; không kết luận RTC toàn board hỏng |
| Wi-Fi | regulatory.db không có | Nếu dùng Wi-Fi phải provision database/country policy; nếu không dùng thì loại capability trong profile được duyệt |
| systemd sandbox | BPF/cgroup firewall unsupported, banner -SECCOMP; autofs4 module alias lookup lỗi | Không có failed unit; nftables đã active riêng. Chưa nhận các policy BPF/seccomp là đã được bảo vệ |
| U-Boot | PLL lock timeout pll_id3, baseparameter missing; nhánh Android lỗi rồi FIT hash OK | Chưa chặn boot Linux. PLL thuộc audit bootloader/clock riêng, không tự patch từ rootfs hoặc suy ra lỗi PHY |
| /data journal | EXT4 recovery complete rồi mount được | Phù hợp boot sau RESET không shutdown sạch; chưa thấy bằng chứng filesystem corruption. Cần shutdown/reboot quản trị có kiểm soát cho sản phẩm |

Không thấy pre-init failed, emergency, panic/Oops hoặc cảnh báo executable
config cũ trong log mới. Login console không còn lỗi groups. Log có prompt
getty và SSH thực xác nhận boot dùng được; chưa nhận mọi peripheral đạt.
Các cấu hình kernel/DTS/bootloader/headless ngoài scope mạng vẫn cần kế
hoạch và duyệt riêng. Không cần build lại chỉ vì thấy các chữ failed này.

Lệnh reboot trên target được xác minh là symlink tới systemctl, không phải
thiếu executable. Tài khoản sbk-maint vẫn UID1104/quyền thường; lượt này
không thử reboot đặc quyền, mở root hoặc thêm admin. Thông báo trước đó
Failed to talk to init daemon chưa đủ để coi toàn bộ init bị lỗi.

## Sau khi nạp rootfs: xác minh và kết nối

### Nạp bằng RKDevTool trên Windows

1. Cấp nguồn board; nối cổng **TYPE-C0/OTG** với Windows bằng cáp USB data.
   COM9 là console serial để xem log, không phải đường ghi image.
2. Giữ nút **VOL+ / RECOVERY (K1)** trong cụm VOL+, VOL−, MENU, ESC,
   nhấn/thả **RESET (K6)**, đợi khoảng hai giây rồi thả VOL+.
   Không dùng nút MASKROM K5 cho thao tác này.
   RKDevTool phải báo **Found One LOADER Device**. Nếu chỉ thấy
   MASKROM, không tiếp tục quy trình đọc/nạp một phân vùng này.
3. Chọn tab **Download Image**, bấm **Dev Partition/Device Partition Table**
   để đọc bảng phân vùng của board. Kiểm dòng `rootfs`, offset R2
   `0x00078000` (hex, đơn vị sector 512 byte). Nếu bảng khác tham chiếu hoặc
   không đọc được, dừng để kiểm tra; không dùng preset địa chỉ trong tool.
4. Bỏ tick toàn bộ dòng rồi chỉ tick `rootfs`. Chọn file
   `E:\NamNN\sbk_linux\build\boards\ok3562-c\artifacts\b2-sbk-net-02\rootfs.img`.
   Không chọn `update.img` vào dòng này; không tick loader/parameter/boot/
   recovery/oem/userdata hoặc đổi partition table.
5. Kiểm lần cuối chỉ có rootfs được chọn; bấm **Run** trong tab Download
   Image. Chờ log nạp thành công rồi mới reset/power cycle nếu tool chưa
   tự reboot. Không dùng tab Upgrade Firmware hoặc EraseFlash.
6. Mở COM9 115200 8N1, flow control off; đăng nhập `sbk-maint` bằng mật khẩu
   console đã đặt. Cắm LAN vào router có DHCP rồi chạy checklist dưới đây.

Tham chiếu Forlinx User's Manual V1.0: trang PDF10 có bảng eMMC; PDF79–80
có thao tác RECOVERY/RESET, TYPE-C0 và hình tab Download Image/nút Run/
Dev Partition. Hình minh họa tool dùng bảng khác; **không sao chép địa chỉ
trong hình**, dùng bảng thật của board và parameter R2 đã đối chiếu.

Ký hiệu nút đã đối chiếu trang 10 schematic carrier OK3562-C V1.1:
K1 là V+/RECOVERY, K5 là MASKROM, K6 là RESET. DXF TopOverlay có cả
nhãn VOL+ và RECOVERY cạnh cùng cụm phím; không cần tìm một nút Recovery
riêng ngoài VOL+.

Trên COM9 chạy bằng sbk-maint hiện có:

```sh
cat /etc/sbk-edge/image-release.json
ip -4 addr show eth0
ip -4 addr show eth1
ssh-keygen -lf /run/sbk-edge-lab/ssh_host_ed25519_key.pub
cat /run/sbk-edge-lab/ssh_host_ed25519_key.pub
systemctl --failed --no-pager
```

IP và **public** host key lấy qua COM9 là kênh tin cậy. Agent đối chiếu
fingerprint, ghi known_hosts riêng (có thể dùng HostKeyAlias ổn định),
rồi SSH Windows với `IdentitiesOnly=yes`, `BatchMode=yes`,
`StrictHostKeyChecking=yes`, timeout hữu hạn. Không tắt host-key check
hoặc tự chấp nhận key thay đổi. Không gửi password/private key qua chat.

Kiểm chỉ đọc: id/pwd/release, IP/routes/NM/ethtool, services, mount,
df/free/uptime theo quyền sbk-maint. Không tự cấp sudo/journal/root.
Kiểm từng cổng, cả hai cổng, rút/cắm, reboot persistence và đúng key/source
phải ghi evidence target riêng; giữ kết quả host/namespace tách biệt.
