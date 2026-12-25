# Web OTA cho Horus compact

Từ r20, Horus phục vụ trang cập nhật riêng trên cổng LAN quản trị tại
`https://<IP-LAN>`. Trình duyệt dùng cổng HTTPS chuẩn 443. Profile
bench gán vai trò LAN cho `eth_lan`.
Lệnh cấu hình lấy tên interface từ `hardware.json`. Listener kiểm địa
chỉ đó đang có trên interface LAN, khớp với IP SAN của chứng chỉ và
bind socket vào đúng interface. TLS và tài khoản Web được cấp riêng
cho thiết bị. Khoá ký bundle chỉ có ở nơi build.
[Schema cấu hình Horus](../../../schemas/horus-web-ota-v1.schema.json).

Từ r21, gõ địa chỉ IP LAN trong trình duyệt sẽ vào trang cập nhật.
TCP 80 trên LAN trả `302` cho `GET` và `HEAD`, với `Location` luôn là
`https://<IP-LAN>/` từ cấu hình đã xác thực. URL đích dùng IP được cấp
cho Horus, kể cả khi request mang Host, đường dẫn hoặc query khác.
Cổng 80 trả `405` cho phương thức khác và `400` khi `GET` hoặc `HEAD`
có body. Phiên đăng nhập, upload và job OTA chạy qua HTTPS 443.

Recipe thêm rule IPv4 TCP 80 và 443 cho interface LAN từ cùng hardware
profile vào cấu hình nftables của ảnh. Cả hai listener cùng bind vào
IP và interface LAN. Service Web không tự sửa firewall.

## Bật Web OTA sau khi nạp factory

1. Xác nhận Horus có địa chỉ IPv4 LAN và NTP đã đồng bộ. Đưa file chứng
   chỉ TLS có IP SAN là địa chỉ LAN đó và khóa TLS tương ứng vào nơi
   root trên board có thể đọc. Máy quản trị cần tin cậy CA cấp chứng chỉ.
2. Chạy một lần ở dấu nhắc root và nhập mật khẩu quản trị Web khi được hỏi.

   ```sh
   python3 -I -B /usr/libexec/sbk-edge/sbk-horus-web-provision.py \
     --address 192.168.3.104 --cert /path/to/horus.pem \
     --key /path/to/horus.key --admin admin
   systemctl start sbk-horus-web.service
   ```

   Thay địa chỉ ví dụ bằng IP LAN cố định hoặc DHCP reservation của board.
   Cấu hình và chứng chỉ Web nằm trên `/data/horus-web`, dùng chung qua
   các lượt OTA A/B. Nạp ảnh factory sẽ khởi tạo lại userdata.
   Cấu hình r19 dùng cổng 8443 thuộc ảnh cũ. Cấp lại cấu hình bằng
   lệnh trên sau khi nạp factory.
3. Từ LAN, gõ địa chỉ IP hoặc mở URL HTTPS đã in, đăng nhập, chọn
   gói `.raucb` và đợi trạng thái
   xác minh. Bấm **Cài và khởi động lại** để vào maintenance và thử slot
   mới. Sau khi Horus lên lại, mở cùng URL bằng trình duyệt đó và đăng nhập
   để xem kết quả. Job được lưu theo origin trong trình duyệt.

Ảnh factory và bundle phải thuộc cohort ký của ảnh đang chạy.
Giới hạn upload là 50 MiB. Cài đặt trên ảnh LAB dùng kho archive compact
có giới hạn theo slot. Nếu Root từ chối do quota hoặc do job chưa khép
được, xem nhật ký của chủ OTA, Root và Supervisor trước khi thử tiếp.

## Quyền và trạng thái

- Manager Web chạy dưới UID 1104. Dịch vụ dùng lại session và upload
  streaming của PL10, kiểm admin và Origin ở backend. Web chuyển header
  định danh job, SHA-256, số byte và nội dung sang socket Unix. Root owner
  kiểm UID peer và Web kiểm UID 0 của phía nhận.
