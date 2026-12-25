# Kế hoạch sửa DHCP hai cổng và SSH lab OK3562-C

Ngày 08/12/2026. Trạng thái: **bước 1 đã duyệt; artifact đạt, board đã boot,
DHCP từng cổng và SSH key/session đã kiểm; eth1 lên100Mbps sau đổi dây,
hai cáp đồng thời/identity/network state sau RESET đã kiểm; còn renew,
độ bền và source filtering target**.
[Hành vi đã triển khai, vận hành và giới hạn](lab-network-ssh.md).
[Kế hoạch tổng hợp lab và storage 256 MB](implementation-roadmap.md).
Người dùng yêu cầu gộp sửa mạng, SSH, sau đó agent tự SSH từ Windows
kiểm tra board. Router/switch có DHCP; Windows và board cắm cùng router.

## Bằng chứng và mục tiêu

- Board đang chạy b2-sbk-full-01, sbk-maint UID/GID 1104, HOME đúng
  /data/maintenance; console login đã kiểm thật.
- eth0/eth1 chưa có inet/inet6. Image đang no-auto-default=* và chưa có
  DHCP profile được provision. NetworkManager 1.32.2 đã chạy.
- eth0 từng link 1 Gbps. Sau đổi cáp eth1 dao động 100/10 Mbps; chưa đủ
  bằng chứng sửa PHY/DTS, không ép tốc độ để che lỗi.
