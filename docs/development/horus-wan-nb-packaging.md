# Horus compact · Đóng bộ WAN schema 2 và NB01/NB02

Recipe [prepare_wan_nb_cohort.py](../../tools/boards/sbk-edge-horus/prepare_wan_nb_cohort.py)
dùng ảnh compact NB02 r22 đã công bố làm đầu vào. Nó kiểm SHA-256 của ảnh
và inventory trong rootfs, giữ layout eMMC, nội dung OTA Web, startup NB,
cấu hình lưu trữ và SD của r22. Manager, Runtime và Web dùng lại
đường dẫn executable trong ảnh. Overlay thêm net-agent, hook sự kiện
DHCP, BusyBox udhcpc và strongSwan/VICI ARM64. Khi đo headless, cờ
`--trim-vt-assets` bỏ font và keymap của console VT.

## Stage và ký

`stage` nhận `--baseline`, `--vendor`, `--components`, `--dependencies`,
`--ca`, `--output` và `--build-id`. `--components` là staging phẳng của
bốn ELF Horus và `dhcp-event` với newline LF. `--dependencies` là cây
rootfs-relative của DHCP và strongSwan. Các file dependency trùng với
baseline làm stage thất bại. Recipe cập nhật inventory và pin SHA-256
của CA công khai rồi đo ba SquashFS factory/B1/A2 trước khi pad. Kết quả
nằm trong `stage-report.json`. CA OTA trong các ảnh có owner root,
mode 0600 và được kiểm sau khi nén.

`--nft-overlay` nhận `usr/sbin/nft` ARM64 có hỗ trợ JSON và các thư
viện runtime nftables/Jansson đi kèm. `--nft-sha256` đối chiếu ELF đã
thử trên guest ARM64. Recipe kiểm ABI và chuỗi phiên bản 1.0.9 đã khóa
trong net-agent, rồi đưa hash vào inventory. Phép kiểm JSON và readback
chạy trong kernel guest có Netfilter Netlink. Recipe cũng
bỏ quyền ghi group/other ở các thư mục tổ tiên của nft và đối chiếu
owner/mode bằng listing của SquashFS. Các kiểm tra boot guard trong
launcher tiếp tục áp dụng khi chạy. Ảnh bench WAN phải có overlay này
trước khi seal. Nếu dùng `--trim-vt-assets`, recipe mask dịch vụ thiết lập
VT để nó không tìm font và keymap đã bỏ. Console serial dùng unit riêng.

`--factory-state` nhận hai thư mục `legacy` và `registry` từ factory
tool chạy bằng UID/GID 1101 với `--horus-wan-bench`. Recipe dựng lại
userdata, giữ các thư mục archive, branches, polling và time từ factory
r22, thay legacy/registry bằng seed mới và đồng bộ branch ID trong
startup Manager. Báo cáo stage ghi SHA-256 của `network.json` tại
generation ban đầu và của userdata. Launcher dùng digest cấu hình mạng
để xác nhận baseline sau khi net-agent áp và đọc lại trạng thái.

### Kernel và FIT của Horus R1

Build kernel 6.1.118 từ BSP Horus R1 với GCC 10.3.1 của BSP. Dùng
`scripts/kconfig/merge_config.sh -m -O "$out"` để ghép cấu hình compact
gốc với [fragment WAN](../../packaging/buildroot/board/horus-r1-ota-compact/wan-kernel.fragment).
Chạy `olddefconfig`, build `Image modules` và cài module ra thư mục riêng.
Dùng `scripts/extract-ikconfig` để so lại cấu hình nhúng với `.config`.
Nén Image bằng `lz4 -12 --favor-decSpeed`, rồi nối kích thước Image gốc
dưới dạng số nguyên little-endian 32-bit theo định dạng FIT của BSP.