- Chủ OTA lưu một bundle trên p9 và chuyển quyền giữ bản này cho staging
  Root qua thao tác cùng filesystem. Root xác minh RAUC, platform và
  inactive slot. Supervisor tạo plan từ release Root xác minh và bind
  hold/prepare của Manager vào cùng job. Root kiểm đủ compatibility
  của release, cấu hình, archive và boot trước khi cấp quyền ghi.
- Ngay trước ghi slot, Root yêu cầu Runtime đã được Supervisor đo danh
  tính dừng polling. Runtime đóng polling worker và trả chứng nhận qua
  kênh Unix kế thừa. Root kiểm SCM credentials và pidfd trong lúc cấp
  phép ghi. Root vẫn là chủ duy nhất ghi, đọc lại và công bố installed
  reference. Khi đã có receipt đọc lại và chỉ bước công bố gặp lỗi
  bằng chứng tạm thời, Supervisor mở lại Manager của cùng job để Root
  thử công bố trên receipt đã lưu. Chuỗi Manager/Root giữ cấu hình
  nguồn đến khi trạng thái boot ổn định.
- `installed` là đã công bố installed reference. `trial` là đã boot để
  thử. `confirmed` cần stable boot tại đích và Root lưu receipt. Khi
  hai lượt trial hết, giữ slot nguồn và báo `rolled_back` sau khi nhả
  source hold. Web đọc lại trạng thái cùng job trên p9.
- Upload ngắt hay hash sai không cấp quyền ghi. Gửi lại cùng ID,
  SHA-256 và số byte dùng lại trạng thái. Khi lệnh cài đã bắt đầu nhưng
  chưa rõ kết quả, giữ job để kiểm tra bằng chứng trước khi khôi phục.

| Route | Đầu vào |
| --- | --- |
| `POST /api/v1/auth/session` | JSON `username`, `password` từ đúng Origin. |
| `POST /api/v1/ota/upload` | Cookie admin, Origin HTTPS LAN, `X-OTA-Job` 32 ký tự hex, `X-OTA-SHA256` 64 ký tự hex và raw bundle theo `Content-Length`. |
| `GET /api/v1/ota/status` | Cookie admin và cùng `X-OTA-Job`. |
| `POST /api/v1/ota/install` | Cookie admin, Origin HTTPS LAN và cùng `X-OTA-Job`. Body rỗng. |

Tải bundle bằng `Content-Type: application/octet-stream`, giới hạn
52.428.800 byte. Sau upload thành công, poll status đến `verified`
rồi mới yêu cầu install. `202` và `installing` cho biết owner đã bắt
đầu xử lý. Khi Wi-Fi của máy khách hoặc kết nối LAN bị ngắt, đăng nhập
lại nếu cần rồi truy vấn cùng job ID. `confirmed` hoặc `rolled_back`
là kết quả quan sát được của luồng boot. Response auth có `error`,
response của owner có `state`.
[OpenAPI OTA Horus](../../../schemas/api/horus-ota-v1.openapi.json).

```sh
journalctl -b -u sbk-horus-web.service -u sbk-horus-web-ota.service \
  -u sbk-horus-ota-root.service -u sbk-horus-ota-supervisor.service --no-pager
/usr/libexec/sbk-edge/sbk-edge-horus-root status
```

## Build và kiểm

Build target `sbk-edge-horus-root`, `sbk-edge-horus-web` và
`sbk-edge-runtime-service` bằng toolchain Horus ARM64. Recipe
`horus_ota_deployment.py install-web` cài ba executable đã strip,
systemd units, HTML và script cùng vào cây rootfs trước khi nén và
ký cohort. Dùng `check_web_ota_vmware.py` để kiểm HTTP 80 chuyển hướng
đến HTTPS 443, cô lập WAN, quyền upload, xác minh, confirm, rollback
và đọc kết quả theo job. Fixture
tách confirm và rollback từ cùng đĩa đã cài B1 và arm đủ hai vé. Dùng
`check_compact_vmware.py --scenario b8-post-web --probe-order` kiểm
B8 trên bản sao của disk B1 đã được Web xác nhận. Hai trình kiểm đo
RAM trong guest 256 MiB. Kết quả trên Horus thật cần một lượt nghiệm thu
riêng.

