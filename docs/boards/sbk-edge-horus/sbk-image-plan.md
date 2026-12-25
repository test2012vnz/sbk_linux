# Đề xuất image SBK cho OK3562-C

Ngày 07/12/2026. **B2.1 đã build/kiểm file và SDK đạt; chưa kiểm boot board.
B2.2/B3 chưa được duyệt.** [Evidence B2.1](b2-checkpoint.md).
Config và kết quả thực tế theo [tài liệu build SBK](sbk-image-build.md).
Kế thừa [image nền B1 đã kiểm trên file](b1-checkpoint.md),
[quyết định công nghệ](../../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#19-lựa-chọn-công-nghệ-lõi)
và [quy trình SDK](sdk-config.md). Windows giữ source, config, recipe và
artifact bàn giao. VM Ubuntu chỉ giữ cây thực thi build, output trung gian và cache.

## Mục tiêu và các mốc

Tạo image chạy dịch vụ nền, quản trị bằng Web qua mạng. Giả định chưa cần
màn hình hoặc trình duyệt trên board. Các capability bổ sung bật theo inventory
đã xác minh. Chốt giả định này trước khi loại package phục vụ màn hình nếu
yêu cầu sản phẩm thay đổi.

| Mốc đề xuất | Đầu ra | Điều kiện hoàn thành |
| --- | --- | --- |
| B2.1 Nền hệ điều hành SBK | Rootfs headless, systemd, mạng/thời gian, thư viện phù hợp SBK, SDK từ cùng build; giữ boot chain và layout R2 | Build và kiểm file/ABI đạt, manifest package và license có đủ; boot bench ghi riêng khi được phép |
| B2.2 Tích hợp ứng dụng | Đóng gói executable thực sự có trong repo, cấu hình owner và service, profile OK3562-C theo inventory | Cross-build/link, lifecycle và luồng ứng dụng trên target đạt theo phạm vi đã duyệt |
| B3 Cập nhật hệ thống | Boot/rootfs A/B, RAUC, boot trial/confirm/rollback và recovery | Có bootloader tích hợp được, thiết kế layout đã chốt và evidence reboot/fault trên target |

Phạm vi nên duyệt trước là **B2.1**. Không đổi production guard hoặc mở quyền
ghi slot để hoàn thành bước nền hệ điều hành. Tên development/release của
image và CMake variant `development`/`production` là hai lựa chọn độc lập.

## Cấu hình nền đề nghị

| Thành phần | Chọn cho B2.1 | Ghi chú |
| --- | --- | --- |
| BSP/kernel/DTB | R2, Linux 5.10.198, OK3562-C | Giữ driver boot/storage/PHY/UART/RTC/watchdog đã có; bổ sung kernel fragment theo dịch vụ. Kernel này là mốc tích hợp; chính sách vá và hỗ trợ kernel là gate phát hành riêng. |
| ABI/toolchain | AArch64 little-endian, ARMv8-A, glibc, C++20, libstdc++ | Giữ compiler rootfs GCC 12.3 làm điểm đầu, kiểm tập tính năng source sử dụng; kernel tiếp tục dùng toolchain BSP. Không bật `-march=native`. |
| Init/device management | systemd và udev của systemd | Thay BusyBox init/eudev, giữ BusyBox làm bộ utility. Rà script vendor và chuyển riêng các tác vụ boot cần thiết thành unit. |
| Rootfs | ext4, mount chỉ đọc | `/run` và `/tmp` dùng tmpfs có giới hạn; vùng persistent trên userdata. Tạo SDK từ chính rootfs này. |
| Ethernet | NetworkManager, D-Bus, iproute2, ethtool | Một owner áp mạng qua net-agent. Tắt script mạng vendor, ifupdown và systemd-networkd nếu chúng có thể cùng quản lý cổng. |
| Firewall/IPsec | nftables, strongSwan IKEv2, swanctl/VICI | Mặc định gói có sẵn nhưng chưa tự tạo tunnel. Rule bảo vệ phải chặn plaintext khi tunnel mất. |
| Thời gian | chrony client, RTC Linux | Tắt các NTP client cạnh tranh; không bật NTP server. TimeOwner quản lý policy và trạng thái theo contract hiện tại. |
| TLS/download | OpenSSL 3.5 LTS, CA bundle, libcurl | Khóa patch/hash cụ thể khi triển khai; TLS/certificate verification bật. Không kế thừa cấu hình cipher/protocol yếu từ demo. |
| Lưu dữ liệu | SQLite theo lock của ứng dụng | Có WAL fix theo yêu cầu dự án. Một writer/owner mỗi DB, quota và retention riêng. |
| Truy cập lab | OpenSSH, console debug | SSH bằng khóa, root login và password login tắt; chỉ mở qua zone quản trị được cấu hình. SSH của bản phát hành theo policy bảo trì. |
| Tiện ích nền | util-linux, e2fsprogs cần thiết, CA/timezone theo yêu cầu, libgpiod khi adapter cần | Chỉ cài utility/runtime dùng thật; firmware theo danh sách thiết bị. Không chạy fsck trên filesystem đang mount ghi. |

OpenSSL 3.5 LTS phù hợp lựa chọn trong repo; upstream công bố hỗ trợ đến
08/04/2030 tại [release strategy](https://www.openssl-library.org/policies/releasestrat/).
Patch cụ thể và phiên bản các daemon phải được kiểm và pin ở lượt triển khai.

### Dependency ứng dụng

Lấy [dependencies.lock.json](../../../dependencies.lock.json) làm nguồn pin
cho nlohmann/json, validator, spdlog, ZeroMQ/cppzmq, libsodium,
Protobuf/Abseil, libmodbus, lib60870 và SQLite khi target cần chúng.
Giữ `protoc` chạy trên host cùng pin với runtime Protobuf target.
Header-only/static dependency không nhất thiết tạo thêm shared library trong image.
Chỉ một recipe sở hữu phiên bản của mỗi thư viện; kiểm ELF dependency closure
để tránh bản từ CMake xung đột với bản từ Buildroot.

Boost.Asio, Drogon, libmosquitto client và Web assets được đưa vào theo
component ứng dụng đã tích hợp. Drogon phục vụ API/static Web theo thiết kế.
Node/npm/Vite ở máy build; trên board chỉ cần output frontend. Không cài thêm
Nginx hoặc MQTT broker khi chưa có chức năng cần chúng.

Source hiện tại vẫn chặn CMake `production`. Một số executable, transport và
bootstrap còn lab, gồm các script Python ở `packaging/service/`.
Image tích hợp lab giữ Python 3 nếu đóng gói các script này. Chỉ bỏ Python
khi đường khởi động/provisioning thay thế đã có và được kiểm. B2.1 không tự
khởi động lab service trên cổng phần cứng thật hoặc gán nhãn production.

### Thành phần loại khỏi cấu hình mặc định

- Qt/QtWebEngine/Chromium, Weston/Wayland desktop, demo browser và GUI.
- Camera/ISP, media demo, player/encoder, GPU/OpenCL userspace khi không có
  consumer SBK; không xóa driver/DTS dùng chung khi chưa đối chiếu dependency.
- Compiler, CMake, Ninja, Git, header/devel, GoogleTest và simulator trên target.
- FTP/Telnet, service demo/autorun và broker MQTT local.

### Thành phần tùy chọn theo phần cứng và chức năng

| Capability | Bổ sung khi chọn |
| --- | --- |
| Wi-Fi STA | wpa_supplicant, driver và đúng firmware |
| Wi-Fi AP | Backend AP đã chọn với NetworkManager, DHCP/DNS nếu có yêu cầu; chỉ một owner cấu hình |
| 4G | ModemManager, libqmi/libmbim hoặc PPP theo modem thực tế, driver USB tương ứng |
| Bluetooth commissioning | BlueZ và driver/firmware module thực tế |
| RS485 | Driver UART/pinctrl/DE-RE đúng board và adapter Linux; tên device ổn định, không suy từ số thứ tự tty |
| DI/DO/AI/CAN | GPIO/IIO/SocketCAN, driver/pinctrl và adapter đúng inventory |
| Chẩn đoán mở rộng | tcpdump, strace, gdbserver, i2c-tools, can-utils theo profile debug |
| RAUC target | Recipe theo pin/role đã kiểm, chỉ bật install authority khi có update platform và boot backend phù hợp |

## Kernel fragment cần thiết

Kết quả đọc `.config` sau B1 cho thấy ESP IPv4/IPv6 đang tắt,
`NF_TABLES_INET`, NAT/masquerade và một số rule nft đang tắt; `MEMCG`,
`CGROUP_PIDS`, QMI/MBIM và device-mapper cũng chưa bật.
Chỉ thêm package userspace chưa đủ đáp ứng các chức năng liên quan.

| Nhóm | Tùy chọn cần bật hoặc kiểm theo kernel 5.10 vendor |
| --- | --- |
| Service isolation | cgroups, memory/pids controller, namespaces, seccomp, devtmpfs, Unix socket và các yêu cầu systemd |
| IPsec IPv4 | `CONFIG_XFRM_USER`, `CONFIG_INET_ESP`, policy routing, crypto AES/GCM/SHA/HMAC theo proposal đã chốt; XFRM interface khi backend dùng nó |
| IPv6 | Quyết định rõ bật và lọc tương đương IPv4 hoặc tắt trong profile IPv4-only; ESP IPv6 nếu dùng tunnel IPv6 |
| Firewall/routing | `CONFIG_NF_TABLES_INET`, conntrack, counter/log/limit/reject, NAT/masquerade khi WAN/LAN cần; VLAN/bridge khi có topology tương ứng |
| Phần cứng | eMMC/ext4, Ethernet PHY, UART/RS485 ioctl, GPIO cdev, RTC, watchdog; module kèm firmware đúng thiết bị |
| Modem tùy chọn | `CONFIG_USB_NET_QMI_WWAN`, `CONFIG_USB_NET_CDC_MBIM` hoặc serial/PPP theo modem |
| OTA về sau | Device-mapper/dm-verity và filesystem theo định dạng bundle/slot được chọn; bật qua thiết kế B3 |

Chốt tên symbol từ chính BSP bằng Kconfig và kiểm lại `.config` cuối sau
`olddefconfig`. Bộ ESP/XFRM và crypto đối chiếu
[hướng dẫn kernel của strongSwan](https://docs.strongswan.org/docs/latest/install/kernelModules.html).
Không lấy fragment áp được làm bằng chứng driver hay VPN đã hoạt động.

## Bốn lớp cấu hình runtime

| Lớp | Nội dung và owner |
| --- | --- |
| Hardware profile | Port ID, tài nguyên thật, adapter, required/optional; file `hardware.json` version hóa trong board profile |
| Device profile | Register/point/protocol của thiết bị ngoại vi, package version riêng |
| Site config | Binding WAN/LAN theo port ID, IP, peer VPN, polling và time policy; Manager lưu revision/transaction |
| Update platform | Board/ABI/layout ID, slot mapping, boot backend và trust store; chỉ updater/backend sử dụng |

Không lấy profile `lab-2rs485-2eth` có adapter mock làm hardware profile board.
Đối chiếu inventory và DTS trước khi tạo `board_profiles/ok3562-c/`.
Mẫu hai Ethernet dùng một WAN và một LAN; không mặc định `eth0` là WAN.
Management Web/SSH bind vào LAN hoặc VPN được phép. IP/subnet/peer nằm trong
site config. Credential và identity không nằm trong image chung.

## Storage, tính bền vững và tài nguyên

**B2.1 giữ partition map R2 và blob U-Boot/SPL.** Rootfs partition R2 có
dung lượng 6 GiB theo parameter gốc. Rút gọn file rootfs không tự thu nhỏ
partition. Giữ recovery và đường nạp R2; image SBK đầu tiên chưa có A/B.

Đề xuất mount userdata tại `/data`, rồi bind thư mục theo owner vào
`/var/lib/sbk-edge/`, vùng state NetworkManager/chrony/SSH cần dùng và các
đường persistent đã chốt. `/etc/sbk-edge/` giữ hardware/bootstrap mặc định
chỉ đọc. Cấu hình người dùng, credential và identity được provision/lưu ở
vùng persistent với UID/GID/ACL riêng. Thiếu mount hoặc sai quyền phải chặn
service phụ thuộc, không tạo store mới trên tmpfs để tiếp tục chạy.

Chốt mapping persistent, machine-id/SSH host key riêng mỗi board và các file
vendor ghi vào `/etc`/`var` trước khi bật rootfs chỉ đọc. Lần đầu áp storage
policy lên board có dữ liệu phải kiểm và lập migration/backup phù hợp.
Build image không làm migration hoặc thay dữ liệu board.

Ngân sách khởi điểm cho profile 256 MiB là log RAM tối đa 16 MiB, `/tmp`
16 MiB và log persistent tối đa 64 MiB. Điều chỉnh sau đo tải, không dùng
con số này làm kết quả nghiệm thu. Database/outbox có quota/retention riêng.
OTA tải theo luồng xuống eMMC, kiểm dung lượng và quota staging theo bundle;
không giữ cả image trong RAM. Theo [policy 256 MiB](../../development/board-256mib-ethernet-ipsec-capacity-plan.md),
tải nghiệm thu cần còn tối thiểu 25% `MemTotal` khả dụng. Mục tiêu 8 tunnel
chỉ ghi đạt sau bài tải tương ứng, không suy từ việc có strongSwan trong image.

**B3 cần thiết kế riêng boot/rootfs A/B, vùng data/staging, boot state và
recovery.** Xác minh khả năng tích hợp U-Boot source/environment hoặc backend
tương đương trước khi chốt layout. Bootloader phải chọn slot, đếm trial và
fallback, health service mới confirm. Cài RAUC không tự tạo các cơ chế này,
theo [RAUC basics](https://rauc.readthedocs.io/en/v1.15.2/basic.html).

## File dự kiến quản lý trong repo Windows

Danh sách này phân biệt các file B2.1 đang triển khai với phần app/hardware
profile/update platform còn thuộc bước tiếp theo; trạng thái thực tế theo
[tài liệu build SBK](sbk-image-build.md).

| Vị trí | Vai trò |
| --- | --- |
| `packaging/buildroot/external.desc`, `Config.in`, `external.mk` | BR2_EXTERNAL của dự án |
| `packaging/buildroot/configs/sbk_edge_horus_dev_defconfig` | Cấu hình image SBK tích hợp/debug; chỉ một cấu hình mặc định được chọn cho mỗi build |
| `packaging/buildroot/board/sbk-edge-horus/` | Kernel/BusyBox fragment, overlay, users/permissions, systemd units, post-build/post-image |
| `packaging/buildroot/vendor-patches/sbk-edge-horus-r2/` | Patch Kconfig/recipe vendor cần thiết cho phiên bản thư viện; áp có kiểm tra baseline/hash |
| `packaging/buildroot/package/` | Recipe SBK và package bổ sung, chỉ tạo cho component đã tích hợp |
| `board_profiles/ok3562-c/` | Hardware profile đã xác minh; update platform chỉ thêm sau khi chốt layout/backend |
| `tools/boards/sbk-edge-horus/sbk-image.json` | Manifest profile, phiên bản/patch/hash, liên kết lock R2 và dependency owner |
| `tools/boards/sbk-edge-horus/build_bsp.py` | Bổ sung chọn profile và áp config/patch có kiểm tra, ghi digest trong build manifest |
| `docs/boards/sbk-edge-horus/` | Quy trình, config, kết quả từng image và hướng dẫn recovery |

BSP báo nền Buildroot 2021.11 nhưng có thay đổi vendor và backport package.
Các recipe đọc được gồm OpenSSL 1.1.1l, SQLite 3.39.2, Protobuf 3.18.0 và
RAUC 1.5.1. Chúng không đồng nhất với lock SBK. Không chỉ bật các package cũ
rồi coi ABI/version phù hợp. B2.1 phải chọn và pin tổ hợp daemon/library đã
kiểm, có recipe/patch cho OpenSSL 3.5 và các dependency target cần dùng.
Không tạo package cùng tên trùng recipe vendor trong BR2_EXTERNAL.

Nếu port dependency cần sửa framework quá rộng hoặc không đáp ứng hỗ trợ
bảo trì, dừng để trình phương án Buildroot mới đã khóa phiên bản, tiếp tục
dùng kernel/DTB/boot R2 theo interface đã kiểm. Không âm thầm nâng toàn BSP.

BR2_EXTERNAL giữ config/overlay/recipe ngoài cây vendor, theo
[Buildroot manual](https://buildroot.org/downloads/manual/manual.html).
VM áp bản từ Windows vào scratch riêng. File `.config`, `output/target`
và sysroot sinh ra không phải nguồn cấu hình chuẩn. Khi đổi init/toolchain
hoặc bỏ gói, dùng cây output mới để tránh package cũ còn sót trong rootfs.
Export SDK từ cùng build, không dùng lại sysroot ứng dụng Forlinx có OpenSSL 1.1.

## Các chính sách vận hành cần chốt thêm

Rà bổ sung ngày 07/12/2026 theo yêu cầu người dùng. Các mục dưới đây là
đề xuất thiết kế và điều kiện nghiệm thu, chưa là chức năng đã triển khai.

| Nội dung | Quyết định cần có | Mốc |
| --- | --- | --- |
| Baseline phần cứng | Kiểm boot image B1, RAM/eMMC thực, cổng Ethernet/UART/RS485, pinmux/DE-RE, RTC battery và watchdog. Lưu ánh xạ theo connector/port ID, gồm MAC và tên device ổn định | Inventory/config ở B2.1; boot/IO bench theo phạm vi target riêng |
| Thứ tự khởi động | Kiểm data mount/quyền, profile/schema, IPC và readiness trước chức năng phụ thuộc. Không dùng việc có PID hoặc `After=` đơn thuần làm bằng chứng service đã sẵn sàng | Unit nền ở B2.1; readiness ứng dụng ở B2.2 |
| Offline/time invalid | Local service khởi động và vận hành trong phạm vi đủ input khi không có Internet/Cloud. Mất WAN/VPN chặn đúng lưu lượng phụ thuộc. Thiếu UTC hợp lệ chặn luồng cần thời gian theo contract, không bỏ kiểm chứng chỉ TLS | Nền ở B2.1; fault scenario ứng dụng ở B2.2 |
| Watchdog/restart | Một owner hardware watchdog; health ứng dụng có freshness/deadline. Restart có backoff và trần, ngưỡng chuyển recovery được chốt. Mất WAN đơn thuần không tự gây vòng reboot | Driver/owner nền ở B2.1; health policy và HIL ở B2.2 |
| Trạng thái điều khiển | Chốt trạng thái pin/DO khi reset, boot, thiếu config, runtime lỗi và mất nguồn. Runtime áp fail-safe đã duyệt, không tự replay lệnh cũ sau reboot/reconnect | B2.2 và bench; B2.1 giữ trạng thái không tự chạy điều khiển |
| Dữ liệu lỗi hoặc đầy | Quota riêng cho log/history/outbox/staging, giới hạn FD/process/RAM, IO fault và fsync/atomic commit theo owner. Hỏng data mount/store phải báo lỗi và chặn phần phụ thuộc, không tự factory reset hoặc format | Giới hạn nền ở B2.1; process crash/power-cut kiểm theo từng lớp |
| Provisioning | Mỗi board có machine-id/SSH key/identity riêng. Chốt nguồn MAC bền vững, tài khoản bảo trì và cấp/đổi credential. Enrollment chỉ lần đầu hợp lệ, không sinh identity mới mỗi reboot | Skeleton/permissions ở B2.1; enrollment thực ở B2.2 |
| Reset/backup/restore | Tách reset site config, xóa history và xóa identity. Backup có schema/board compatibility và restore theo transaction/owner; không copy riêng file SQLite đang WAL | Contract và công cụ thuộc B2.2/phạm vi duyệt riêng |
| Chẩn đoán/bảo trì | Xuất build ID, profile/config revision, boot/reset reason, resource/IO health và log có quota/redaction. Debug symbols lưu theo build ID bên ngoài image; SSH/debug chỉ theo profile bảo trì | Inventory/log nền ở B2.1; diagnostic ứng dụng ở B2.2 |
| Phân quyền | UID/GID và device/socket/file ACL riêng từng owner. Manager/Connector không có quyền đổi route/ghi slot; net-agent/updater dùng interface đặc quyền hẹp. Kiểm sandbox theo capability thực của systemd/kernel đã pin | Nền ở B2.1; quyền ứng dụng ở B2.2 |
| Phát hành và bảo trì BSP | Tách profile debug/release, package/license manifest và dependency security maintenance. Secure Boot, integrity, key storage và recovery cần khảo sát khả năng board và thiết kế production riêng | Gate release/B3 theo phạm vi, không tự provision fuse/khóa debug |

Service readiness/watchdog và hardware watchdog là các cơ chế cần cấu hình
và nối policy riêng, xem [systemd.service](https://www.freedesktop.org/software/systemd/man/latest/systemd.service.html)
và [systemd-system.conf](https://www.freedesktop.org/software/systemd/man/latest/systemd-system.conf.html).
Tài liệu upstream mới chỉ dùng để đối chiếu ý nghĩa; từng directive phải
được kiểm có trong systemd vendor hoặc phiên bản đã khóa trước khi dùng.
Một watchdog báo PID 1 còn hoạt động không tự chứng minh Runtime còn polling.

Thứ tự kiểm bench nên có B1 làm mốc trước khi nghiệm thu rootfs đã đổi init
và thư viện. Chưa có bằng chứng boot B1 trên OK3562-C. Khảo sát/triển khai
build B2 vẫn tiến hành độc lập trong phạm vi đã duyệt; kết quả build và HIL
luôn ghi riêng. Các chức năng cần phần mềm mới hoặc thay boot/security
platform phải có scope tương ứng, không gộp vào chỉnh config B2.1.

## Phạm vi triển khai và kiểm thử đề nghị cho B2.1

1. Lập package allowlist/lock và mapping config, tạo BR2_EXTERNAL, fragment,
   overlay/unit và patch vendor cần cho nền SBK. Chưa sửa business logic,
   production guard, format dữ liệu ứng dụng hoặc boot layout.
2. Nối runner chọn `sbk-dev` qua manifest riêng, giữ chế độ R2 gốc làm mốc
   đối chiếu. Tạo cây build mới với đường dẫn ngắn và ổn định; viewer tiếp
   tục dùng cổng 8765 và mỗi attempt có thư mục artifact riêng.
3. Gom kiểm tại CP1 của nhóm recipe/config rồi CP2 image. Kiểm Kconfig cuối,
   allowlist/package manifest, dependency closure, ELF/loader/GLIBCXX,
   OpenSSL/SBK API, SDK cross-build mẫu C++20 và RAUC theo role nếu có.
   Kiểm không còn demo service/cipher yếu hoặc file secret/identity chung.
4. Mở gói RKFW, so payload, FIT/DTB, layout và kiểm ext4 chỉ đọc như B1.
   Lưu SHA256, source/config/patch/toolchain manifest, legal-info/SBOM và log.
   Không boot image OK3562-C trên QEMU `virt` để suy kết quả board.
5. Khi có phạm vi bench được phép, kiểm boot systemd, mount chỉ đọc/data,
   ownership, Ethernet, chrony/RTC, restart/reboot và kernel VPN/firewall.
   Kiểm IO/control và flash/OTA là phạm vi target riêng, không tự kèm build.
6. Cập nhật tài liệu/SESSION, dọn scratch lỗi có xác minh và giữ artifact/cache
   còn tham chiếu. Ma trận ứng dụng native/QEMU dùng lại kết quả hợp lệ;
   thay đổi dependency ảnh hưởng rộng được nâng checkpoint theo
   [quy định kiểm thử](../../development/testing-checkpoints.md).

Lượt lập phương án ban đầu chỉ tạo tài liệu. Sau khi B2.1 được duyệt, đã
triển khai defconfig/recipe/runner và kiểm image/SDK đạt theo
[tài liệu B2.1](sbk-image-build.md). Chưa có bằng chứng boot/IO board;
B2.2 và B3 vẫn cần phạm vi duyệt riêng.