Truyền cùng lúc `--target-kernel` (LZ4 có trailer), `--target-kconfig`
và `--target-modules` (thư mục `lib/modules/6.1.118` của lần build đó,
đã strip debug). Recipe giữ danh sách driver compact, dùng driver từ
cùng lần build và chạy `depmod`. Hai FIT dùng chung kernel. Mỗi FIT
giữ DTB, PARTUUID root, `sbk.slot`, console serial và resource của slot
tương ứng. Recipe kiểm hash các thành phần trong FIT, giới hạn kích
thước mỗi boot partition và đo FIT sau khi pad. `seal` kiểm lại hai hash
FIT này trước khi tạo A0/B0/B1/A2 và giới hạn mỗi bundle ở 50 MiB.

`--root-owner` nhận executable `sbk-edge-horus-root` đã build với SDK
ARM64 Horus R1. Recipe cập nhật hash của Root trong inventory và đóng
cùng binary vào factory, B1 và A2. Báo cáo stage ghi hash dùng khi
kiểm lại payload đã ký.

`seal` nhận `--staging`, `--vendor`, `--rauc`, `--reader`, `--ca`,
`--signer` và `--key`. Trước khi ký, recipe đối chiếu lại CA, inventory
và SHA-256 ba ảnh đã đo. Cả hai slot factory, B1 và A2 khai reader
mạng 1/2 và writer schema 2. Dùng RAUC để ký cùng đợt, verifier để
seed archive factory p10 và tool đóng RKFW đã có để kiểm lại payload/GPT
trên file đĩa 256.000.000 byte. Signing key chỉ được dùng ở môi trường
ký lab. TLS Web, danh tính IPC/IPsec và cấu hình launcher WAN của
fixture được provision riêng ở VM. [Hợp đồng WAN/COW](network-wan-cow-production-plan.md)

## Kết quả sizing đầu

| Cây rootfs | Byte trước pad | Dư so với mỗi slot |
| --- | ---: | ---: |
| r22 | 30.879.744 | 2.674.688 |
| r22 với dependency WAN và trim VT | 30.564.352 | 2.990.080 |
| Factory ghép ELF bàn giao lần đầu | 32.530.432 | 1.024.000 |
| B1 ghép ELF bàn giao lần đầu | 32.530.432 | 1.024.000 |
| A2 ghép ELF bàn giao lần đầu | 32.530.432 | 1.024.000 |
| Factory, B1 và A2 sau khi giữ quyền gốc và thêm DHCP ARP | 33.406.976 | 147.456 |

Chạy trên Ubuntu VMware, cùng tham số SquashFS XZ và block 1 MiB của
r22. Bản nén cuối giữ font/keymap VT. Lượt đóng đầu chạy dưới umask
077 và làm mất quyền đọc/thực thi của một số unit và script khi giải nén.
Recipe đặt umask 000 riêng cho tiến trình giải nén bên trong thư mục
stage riêng và giữ mode 0600 của CA. Kiểm trực tiếp mode của unit mạng,
script provision và Python trước khi ký lại.
[Báo cáo stage đầu](../../build/evidence/wan-nb-r22-packaging/wan-nb-first-stage-report.json)
· [Báo cáo stage kiểm VMware](../../build/evidence/wan-nb-r22-packaging/wan-nb-stage-modes-report.json)

## Gate VMware

Từ cùng model eMMC đã ký, clone đĩa mỗi kịch bản. Dùng
`check_web_ota_vmware.py` kiểm HTTPS LAN, B1 confirm và hai trial trước
rollback. Dùng `check_compact_vmware.py --scenario b8-post-web --probe-order`
trên bản sao đĩa đã confirm để test A2, đối chiếu hash p3–p7 và registry
sau reboot. Lượt WAN dùng launcher production với cùng Manager đã ký,
kiểm lease Root, đúng branch ID và rollback qua HTTPS LAN sau lỗi
DHCP hoặc IPsec. Chạy lại bài tải và quota r22 trên bản clone khác.
Ghi SHA-256, dung lượng ảnh/layout và `MemAvailable` thấp nhất từng
pha với guest 256 MiB, swap 0 và không OOM. Kiểm theo thứ tự để giảm
tranh CPU giữa các guest trong cửa sổ confirm OTA.