## Kết quả r19 trên VMware

- LAN HTTPS qua được xác thực quản trị viên. WAN, phiên thiếu quyền,
  Origin sai, truyền ngắt, hash sai, chữ ký sai và layout sai đều bị từ
  chối. Gửi lại đúng job B1 trả cùng trạng thái.
- Runtime xác nhận dừng polling. Root ghi và đọc lại slot B. Công bố
  installed reference gặp lỗi tạm thời ở truy vấn Manager, sau đó công bố
  thành công từ receipt đã lưu. Lượt B đầu chưa xác nhận
  (`media_error=15`, `startup_mismatch`). Lượt B thứ hai xác nhận. Sau
  boot lạnh, Web trả `confirmed` cho slot B ổn định ở generation 2.
- Bản sao từ cùng trạng thái đã arm tiêu đủ hai vé khi không có NTP.
  Web trả `rolled_back` tại slot A ổn định ở generation 1. A2 đóng B8
  trên bản sao của nhánh B đã confirm. Replay sau reboot giữ nguyên
  hash p3–p7 và registry. Revision registry tăng từ 8 lên 9 đúng một
  lần ở bước đóng.
- `update.img` đo 238.225.994 byte. Layout kèm GPT dự phòng đo
  253.772.288 byte. Guest QEMU ARM64 trong VMware có RAM 256 MiB,
  `MemAvailable` thấp nhất 76.496 KiB, swap 0 và không có OOM.

[Ảnh factory, bộ ký LAB và báo cáo CP2](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r19/checkpoint.json).

## Kết quả r20 trên VMware

- Từ LAN, client vào HTTPS 443 với Host và Origin không có hậu tố cổng.
  WAN TCP 443 và LAN TCP 8443 bị chặn. Các ca phân quyền, Origin sai,
  upload ngắt, sai hash, sai chữ ký, sai layout và gửi lại cùng job đạt.
- Lượt confirm đầu tiên báo `startup_mismatch` ở cả hai trial và về A.
  Khi chạy lại từ đúng snapshot đã arm, Root xác nhận B1 ở trial đầu.
  Web đọc `confirmed` ở B generation 2 sau boot lạnh. Nhánh tắt NTP
  dùng cùng snapshot, tiêu hai vé rồi trả `rolled_back` ở A generation 1.
- Sau khi Web báo confirm, đóng B8 bằng A2 và replay sau reboot trên
  bản sao của đĩa đó. Registry tăng 8 lên 9 ở bước đóng. Replay giữ
  nguyên hash p3–p7 và registry sau đóng.
- `update.img` đo 238.225.994 byte, layout kèm GPT dự phòng đo
  253.772.288 byte. Guest QEMU ARM64 trong VMware chạy với 256 MiB.
  `MemAvailable` thấp nhất 86.220 KiB, swap 0, không có OOM.

[Ảnh factory, bộ ký LAB và báo cáo CP2](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r20/checkpoint.json).

## Kết quả r21 trên VMware

- HTTP LAN cổng 80 trả `302` cho GET và HEAD. Host khác, đường dẫn
  và query không đổi đích `https://10.0.3.15/`. Client theo chuyển
  hướng tới HTTPS 443 và xác minh chứng chỉ. GET có body và POST vào
  các route đăng nhập, upload, cài đặt bị từ chối ngay khi đọc header.
  WAN TCP 80/443 và LAN TCP 8443 đều bị chặn.
- Supervisor thử lại bước prepare và khôi phục công bố installed
  reference từ receipt. B1 confirm ở trial đầu, Web trả `confirmed`
  ở B generation 2 sau boot lạnh. Nhánh dùng cùng snapshot đã arm
  tiêu đủ hai vé khi ngắt NTP và Web trả `rolled_back` ở A generation 1.
- A2 đóng B8 từ bản sao nhánh B đã confirm. Registry tăng từ revision
  8 lên 9 ở bước đóng. Replay sau reboot giữ nguyên hash p3–p7 và
  registry sau đóng. Fixture đổi thứ tự dò thiết bị giữa hai lượt.
