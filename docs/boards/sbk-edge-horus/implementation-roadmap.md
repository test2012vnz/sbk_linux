# Kế hoạch từ board lab đến image SBK flash 256 MB

## Đề xuất image tối giản cho BSP Linux 6.1.118 R1

Ngày 10/12/2026. Profile `horus-r1-headless` dùng để kiểm phần cứng
và nền hệ điều hành trên OK3562-C trước khi đóng gói ứng dụng SBK. Nguồn,
cấu hình và script nằm trong repo Windows. VM dùng output Buildroot riêng
để build từ source và xuất báo cáo package, file image và checksum.

Bước 1 đã được duyệt và đạt kiểm build trên VM. Rootfs `horus-r1-headless-05`
có payload 71,20 MiB và file ext4 104,02 MiB. Kiểm boot trên board là mốc
tiếp theo. [Kết quả và artifact](linux61-baseline.md#kết-quả-horus-r1-headless-05-ngày-10122026).

Baseline R1 đã xác minh trên VM có rootfs 1.623 MiB, boot FIT 46,64 MiB và
recovery FIT 57,74 MiB. Ưu tiên giảm rootfs trước. Xem số đo và cấu hình đã
build tại [baseline R1](linux61-baseline.md).

| Nhóm | Gói hoặc thành phần đề xuất |
| --- | --- |
| Khởi động và quản lý thiết bị | systemd, udev đi kèm, BusyBox cho tiện ích cơ bản, glibc và thư viện runtime đúng ABI. Chọn đúng tiện ích mount/fsck cho eMMC và `/data`. |
| Mạng | NetworkManager và D-Bus, iproute2, ethtool, nftables. Lab dùng DHCP client và chính sách SSH đã có. Khi tích hợp ứng dụng, net-agent sở hữu policy và WAN/LAN bind theo ID cổng ổn định. |
| Thời gian và truy cập lab | RTC, chrony khi cần đồng bộ NTP, CA bundle để giữ xác minh TLS, console `ttyFIQ0`. Giữ OpenSSH server và công cụ sinh host key trong profile lab, giới hạn key-only theo mạng quản trị. |
| Ứng dụng | Tích hợp từng dịch vụ SBK theo chức năng nghiệm thu. Đo ELF dependency closure từ SDK tạo bởi cùng rootfs, gồm libstdc++, SQLite, OpenSSL, ZeroMQ/libsodium, Protobuf, libmodbus/lib60870 theo liên kết thực. Áp dụng dependency lock của repo. |
| Gói theo tính năng | strongSwan IKEv2/VICI và XFRM cho IPsec, DHCP server khi LAN cần cấp IP, ModemManager khi có modem đã xác nhận, RAUC khi chốt thiết kế A/B, boot confirmation và recovery. GPIO CLI và công cụ chẩn đoán phần cứng chỉ đưa vào profile lab khi cần. |
| Loại khỏi profile headless | Qt/Weston/X11/Chromium, media và camera demo, toolchain/header/debug symbol/man page trên target, firmware Wi-Fi/Bluetooth và tiện ích CLI trùng chức năng. Giữ symbol debug ngoài image để phân tích lỗi. |

| Phần cứng | Cấu hình đề xuất và cách xác nhận |
| --- | --- |
| Hai RJ45 | DTB R1 bật `ffa80000` RGMII và `ffb30000` RMII. Giữ STMMAC, Rockchip DWMAC và Motorcomm PHY. Kiểm link đúng 1 Gb/s và 100 Mb/s, DHCP/route khi đổi cáp, rồi ghi selector thực vào `hardware.json`. [Manual Forlinx](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_User_Hardware_Manual.html) |
| Serial và RS485 | Giữ UART/FIQ debugger cho `ttyFIQ0`, UART2 và UART9 làm ứng viên RS485. Đối chiếu switch, pinmux, chiều DE/RE và `/dev` trên đúng revision. Dùng ID cổng logic và một owner Runtime cho mỗi bus. |
| eMMC và recovery | `mmc0` trong DTB là controller cho eMMC. Giữ block, GPT, ext4 và nguồn/clock/pinctrl cần cho boot. Giữ SD hoặc USB nếu đường recovery thử nghiệm dùng chúng. Xác định phân vùng bằng layout và PARTUUID của R1. |
| RTC, watchdog và GPIO | Giữ I²C và kiểm lại RX8010 từng thấy ở R2. Giữ DesignWare watchdog đã bật trong DTB R1. Khai báo GPIO theo tín hiệu thật, pin, polarity và trạng thái an toàn khi khởi động. |
| Theo SKU hoặc phụ kiện | CAN, Wi-Fi/BT, modem, USB serial, DI/DO/AI chỉ bật theo BOM và chức năng đã chốt. R1 baseline chưa bật driver CAN Rockchip. Tắt display/touch/camera/audio/GPU, PCIe và SDIO theo nhu cầu thật sau khi đối chiếu clock, regulator và pin dùng chung. |

**Phạm vi bước 1 đã duyệt.** Bước đầu thêm `sbk_edge_horus_linux61_headless_defconfig`
trong `packaging/buildroot/configs/`, overlay R1 tối thiểu trong
`packaging/buildroot/board/sbk-edge-horus/` và nhánh profile trong
`tools/boards/sbk-edge-horus/build_linux61.py`. Buildroot xây rootfs mới từ
source theo danh sách gói cho phép. Giữ bộ kernel/module và layout R1 ở lần
đầu, giữ quyền và dữ liệu riêng khi khởi tạo `/data`. Xuất `rootfs.img`,
SBK SDK tương ứng, `.config`, package/license manifest, SHA-256 và báo cáo
footprint. Mục tiêu ban đầu là payload OS dưới 100 MiB trước khi đóng ext4,
kiểm bằng số đo file và image thực. Có thể dùng `show-info` và `graph-size`
để xác định gói kéo theo. [Buildroot manual](https://buildroot.org/downloads/manual/manual.html)

Bước sau bổ sung fragment kernel, patch DTS và `hardware.json` theo schema
sau khi board xác nhận cổng. Build `boot.img` và rootfs cùng bộ module
khi kernel đổi. Kiểm khởi động/console, cả hai Ethernet, RS485 loopback
hoặc một thiết bị Modbus, RTC giữ giờ, watchdog reset, và mount dữ liệu qua
reboot. Kiểm thêm service isolation, firewall và TLS khi đưa SBK lên board.
Kiểm ABI/link và các socket option runtime trước khi đóng gói ứng dụng.
Ví dụ `SO_PEERPIDFD` của đường xác nhận OTA cần probe chính kernel/sysroot.

Mốc eMMC lab dùng ext4 và layout R1 đã xác nhận. Board đang dùng layout R2
cần đối chiếu phân vùng và có kế hoạch backup riêng trước khi nạp. Với
flash sản phẩm 256 MB, layout R1 có `userdata` 2 GiB nên cần chốt eMMC hay
MTD/NAND trước khi thiết kế layout. Sau đó đo lại rootfs nén và cả boot,
recovery, hai slot A/B, OTA staging, dữ liệu và dự phòng theo usable bytes.
Các thay đổi kernel, DTS và layout flash sản phẩm là các bước đề xuất sau
khi kiểm phần cứng và chốt loại flash.

## Các checkpoint đã thực hiện trên BSP R2

Ngày 08/12/2026. Trạng thái: **bước1 và bước2 đã được duyệt**;
bước3–5 chưa được duyệt triển khai. [Audit bước2 đã có kết quả và khoảng trống ứng dụng](footprint-audit.md).
Artifact bước 1 b2-sbk-net-02 đã build/verify đạt; người dùng đã nạp và board
boot được, DHCP/SSH thật trên hai cổng đồng thời sau RESET đã kiểm. Eth0
1Gbps, eth1 100Mbps, metric100/200, failed0; còn target renew/độ bền và
kiểm source filtering target. [Evidence và hướng dẫn](lab-network-ssh.md).
Ràng buộc đã chốt: source/config/script ở repo Windows; VM chỉ build/
kiểm; storage đích tối đa 256 MB, loại flash/chip chưa chốt. Giới hạn
RAM 256 MiB là tiêu chí riêng. Không gọi image R2 hiện tại là image 256 MB.

## Thứ tự và đầu ra

| Bước | Công việc | Đầu ra/điều kiện hoàn thành |
| --- | --- | --- |
| 1. Board lab truy cập được | DHCP hai Ethernet, SSH LAN bằng key, sửa privsep /var/empty và groups | Artifact đã kiểm; sau nạp rootfs, từng cổng có lease, agent SSH từ Windows được, service cần thiết hoạt động |
| 2. Đo footprint | Inventory kernel/rootfs/package, app Release đúng ABI và dependency closure; đo các phương án nén trong output thử riêng | Báo cáo byte thực, phần thiếu/chưa đo, package bắt buộc/tùy chọn và ngân sách 256 MB có tính A/B/staging/data |
| 3. Chốt phần cứng/layout | Chốt SoC/ABI, chip flash, usable capacity, block hay MTD, BSP/boot và recovery | Bản thiết kế backend/partition/volume, filesystem, OTA và migration cụ thể để duyệt |
| 4. Build profile nhỏ | Cấu hình rootfs/kernel/driver/package theo capability và backend đã duyệt, tích hợp payload app đã chốt | Artifact đúng backend, tổng footprint không vượt usable 256 MB, manifest và size gates đạt |
| 5. Nghiệm thu target | Boot, DHCP/SSH/IO, reconnect/reboot, quota/full-disk, update/rollback/power-cut | Evidence host/QEMU/board tách riêng; đủ gate mới nhận hỗ trợ storage 256 MB |

Bước 1 và audit bước 2 có thể làm khi chưa chọn chip. Bước 3 cần thông
tin phần cứng; không lấy profile giả định để chốt layout thật. Bước 4–5
chỉ triển khai theo thiết kế cụ thể đã được duyệt.

## Bước 1: gỡ chặn kiểm board thật

Áp dụng [scope DHCP/SSH lab](lab-network-ssh-fix-plan.md):

- NetworkManager internal DHCP cho các port lab khai báo trong một input;
  profile UUID, route metric, source CIDR và firewall từ cùng cấu hình.
  Không bridge/NAT/DHCP server, không gán WAN/LAN sản phẩm.
- SSH giữ key-only/no-root, giới hạn mạng lab 192.168.3.0/24, listen theo
  IP đang active của port được phép. Private key lab riêng giữ Windows.
  Kiểm fingerprint qua console tin cậy trước strict SSH.
- Sửa var-template có /var/empty root:root 0755, bật groups, bổ sung
  regression daemon startup trên /var được seed như boot.
- Profile persistent/credential/identity hiện có được bảo toàn, không
  thay topology hoặc ghi đè config người dùng bằng default.
- Scope source nằm trong packaging/buildroot/board/sbk-edge-horus/ và runner/
  verifier/test tại tools/boards/sbk-edge-horus/ theo danh sách trong kế hoạch lab.

CP1 theo hook/config/renderer và CP2 DHCP/SSH/ARM artifact. Bản bring-up
dùng layout R2 hiện tại trên OK3562-C để tránh migration/erase. Chỉ nạp
rootfs sửa để giữ userdata; chưa tự flash. Sau khi người dùng nạp, agent
tự SSH kiểm id/build ID/IP/route/link/mount/service/resource theo quyền.
Không nhận nghiệm thu sản phẩm chỉ từ login shell hoặc SDK smoke.

## Bước 2: đo trước khi chốt cắt giảm

- Đo file trong filesystem cuối sau hook/fakeroot và các payload thật,
  không chỉ build target trước mkusers hoặc size tar/zip.
- Lập bảng kernel, module/firmware, libc/libstdc++, crypto, init/network/
  VPN, thư viện ứng dụng và executable Release. Dùng artifact đúng ABI;
  thiếu dependency/app payload thì ghi thiếu, không công bố đủ 256 MB.
- Đánh giá strip/debug sidecar bên ngoài image và root readonly nén;
  thử nén kernel chỉ để đo, chưa coi bootloader đọc được format đó.
- Candidate/measurement output tách riêng và đánh dấu chưa flashable;
  không thay BSP kernel/DTS/partition hoặc dependency/toolchain trong
  bước audit. Không sửa C++ business logic hoặc thêm tính năng app.
- Công cụ đo/script và test nằm trong tools/boards/sbk-edge-horus/ (hoặc helper
  packaging cùng scope). Báo cáo lưu build/boards/ok3562-c/ với source/
  input hashes. Không tự chạy lại toàn bộ Debug/Release/sanitizer matrix.

Công thức ngân sách phải đạt:

usable flash >= bootloader/boot-state + slot A + slot B + persistent data
              + staging OTA cần thiết + metadata/alignment/reserve.

Slot phải chứa cặp kernel/rootfs/app tương thích cùng phần tăng trưởng đã
chốt. Không âm thầm bỏ A/B/rollback, quota hoặc certificate verification.
Nếu backend OTA cần full bundle file thì tính đủ staging; streaming phải
có thiết kế xác minh/khôi phục được kiểm, không được coi là có sẵn.

Đầu ra audit phải chỉ rõ phương án nào có cơ hội vừa, phần nào còn chưa
đo và trade-off nào cần quyết định. Chưa hứa size mỗi slot trước kết quả.

## Bước 3–5: profile storage sản phẩm riêng

Theo [ràng buộc flash](flash-256mb-budget.md), phải chốt mã chip/SoC/BSP,
capacity usable, ECC/bad blocks nếu có và quy trình recovery.

- Block/eMMC: xem xét layout gọn, root readonly nén và state ghi riêng.
- Raw NAND/MTD: xem xét UBI/UBIFS, geometry và reserve đúng chip; không
  dùng nguyên GPT/ext4 của eMMC hoặc rootfs QEMU làm image raw NAND.
- Source, schema và dependency contract dùng chung; artifact cuối phải
  đúng ABI/instruction baseline/storage backend, không mặc định board
  cuối cũng là ARM64 như OK3562-C.
- Cắt driver/package theo capability đã xác nhận, không xóa shared
  clock/regulator/pinmux hoặc đổi init/toolchain chỉ để giảm dung lượng.
- Layout migration/data-schema/identity/credential phải có kế hoạch
  backup/recovery và rollback hợp lệ riêng trước thao tác target.
- Size gate kiểm tổng partition/volume/overhead theo chip, slot fit và
  staging/quota; không chỉ kiểm update.img <256 MB.
- Boot/reboot/power-cut và backend OTA phải có evidence thực theo phần
  cứng; build/QEMU pass không thay board/NAND/HIL pass.

Nếu audit không đạt trần storage, báo rõ thiếu bao nhiêu và các đánh đổi
cần quyết định; không tự công bố phù hợp hoặc cắt chức năng bắt buộc.

## Phạm vi đã duyệt và phần tiếp theo

Người dùng duyệt **bước 1**: sửa DHCP/SSH/groups, build/kiểm artifact lab,
agent SSH sau khi bản sửa được nạp. [Cấu hình và trạng thái](lab-network-ssh.md).
Người dùng đã duyệt bước2 đo footprint và lập phương án256MB; giữ
toolchain/dependency/ABI/GPT hiện có trong bước này. Không có flash/erase
tự động, thay layout hoặc triển khai OTA/product filesystem mới.

Bước 3 trả thiết kế theo phần cứng đã chọn; việc triển khai bước 4–5 cần
duyệt cụ thể sau đó. Cập nhật technical docs/evidence/SESSION theo từng
checkpoint; giữ source/config/script Windows, build mirror/cache trên VM.