Fixture OTA dùng kernel cho máy ảo ARM64. Bài WAN dùng kernel máy ảo có
veth, XFRM user/interface, ESP, nftables NAT/XFRM, `ct mark`, nhiều bảng
IPv4 và GCM. Hai bài đọc cùng ảnh eMMC đã đóng gói. Kiểm kernel đích
bằng cấu hình nhúng, hash hai FIT và hash boot payload trong bundle.
Kiểm boot FIT và adapter Ethernet vật lý trên Horus thuộc lượt board.
[Guest kernel config](../../build/evidence/wan-nb-reuse-20261223/r24-kernel-firewall/horus-wan-r24-firewall.config)

Bộ r25 đã qua kiểm B1 confirm/rollback bằng Root, A2 close/replay B8,
tải và quota Mosquitto, cùng rollback WAN qua HTTPS LAN trong VMware.
Web OTA cài/arm B1 và trả biên nhận rollback. Confirm của job do Web
tạo còn trả `media_error=15`. Bộ ký r25 giữ ở staging trong lúc xử lý
đường confirm này.
[Số liệu và log r25](../../build/evidence/wan-nb-r25-vmware/report.md).

### Health trong lúc xác nhận trial

Root tiếp tục đọc publication của Supervisor đã xác thực trong lúc đọc
lại FIT và rootfs, rồi kiểm lần nữa trước ghi intent và trước khi ghi
sector trong misc. Việc đọc lại publication được lấy mẫu tối đa một
lần mỗi 200 ms trong vòng đọc block. Chỉ báo cáo tiến triển đầy đủ của
Manager, Runtime và Connector mới gia hạn eligibility theo manifest.
Mỗi `VerifiedReleaseFiles` vẫn có tuổi tối đa 500 ms. Khi còn dưới
200 ms, Root mở lại từ đúng policy slot và hash lại các component đã
ký trước khi nhận publication mới. Phép xác minh slot đã hết hạn làm
mất eligibility nếu Root không tạo được view thay thế hợp lệ.
Khi mẫu hết hạn hoặc graph đổi, Root phải hoàn tất probation mới trong
cửa sổ after-boot hiện hành. Trạng thái chờ health được retry trước khi
ghi sector. Các lỗi journal, hash, bind boot/slot và trường hợp đã có
khả năng ghi sector đi qua luồng lỗi/phục hồi hiện hành. Phần này dùng
định dạng bundle, journal và dữ liệu đang triển khai.

R27 đã Web confirm ở trial đầu, Web rollback sau hai trial mất NTP,
A2 close/replay B8 và rollback WAN qua HTTPS LAN trên cùng bộ đóng gói.
[Số liệu và log r27](../../build/evidence/wan-nb-r27-vmware/report.md).

### Đóng lại từ r27 cho backend Ethernet vật lý

`refresh-r27` nhận `--baseline`, `--baseline-report`, `--vendor`,
`--net-agent`, `--output` và `--build-id`. Recipe ghim SHA-256 của cả
`update.img` r27 và báo cáo stage. Recipe đối chiếu hai FIT, SquashFS
factory, inventory và userdata/registry, sau đó thay đúng net-agent
ARM64 và launcher. Root, kernel, các executable OTA khác và dữ liệu
factory lấy từ ảnh r27 đã đối chiếu. Ba SquashFS được đo lại và `seal`
dùng cùng quy trình ký, seed archive, kiểm dung lượng bundle và dựng
model eMMC. Báo cáo mới ghi nguồn r27 cùng hash hai component đã thay.

Chế độ ghi qua RJ45 được chọn trong manifest WAN đã provision cho
bench. Không nhúng credential, namespace hoặc địa chỉ IP của ca kiểm
vào firmware. [Contract backend](network-wan-cow-production-plan.md#backend-ghi-trên-ethernet-vật-lý).