- `update.img` đo 238.225.994 byte, layout kèm GPT dự phòng đo
  253.772.288 byte. Guest QEMU ARM64 trong VMware chạy với 256 MiB.
  `MemAvailable` thấp nhất 82.092 KiB, swap 0, không có OOM.

Ảnh factory r21 dùng bộ ký LAB r21. Cần cấp lại TLS và tài khoản
quản trị sau khi nạp factory.
[Ảnh factory, bộ ký LAB và báo cáo CP2](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261216-r21/checkpoint.json).

## Kiểm chuyển hướng r21 trên Horus thật

Horus factory r21 đã đồng bộ Chrony và nghe HTTP 80, HTTPS 443 tại
LAN `eth1` (`192.168.3.104`). Từ Windows, GET và HEAD tại IP LAN trả
`302` đến `https://192.168.3.104/`. Client theo chuyển hướng, xác
minh IP SAN bằng chứng chỉ công khai của thiết bị và nhận `200` ở
trang Web và lúc đăng nhập `admin`. Client kiểm cookie có `Secure`,
`HttpOnly` và `SameSite=Strict`, sau đó kết thúc phiên kiểm thử.
Kho tin cậy mặc định của client vẫn báo chứng chỉ tự ký.

Lượt board đầu kiểm cấu hình TLS, chuyển hướng và đăng nhập Web.
[Bằng chứng Windows](../../../build/evidence/horus-r21-board-web-20261216/windows-web-check.json) ·
[Trạng thái board](../../../build/evidence/horus-r21-board-web-20261216/board-web-status.txt).

Lượt cài B1 sau đó dùng Web trên cùng board r21. Gói B1 đúng SHA-256
được xác minh cho slot B. Sau khi bắt đầu cài qua Web, COM9 ghi
`SBK_TRIAL slot=B`, rồi `SBK_STABLE slot=B` ở lần boot kế tiếp.
Web trả `confirmed` cho cùng job. SSH xác nhận release `B1`,
`sbk.slot=B`, `sbk.trial=0`, NTP `Normal` và không có systemd unit
failed.
[Nhật ký COM9](../../../build/evidence/horus-r21-board-b1-20261216/live-job-and-boot.log) ·
[Trạng thái job Web](../../../build/evidence/horus-r21-board-b1-20261216/web-job-status.log) ·
[Boot ổn định B1](../../../build/evidence/horus-r21-board-b1-20261216/ssh-slot-b-stable.txt).

Từ slot B đã confirm qua Web, lượt B8 trên cùng Horus dùng A2 đúng
bộ ký r21. Supervisor chuẩn bị A2 cho slot A rồi hủy trước ghi. Lần
đóng B8 tăng registry từ revision 8 lên 9. Replay trong cùng boot và
sau reboot đều trả `outcome:0` cho cùng operation. SHA-256 của p3–p7
khớp từ trước prepare đến hết lượt kiểm. Sau lần đóng, registry giữ
nguyên cả revision và SHA-256 qua reboot và replay. Reserve và prepare
lại A2 bị từ chối. Horus kết thúc ở slot B ổn định, generation 2, 0 vé.
[Checkpoint B8 trên Horus r21](../../../build/evidence/horus-r21-board-b8-20261216/checkpoint-b8.json).

## Phạm vi chốt bench r21

**Đã chốt nghiệm thu bench** cho bộ `horus-r1-ota-compact-256-20261216-r21`
ký bằng CA LAB. Đã đối chiếu đủ SHA-256 của bộ bàn giao.