- SSH host-key pre-start thành công, daemon thoát 255. Board thiếu
  /var/empty do /var tmpfs seed từ template chụp trước mkusers.
  [Đối chứng ARM và kế hoạch ban đầu](console-lab-rootfs.md#bench-consoleip-và-lỗi-ssh--08122026).
- Windows Ethernet: 192.168.3.102/24, router 192.168.3.1. Wi-Fi và VMnet
  là các mạng khác, không dùng chúng làm management LAN của board.

Đầu ra: cắm từng cổng lab vào router có DHCP sẽ tự xin IPv4; hai cổng
có thể hoạt động đồng thời theo policy rõ ràng; agent SSH bằng khóa riêng
từ Windows để kiểm board. Không tự nhận đây là topology WAN/LAN sản phẩm.

Ràng buộc bổ sung: storage đích tối đa 256 MB, loại flash chưa chốt.
[Ngân sách flash/backend](flash-256mb-budget.md) tách khỏi RAM 256 MiB.
Bring-up IP/SSH trên OK3562-C R2 không chứng minh image vừa flash 256 MB;
không tự thay GPT/kernel/filesystem hoặc repartition board trong scope
mạng này. Audit/chốt layout nhỏ và migration là bước riêng cần duyệt.

## Cấu hình lab, một owner mạng

1. Giữ NetworkManager là backend duy nhất; chọn DHCP client internal của
   đúng bản 1.32.2, không khởi chạy thêm udhcpc/dhclient độc lập.
2. Có một input cấu hình lab version/schema, danh sách port ID/selector
   interface, route metric và management CIDR. Dùng eth0/eth1 đã nhận
   diện trên board này; số cổng suy từ danh sách. Render profile NM và
   luật firewall từ cùng input, không giữ thêm count/danh sách riêng
   trong service. Script không hard-code subnet hoặc thông tin máy host.
3. Mỗi port có profile DHCP IPv4, autoconnect, ID/UUID ổn định; metric
   đề nghị eth0=100, eth1=200 trong dữ liệu cấu hình. Khi cả hai cùng có
   gateway, ưu tiên eth0; không bridge/NAT, không bật forwarding hoặc
   DHCP server. Có timeout/retry hữu hạn theo attempt và cơ chế reconnect.
   Không tự đặt IP tĩnh/APIPA khi không nhận lease.
4. Chỉ seeding mặc định khi state lab phù hợp/chưa có cấu hình người dùng.
   Kiểm owner/mode/symlink, ghi atomic và idempotent; profile persistent
   root:root 0600 tại /data/os/network-manager/system-connections.
   Không ghi đè/xóa connection hoặc reset no-auto-default state đã có.
   Nếu có cấu hình khác/conflict, giữ lại và báo cần maintenance, không
   tự thay topology bằng DHCP. Bootstrap phải chạy trước NetworkManager,
   trong unit lab riêng Requires/After sbk-data.service. Lỗi cấu hình mạng
   không được làm mất console enrollment/getty; chỉ chặn chức năng mạng/
   truy cập phụ thuộc. Đổi policy đã seed cần maintenance/reconcile rõ ràng.
5. no-auto-default vẫn chặn interface ngoài allowlist; chỉ profile lab
   được cấp mới tự xin DHCP. Đây là bootstrap của image sbk-dev, không
   thay hardware.json hoặc site config do Manager/net-agent sở hữu.
   Tích hợp sản phẩm phải tắt/bootstrap hoặc chuyển quyền có kiểm soát;
   không chạy hai owner cấu hình mạng.
6. nftables cho DHCP reply UDP 67 -> 68 trên đúng port lab; output client
   đi qua policy hiện có. Luật SSH chỉ trên port lab, nguồn management
   CIDR 192.168.3.0/24 lấy từ input local. Giữ default-drop inbound và
   forwarding, không mở SSH trên Wi-Fi/USB/WAN khác. DHCP/firewall phải
   kiểm bằng gói tin thực, không suy chỉ từ file config.
7. IPv6 RA/autoconf ngoài loopback giữ theo policy hiện tại; đợt này kiểm
   DHCPv4. Kiểm nhận lease, renew, rút/cắm lại, từng cổng và cả hai cùng
   router; phân biệt link flap vật lý với lỗi xin IP/routing.

## SSH và quyền truy cập của agent

- Tạo /var/empty rỗng đúng root:root 0755 trước chụp var-template. Không
  đổi privsep/chroot hoặc nới permission OpenSSH.
- Bật BusyBox CONFIG_GROUPS=y, giữ UID/GID, không thêm sudo/root login
  hoặc tự cấp quyền đọc toàn bộ journal.
- SSH tiếp tục key-only, AllowUsers sbk-maint; password/root login tắt.
  Bổ sung listen theo IPv4 đang active của các port lab được phép.
  NetworkManager event up/down/dhcp4-change cập nhật cấu hình listen dưới
  /run và điều phối reload/restart có kiểm soát; không giữ IP cũ hoặc mở
  rộng binding sang interface khác. Source CIDR vẫn bị firewall giới hạn.
- Sinh khóa SSH riêng cho board lab trên Windows, tách key VM và release.
  Private key chỉ trong thư mục .ssh của người dùng Windows với ACL phù
  hợp, không vào source, image, log hoặc archive bàn giao.
- Public key là input provisioning lab, được kiểm thuật toán/fingerprint
  và snapshot cùng bằng chứng build. Khi triển khai, dùng public authorization
  root-owned riêng tại /data/os/console-auth/lab-authorized_keys, được sshd
  chấp nhận song song /data/maintenance/authorized_keys; không thay key
  đã có hoặc reset mật khẩu console. Có hạn chế forwarding/agent và
  source mạng lab. Lab provisioning được khai báo rõ, không là default
  credential cho sản phẩm.
- Công bố public host-key fingerprint trên kênh console lab tin cậy/
  public diagnostic. Agent đối chiếu qua COM9/log console trước khi ghi
  known_hosts, sau đó dùng StrictHostKeyChecking=yes; không bỏ kiểm host
  key hoặc tự chấp nhận key thay đổi.
- Account enrollment hiện tại được giữ. Nếu nạp mới userdata thì vẫn
  cần hoàn tất enrollment console; rootfs update bảo toàn credential
  hiện có. Không yêu cầu người dùng gửi password/private key qua chat.

## Phạm vi tệp/component dự kiến

| Thành phần | Tệp/thư mục |
| --- | --- |
| Input/schema và mẫu cấu hình lab | packaging/buildroot/board/sbk-edge-horus/lab-network/ hoặc input local được snapshot bởi runner |
| Hook /var và file mode | packaging/buildroot/board/sbk-edge-horus/post-build.sh; post-fakeroot.sh nếu cần kiểm metadata |
| Applet groups | packaging/buildroot/board/sbk-edge-horus/busybox.fragment |
| Bootstrap/data lifecycle | unit/helper lab-network/provisioning riêng phụ thuộc sbk-data; prepare-data.sh nếu cần chuẩn bị directory |
| DHCP/NM events | overlay/etc/NetworkManager/conf.d/, dispatcher.d/ và keyfile template |
| SSH network binding/public fingerprint | overlay/etc/ssh/sshd_config; sshd.service.d/; ssh-host-keys.sh và helper listen trong /run |
| Firewall | overlay/etc/nftables.conf hoặc file được render từ cùng lab input |
| Build inputs/freeze/export | tools/boards/sbk-edge-horus/build_bsp.py, build_sbk.py, run-sbk-build.sh; lock guard chỉ nếu cần theo delta |
| Regression/evidence | tools/boards/sbk-edge-horus/test_build_sbk.py, runtime_checks.py, verify_sbk.py và test lab network riêng |
| Technical doc/session | docs/boards/sbk-edge-horus/ và SESSION.md |

Đường overlay tương đối với packaging/buildroot/board/sbk-edge-horus/.
Không đổi business logic C++, dependency pin, toolchain/ABI, kernel/DTS,
GPT, slot/OTA hoặc cấu hình mạng Windows/VM host.

## Checkpoint và nghiệm thu

1. CP1: schema/input sai, duplicate selector/ID, subnet/metric không hợp
   lệ; seeding lặp, state có sẵn, mode/symlink và fail-closed; renderer/
   firewall syntax; hook có /var/empty; không làm lộ private key.
2. CP2: đúng rootfs ARM, /var được seed như boot. Thiếu privsep directory
   phải tái hiện lỗi; bản sửa daemon phải listen và dừng/cleanup đúng.
   Kiểm binding/source allowlist, không chỉ sshd -T trên ext4 nguyên bản.
3. DHCP integration trong mạng ảo/namespace riêng có DHCP fixture:
   từng port, cả hai port, lease renew, carrier reconnect, router absent,
   route metric và config người dùng được giữ. Ghi rõ giới hạn của
   user-mode/QEMU; không suy thành HIL PHY/driver.
4. Build/xuất rootfs sửa và update.img tổng, SDK/config/evidence/hash
   theo scope; kiểm RKFW/FIT/ext4/ELF/SDK/crypto/TLS/SSH và đọc lại Windows
   phù hợp. Dùng lại kết quả không bị delta ảnh hưởng, không full app
   CTest/ASan/TSan chỉ vì sửa image lab.
5. Board: xác nhận release mới, IP/lease từng port, route/gateway,
   reconnect/reboot persistence, không FAILED unit; từ Windows SSH bằng
   key đúng, source ngoài allowlist/key sai bị từ chối. Kiểm nmcli/ip/
   ethtool, mount/read-only, df/free/uptime và service status theo quyền.
   Log hệ thống cần quyền chưa cấp sẽ được ghi nhận, không tự nâng root.

## Đưa bản sửa lên board và tự SSH

Board hiện chưa có IP, sshd bị lỗi và sbk-maint không có root; chưa có
kênh quản trị để hoàn tất sửa privsep/firewall/service trực tiếp trên board.
Cần nạp bản rootfs sửa hoặc maintenance/recovery đã được cấp. Giữ cách
nạp RKDevTool của người dùng;
chưa tự flash/erase. Chỉ nạp rootfs để giữ userdata/host key/password.
Gói tổng vẫn có thể chứa userdata khởi tạo, không mặc định dùng nó để
bảo toàn dữ liệu. Nếu muốn agent tự nạp thì cần ủy quyền riêng rõ ràng.

Sau khi board boot bản sửa, agent lấy IP/fingerprint qua console tin cậy,
tự SSH từ Windows với timeout/retry có giới hạn, chạy kiểm chỉ đọc và
báo kết quả thực tế. Không đổi route/firewall Windows, không scan mạng
không giới hạn và không gửi credential tới dịch vụ khác.

Tất cả source/config/script canonical ở repo Windows; VM chỉ giữ build
mirror/cache và chạy kiểm. Scope gộp SSH + groups + DHCP hai cổng + truy
cập SSH LAN đã được người dùng **duyệt bước 1** theo AGENTS.md. Chưa nạp
board hoặc nhận nghiệm thu target; trạng thái chi tiết trong technical doc.