| Phạm vi kiểm | Kết quả |
| --- | --- |
| CP2 VMware | Chuyển hướng HTTP 80 sang HTTPS 443 trên LAN, cô lập WAN, các ca từ chối upload, confirm và rollback B1, đóng và replay B8 với A2 đều đạt. [Checkpoint VMware](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261216-r21/checkpoint.json) |
| Web trên Horus thật | Chuyển hướng và đăng nhập quản trị đạt. B1 cài qua Web và confirm slot B, generation 2. [Kiểm Web](../../../build/evidence/horus-r21-board-web-20261216/windows-web-check.json) · [Job confirm](../../../build/evidence/horus-r21-board-b1-20261216/web-job-status.log) |
| Rollback B1 trên Horus thật | Lượt factory riêng tiêu đủ hai vé, về A generation 1, còn 0 vé. Web trả `rolled_back` cùng job. NTP đã phục hồi và source hold đã nhả. [Checkpoint rollback](../../../build/evidence/horus-r21-board-web-rollback-nextboot-20261223-ecc41c48/checkpoint-web-rollback.json) |
| B8 với A2 trên Horus thật | Registry tăng 8 → 9 khi đóng. Replay sau reboot giữ nguyên hash p3–p7 và registry sau lần đóng. [Checkpoint B8](../../../build/evidence/horus-r21-board-b8-20261216/checkpoint-b8.json) |
| Ngân sách ảnh | `update.img` 238.225.994 byte và layout kèm GPT dự phòng 253.772.288 byte. Guest VMware 256 MiB có `MemAvailable` thấp nhất 82.092 KiB, swap 0 và không có OOM. [SHA256SUMS](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261216-r21/SHA256SUMS) |

Hồ sơ rollback giữ log trực tiếp của lượt B cuối và boot A. Việc nhả
source hold cho cùng receipt arm xác minh hai vé đã tiêu trong journal
eMMC. Horus kết thúc lượt rollback ở factory r21, slot A ổn định.

### Tái hiện rollback B1 qua Web

Dùng một lượt factory r21 sạch ở slot A và B1 cùng bộ ký. Cài qua Web,
tạo điều kiện NTP không đồng bộ trong hai lượt trial và lưu log COM9.
Khi về A ổn định generation 1, còn 0 vé, phục hồi nguồn NTP và xác nhận
Web trả `rolled_back` cho cùng job. Kiểm nhả source hold và health sau
khi NTP đồng bộ. Nạp lại factory khởi tạo lại userdata, staging và archive.

Có thể giữ cả hai dây mạng trong ca rollback. Từ factory đang đồng bộ,
lưu `sources.conf` ra `/data/os/chrony/sources.conf.pre-r21-web-rollback`
và để file nguồn đang dùng trống trên đĩa. Giữ nguyên tiến trình Chrony
của boot hiện tại, không reload hay restart trước khi cài B1. Đối chiếu
PID, `Leap status: Normal`, nguồn được chọn và health sau khi chuẩn bị.
Kiểm cấu hình hiệu lực trên đĩa không còn nguồn để Chrony đọc ở cả hai
lượt thử B. Khi COM9 ghi `SBK_STABLE slot=A` sau hai lượt B, phục hồi
file nguồn đã lưu, restart Chrony và xác nhận Web trả `rolled_back`
cho cùng job.

### Rollback B1 qua Web trên Horus r21 ngày 23/12/2026

Cài B1 từ Web trên factory r21, giữ nguyên hai dây Ethernet. Ở lượt B
cuối, COM9 đọc Root báo `trial:true`, 0 vé còn lại và Chrony chưa đồng
bộ. COM9 ghi reboot tự động, U-Boot chọn `SBK_STABLE slot=A` và kernel
boot A với `sbk.trial=0`. Root ở A generation 1. Bản `log.txt` của người
chạy bench chưa cập nhật. Bằng chứng về hai vé đã tiêu là trạng thái
lượt B cuối và việc Root chấp nhận nhả source hold theo receipt arm của
cùng job. Luồng này kiểm hai vé đã tiêu trong journal eMMC.

Đã phục hồi đúng SHA-256 của file nguồn NTP và Chrony trở về `Normal`.
Windows đăng nhập qua TLS đã xác minh và nhận HTTP 200 `rolled_back`
cho job `6336432842edde4b0c9af328aae6e9a3`. Source hold được nhả,
Manager, Runtime và Connector đều healthy, systemd có 0 unit lỗi.
Ca này hoàn tất phần rollback qua Web trên board thật của bench r21.
[Checkpoint rollback Web r21](../../../build/evidence/horus-r21-board-web-rollback-nextboot-20261223-ecc41c48/checkpoint-web-rollback.json).
