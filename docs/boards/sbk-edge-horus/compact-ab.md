# Horus R1 eMMC 256 MB với rollback A/B

Build lab `horus-r1-compact-ab-02` dùng kernel và module Linux 6.1.118 R1,
hai boot FIT zboot và hai rootfs SquashFS XZ. Bootloader gốc của Forlinx
đọc env CRC 32 KiB ở offset 12 MiB. Bản build đưa boot script vào env,
đọc FIT theo slot và lấy PARTUUID của rootfs từ GPT khi boot. Mỗi FIT
cũng chứa tham chiếu ROOT đã kiểm của layout.

## Layout

| Vùng GPT | LBA đầu (hex) | Dung lượng |
| --- | ---: | ---: |
| `uboot` | `0x04000` | 4 MiB |
| `env` | `0x06000` | 4 MiB |
| `misc` | `0x08000` | 4 MiB |
| `boot` | `0x0A000` | 24 MiB |
| `rootfs` | `0x16000` | 32 MiB |
| `boot_b` | `0x26000` | 24 MiB |
| `rootfs_b` | `0x32000` | 32 MiB |
| `userdata` | `0x42000` | 48 MiB |
| `ota_stage` | `0x5A000` | 56 MiB |

Layout cần **247.480.832 byte** tính cả khoảng loader đầu, các phân vùng
và GPT dự phòng. Còn **8.519.168 byte** ở trần 256.000.000 byte. Gói khởi
tạo hai rootfs giống nội dung, hai FIT khác thông tin slot, userdata
ext4 và staging ext4. File `update.img` là **201.914.954 byte**.
Cứu board qua USB Loader/Maskrom.
[Layout nguồn](../../../packaging/buildroot/board/horus-r1-compact-ab/parameter.txt).

## Chọn và xác nhận slot

- Bộ chọn giữ hai bản ghi slot ổn định có CRC trong `misc`. Firmware
  khởi tạo A ổn định và hai lượt trial trống. Lệnh lab của root
  `horus-bootctl arm B` đặt hai lượt thử cho B khi hệ thống đang chạy A
  ổn định. Cơ chế tương tự để thử A từ B. Lệnh chỉ đặt lịch thử slot.
- Trước khi nhảy vào FIT trial, U-Boot xóa một lượt thử rồi đọc lại
  sector đã xóa. Nếu đọc/ghi lượt thử thất bại, bộ chọn dùng slot ổn định.
  Nếu FIT trial trả lỗi, bộ chọn thử slot ổn định ngay. Nếu hai lần boot
  thử bị reset hoặc không xác nhận, lượt sau chọn slot ổn định.
- Service xác nhận kiểm rootfs chỉ đọc, đúng thiết bị của slot chạy,
  `/data`, `sbk-data.service` và NetworkManager. Hai bản ghi ổn định và
  hai lượt thử nằm ở các offset khác nhau, cách 64 KiB. Xác nhận ghi và
  đồng bộ một bản ghi mới rồi đọc lại. Nếu một bản ghi lỗi CRC, dùng
  bản còn hợp lệ. Hành vi khi cắt nguồn trên eMMC thật cần kiểm trên board.
- Kernel dùng thời hạn panic và root delay hữu hạn. Pre-init reboot
  khi phát hiện lỗi trong trial. PID 1 cấu hình watchdog nếu driver và
  phần cứng đáp ứng. Cần thử treo trước PID 1 trên board để biết watchdog
  bắt đầu bảo vệ từ thời điểm nào.
- Stage được provision ext4 và dành cho updater tương lai. Bản này
  triển khai rollback lab giữa hai hệ điều hành cài sẵn, phần nhận gói
  OTA có chữ ký và ghi inactive slot chưa tích hợp.

## Chạy build

Windows giữ recipe và layout. Ubuntu VM dùng BSP đã chuẩn bị, baseline
`linux61-r1-base-04`, headless `horus-r1-headless-05` và host toolchain
từ lượt headless. Runner so hash đầu vào, biên dịch boot-state tool
ARM64, build FIT, đóng RKFW và mở lại để so payload. Dùng tên output mới.

```bash
repo=/mnt/hgfs/sbk_ok3562_repo
out=/mnt/hgfs/sbk_horus_artifacts
python3 -B "$repo/tools/boards/sbk-edge-horus/build_linux61_ab.py" \
  --prepared-work "$SBK_PREPARED_WORK" --toolchain "$SBK_HEADLESS_HOST" \
  --baseline "$out/linux61-r1-base-04" --headless "$out/horus-r1-headless-05" \
  --repo-commit "$SBK_REPO_COMMIT" --output "$out/horus-r1-compact-ab-new"
```

Đã kiểm GPT chính và dự phòng trên file đĩa 256.000.000 byte, so từng
payload khi đọc lại từ GPT, đọc lại FIT và giải nén kernel để đối chiếu
hash, kiểm filesystem và ARM64 userspace qua QEMU. Bộ kiểm recipe
51/51 gồm mẫu lỗi ghi lượt thử, thử hai lần rồi chọn A trong mô hình
shell, và bản ghi C bị lỗi CRC trên file test. Chưa chạy U-Boot này
trên board, chưa kiểm boot A/B, reset, watchdog hoặc mất nguồn thật.
Windows đã đọc lại firmware và so SHA-256 cùng snapshot recipe. HEAD
Windows `3a1c988`, build từ working tree, chưa commit/CI. Lượt 02 lấy
UUID phân vùng trực tiếp ở U-Boot và kiểm thiết bị root thực tế trước
khi xác nhận boot. Giữ log và manifest lượt 01 để truy vết.

## Nạp và kiểm bench

Lần nạp layout mới ghi lại GPT và userdata. Sao lưu dữ liệu ra ngoài
board trước. Đưa OK3562-C vào **LOADER** và chọn **Upgrade Firmware →
Firmware → update.img → Upgrade** trong RKDevTool v3.37. Dùng COM9 để
xác nhận log `SBK_STABLE slot=A`, sau đó kiểm `/proc/cmdline` có
`sbk.slot=A`, `sbk.trial=0`, và `/data` mount từ userdata mới.

Từ phiên root trên bench, `horus-bootctl status` đọc trạng thái.
Để thử fallback, tạo marker root-owned
`/data/os/horus-lab-reject-trial`, chạy `horus-bootctl arm B` rồi reboot.
Kỳ vọng COM9 báo hai lượt thử B rồi quay về A, dữ liệu dưới `/data` vẫn
đọc được. Bỏ marker khi kiểm xác nhận thành công. Phiên `sbk-maint` chỉ
dùng để đọc tình trạng. Các thao tác trial cần phiên root được cấp trên
console lab.

[Firmware](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/SHA256SUMS) ·
[Log build](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/build.log)

## Kế hoạch DTS riêng cho Horus

Đã duyệt và thực hiện CP0–CP2 trên Ubuntu VMware. Mốc so sánh là
`horus-r1-compact-ab-02`. Manifest cho thấy hai slot dùng cùng kernel, và
mỗi DTB có `bootargs` trỏ đúng PARTUUID của slot tương ứng. Cần giữ mốc
này để có thể đối chiếu một thay đổi DTS riêng. Phần tối ưu bắt đầu từ
`OK3562-C-linux.dtb` của BSP R1 đã pin và DTS tương ứng.

| Mốc | Việc làm và điều kiện qua |
| --- | --- |
| **CP0 · Chốt node và phụ thuộc** | Ghi rõ revision carrier. Lập bảng node giữ/tắt, kiểm `compatible`, console `ttyFIQ0`, eMMC, hai GMAC/PHY, UART2/UART9, RTC, watchdog, USB recovery và clock/regulator/pinctrl dùng chung. Đối chiếu switch và mapping RS485 từ đúng revision trước khi ghi `hardware.json`. Với chức năng chưa rõ dùng chung như GPIO, CAN và SD, giữ theo kết quả rà phần cứng. |
| **CP1 · Biên dịch DTB ứng viên** | Đặt patch DTS riêng dưới `packaging/buildroot/board/horus-r1-compact-ab/`. Dự kiến cập nhật `build_linux61_ab.py`, phần `boot_fit` dùng chung và unit recipe liên quan. Compile bằng toolchain BSP R1 trong cây riêng. Kiểm chênh lệch node bằng `dtc`/`fdtget`; payload kernel, rootfs, loader và layout giữ theo baseline. Kiểm patch/DTB sai nguồn, sai model hoặc thiếu node bắt buộc bị từ chối. |
| **CP2 · Đóng gói và kiểm trên VM** | Đóng cùng DTS ứng viên vào hai FIT, giữ `bootargs`/PARTUUID theo từng slot. Mở lại RKFW/GPT/FIT, kiểm cả hai payload và tính trần 256.000.000 byte cho file và toàn layout. Chạy các ca recipe A/B bị ảnh hưởng. Xuất `update.img` với build ID mới và kèm manifest, log, SHA-256. |

Giữ tương thích layout và schema dữ liệu. Gate board gồm boot A, `/data`,
hai Ethernet, RS485, RTC, watchdog, thử B và fallback A, rồi đường cứu
USB Loader/Maskrom. Dùng log COM9 của bản `compact-ab-02` làm mốc khi có.
## Kết quả DTS tối giản trên Ubuntu VMware

Build LAB `horus-r1-compact-ab-dts-01` áp overlay
[`horus-ok3562-c-minimal.dts`](../../../packaging/buildroot/board/horus-r1-compact-ab/horus-ok3562-c-minimal.dts)
lên DTB đã xác minh của từng slot. Overlay đặt `status = "disabled"` ở
31 node đang khả dụng của cụm hiển thị, hai chip cảm ứng, các đầu camera
và đường CSI/CIF/ISP, card RK809 audio và cổng SAI của nó. Giữ controller
I²C chung với RTC RX8010 và bộ mở rộng GPIO PCAL6524. Console `ttyFIQ0`,
eMMC, hai GMAC/PHY, UART2/8/9, USB, watchdog, CAN, các node pinctrl,
regulator và clock được giữ theo cây gốc.

`build_linux61_ab.py --dts-parent <thư-mục-compact-ab-02>` yêu cầu
manifest và firmware gốc đã pin bằng SHA-256. Recipe biên dịch overlay
bằng `dtc` của BSP rồi áp bằng `fdtoverlay`. Phép so toàn bộ cây
sau chuẩn hóa xác nhận chỉ các thuộc tính `status` đã duyệt đổi.
Hai cây kết quả chỉ khác bootargs theo slot. Mỗi FIT tiếp tục dùng kernel
LZ4, resource, template Rockchip zboot, PARTUUID và bootargs của slot gốc.
Không có migration schema hay đổi layout. Build ID mới nằm trong manifest
ngoài. Metadata trong SquashFS vẫn thuộc `horus-r1-compact-ab-02`
vì rootfs được giữ byte-for-byte.

| Mốc | Kết quả |
| --- | --- |
| **CP0** | Đối chiếu đúng model/compatible của BSP Forlinx OK3562-C R1, alias UART/eMMC/GMAC và phụ thuộc của ngoại vi. Revision carrier, switch và mapping RS485 vật lý chờ kiểm bench. |
| **CP1** | 6/6 ca native đạt. Trên hai FIT gốc, kiểm đủ 31 thay đổi status và giữ 18 node trọng yếu. CP1 compile cùng DTC BSP R1 1.6.1 `g0a3a9d34`. |
| **CP2** | 57/57 ca recipe đạt. Mở lại RKFW và hai FIT, xác minh checksum từng payload, cả hai kernel đã giải nén và hai rootfs khớp byte so với mốc. Kiểm GPT chính/dự phòng, SquashFS, ext4 và smoke ARM64 user-mode trên rootfs. Hai tệp phân vùng thay đổi là `boot.img` và `boot_b.img`. |

Ảnh **201.914.954 byte**, layout gồm GPT dự phòng **247.480.832 byte**.
SHA-256 ảnh `ae98abdb5741b2a921bf71a42826c1d69d67a18fbfb94996b02a5fbb639e2328`.
CP2 chạy trên VM, chưa có kết quả boot U-Boot/SoC, rollback, watchdog và
RS485 trên board. Boot bench dùng danh sách phía trên và đối chiếu DTB
đang chạy trước khi kết luận từng đường phần cứng. Bản này là ảnh LAB,
chưa tích hợp installer OTA ký.

[Firmware DTS](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/SHA256SUMS) ·
[Log build](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/build.log) ·
[Bằng chứng đọc lại](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/evidence/cp2-final-readback.log)

## Horus R1 · UUID rootfs trong resource FIT

Sau khi khôi phục GPT và môi trường U-Boot của ảnh `compact-ab-dts-01`,
board boot qua `SBK_STABLE slot=A` và mount `userdata` tại `/data`.
Qua COM9, `part uuid mmc 0:5` và `0:7` trả UUID đầy đủ. Biến U-Boot
`bootargs` trước khi gọi `boot_fit` cũng có UUID đầy đủ. Linux lại nhận
`root=PARTUUID=614e0000-0000`, tiền tố chung của A và B. Mở resource của
FIT đã ghi cho thấy `/chosen/bootargs` trong `rk-kernel.dtb` vendor chứa
chính tham số đó. [Log COM9 trước bản sửa](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-dts-pl10-bench-20261211-r1/readback-support/com9-slot-a-after-env.log).

Recipe DTS bỏ đúng một token `root=PARTUUID=614e0000-0000` ở DTB vendor
trong resource của mỗi FIT. Recipe kiểm cấu trúc RSCE, giới hạn vùng dữ
liệu và checksum các mục trước khi sửa. Recipe giữ vị trí mục, cập nhật
độ dài DTB và checksum SHA-1 của mục này rồi tạo lại SHA-256 cho thành
phần resource của FIT. DTB Linux vẫn mang PARTUUID đầy đủ theo slot.
So manifest trước/sau xác nhận hai payload thay đổi là `boot.img` và
`boot_b.img`, dùng cùng vùng GPT và UUID rootfs.

Ngày 11/12/2026, Ubuntu VMware chạy 60/60 ca native. Hai FIT đã được
mở lại bằng công cụ BSP để đối chiếu DTB, checksum từng lớp, vị trí
sector, hai logo và kernel. Repack cũng kiểm GPT/SquashFS/ext4 trên file
đĩa và smoke QEMU ARM64 user-mode trên rootfs. Gate boot và rollback
của bản sửa chờ bench Horus. [Manifest bàn giao](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/handoff.json) ·
[Log kiểm FIT](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/evidence/fit-readback.log).

Ảnh RKFW đầy đủ đóng lại từ đúng hai FIT đã nghiệm thu và các payload
của ảnh `compact-ab-dts-01`. Gói có loader, tham số GPT, `env`, `misc`,
hai cặp boot/rootfs, `userdata` khởi tạo và `ota_stage`. Lượt mở lại
trên Ubuntu VMware đối chiếu SHA-256 toàn bộ payload và kiểm mô hình
GPT. [Ảnh update.img](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-r1/update.img) ·
[Manifest full](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-r1/build-manifest.json).

Gói full trước có mục `env` trong package-file. Lượt Upgrade trên Windows
báo `Gpt=0` và readback eMMC cho thấy sector protective MBR bị xóa trống.
Gói `full-gpt-r2` dùng tên mục `ENV` để công cụ chọn đường tạo GPT.
Afptool ánh xạ payload `env.img` vào LBA `0x6000` và GPT giữ nhãn
`env` từ parameter. Kiểm offline bằng công cụ BSP cho `gpt=1`, PMBR
`55 AA`, CRC GPT chính hợp lệ, đầy đủ PARTUUID hai rootfs và đúng SHA
cả chín payload khi đọc theo LBA. Nghiệm thu trên Windows cần xác nhận
`Gpt=1` và đọc lại cả GPT chính, GPT dự phòng sau Upgrade. [Gói full-gpt-r2](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/build-manifest.json).

Lượt Upgrade `full-gpt-r2` trên Horus ngày 11/12/2026 báo `Gpt=1`
và thành công. COM9 xác nhận kernel đọc p1–p9, chọn A ổn định với
PARTUUID đầy đủ, mount rootfs p5 chỉ đọc và userdata ext4 trên p8.
Readback trực tiếp trên Linux xác nhận `/data` ext4 `rw` đúng p8
ở A. Lượt boot FIT B trực tiếp xác nhận PARTUUID B đầy đủ, rootfs p7
và `/data` vẫn ext4 `rw` trên p8. Sau khi arm B từ A, hai lượt trial
đã boot B trên p7. Health check từ chối xác nhận trong ca có marker LAB.
Board tự reboot sau mỗi lượt rồi chọn A. Trạng thái cuối là
`running=A trial=0 stable=A generation=1 attempts_left=0` và `/data`
ext4 `rw` trên p8. Người chạy bench đã xác nhận dọn
`/data/os/horus-lab-reject-trial`. Bản ghi PMBR/GPT riêng sau nạp còn chờ kiểm.
[Log rollback](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-rollback-b-b-a.log) ·
[Log Upgrade](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/rkdevtool-full-gpt-r2-upgrade.log) ·
[Log COM9 A](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-full-gpt-r2-slot-a.log) ·
[Readback COM9 B](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-slot-b-direct-boot.txt).

### Ghi hai FIT và kiểm rootfs thật trên Horus

Trên Windows, giữ `RESET_AFTER_DOWNLOAD=FALSE` trong RKDevTool. Từ Linux
chạy `sync` rồi vào Maskrom bằng K5 và K6. Dùng **ExportImage** sao lưu
hai FIT hiện có theo bảng sau. So với `previous_sha256` trong manifest
bàn giao trước khi ghi. Đổi tên sau mỗi lần xuất để giữ đủ hai file.

| FIT | LBA ghi/đọc | Số sector đọc | Kích thước |
| --- | --- | --- | --- |
| `boot_b.img` | `0x00026000` | `0x0000A874` | 22.079.488 byte |
| `boot.img` | `0x0000A000` | `0x0000A874` | 22.079.488 byte |

Chọn **Download Image → Write by Address**, EMMC và duy nhất dòng
FIT cần ghi. Ghi B và đọc lại trước, sau đó ghi A và đọc lại cả hai
vùng. So SHA-256 của hai file với [SHA256SUMS](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/SHA256SUMS)
trước khi nhấn K6 để boot. Thứ tự B trước bảo toàn bản A đang hoạt động
trong lần ghi đầu.

Sau reset, COM9 cần có `SBK_STABLE slot=A`, cmdline có `sbk.slot=A`,
`sbk.trial=0` và PARTUUID A kết thúc bằng `54a9`. Thiết bị root đang
mount phải là `mmcblk0p5`. Xác minh `/data` mount ext4 `rw` từ
`mmcblk0p8` có nhãn `userdata`, với `data.mount` và
`sbk-data.service` đều active.

Sau khi A đạt, kiểm B một lần từ dấu nhắc U-Boot trên COM9 bằng
`mmc dev 0`, `setenv sbk_booting 0`, `run sbk_boot_b`. Luồng này
đọc FIT B theo script và giữ lựa chọn A trong journal. Kiểm
`sbk.slot=B`, UUID đầy đủ kết thúc bằng `54aa`, root thực
`mmcblk0p7` và `/data` từ đúng `userdata`. Sau khi lưu log B,
`sync` và reset để trở về A ổn định. Chỉ bắt đầu thử rollback bằng
ticket B sau khi có đủ bằng chứng A và B.

## Bàn giao một lượt kiểm Horus

Có thể bắt đầu kiểm I/O trên A ổn định của `full-gpt-r2`. COM9 đã có
bằng chứng A/p5, B/p7 và rollback B → B → A với `/data` trên p8. Ca
trial B khỏe tự xác nhận, rồi boot lại với `stable=B trial=0`, vẫn chờ log
riêng theo mục 3 của checklist. Gói PL10 đã qua kiểm ABI với SquashFS có
cùng SHA-256 với hai rootfs `full-gpt-r2`. Lấy riêng archive ARM64 để
chạy bench trên board hiện tại. Firmware trong ZIP bàn giao cũ là
`compact-ab-dts-01`. [Gói PL10](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/horus-r1-pl10-arm64-20261211-r1.tar.gz) ·
[Checklist và lệnh staging](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-dts-pl10-bench-20261211-r1/BAT_DAU.md) ·
[Biên bản](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-dts-pl10-bench-20261211-r1/BIEN_BAN_HORUS.md).

### PL02 trên Horus đang chạy

Bật lưu log COM9 ở 115200 8N1, tắt flow control. Ghi revision carrier,
boot ID và đầu ra chỉ đọc bên dưới. Kiểm hai RJ45 bằng một peer Ethernet
đã biết, trước hết từng dây rồi cả hai. Cần một peer Modbus RTU với Unit
ID, baud/parity và giá trị thanh ghi chỉ đọc đã biết, cùng pin RTC và
đồng hồ UTC đối chứng.

```sh
horus-bootctl status
test ! -e /data/os/horus-lab-reject-trial && echo 'LAB reject marker absent'
awk '$2 == "/data" {print}' /proc/mounts
cat /proc/sys/kernel/random/boot_id
ip -br link
ip -br addr
ip route
ls -l /dev/ttyS2 /dev/ttyS9 /dev/rtc* /dev/watchdog*
```

Mốc COM9 sau khi dọn marker ghi A ổn định và `/data` đúng p8. `eth1`
(MAC `3e:0e:25:a2:94:92`) có carrier, DHCP `192.168.3.100/24` và route
mặc định qua `192.168.3.1`. `eth0` (MAC `3e:0e:25:a2:94:6e`) đã bật
interface và ở trạng thái `NO-CARRIER` tại mốc ban đầu. Đã thấy node
`ttyS2`, `ttyS9`, `rtc0` và `watchdog0`.
[Mốc COM9 PL02](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-inventory-after-marker-cleanup.txt).

Lượt Ethernet sau đó ghi `eth0` lên `1Gbps/Full` và ping gateway
`192.168.3.1` đạt 3/3 trên từng interface bằng `ping -I eth1` và
`ping -I eth0`. COM9 lúc boot A đã ghi `eth1` ở `100Mbps/Full`.
Mục truyền nhận Ethernet tới gateway đạt. Khi cả hai cổng có carrier,
DHCP cấp `192.168.3.103/24` cho `eth0` và `192.168.3.100/24` cho `eth1`.
Cả hai route mặc định qua `192.168.3.1`, với metric `100` ưu tiên `eth0`
so với metric `200` của `eth1` trên mạng bench. Khi rút một dây, `eth0`
chuyển `NO-CARRIER` và `eth1` giữ `LOWER_UP`. Khi cắm lại, `eth0` trở về
`LOWER_UP` và ping gateway đạt 3/3. Còn ghi tên hoặc vị trí jack đã thử
và chạy phép rút/cắm tương ứng trên `eth1` nếu cần đủ log cả hai jack.
[Ping hai interface](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-ethernet-gateway.txt) ·
[Tốc độ `eth1` lúc boot A](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-full-gpt-r2-slot-a.log).

| Ca | Thao tác và kết quả cần lưu |
| --- | --- |
| Hai RJ45 | Đọc `ip -br link`, `ip -br addr`, `ip route` và `ethtool eth0`, `ethtool eth1` khi rút/cắm từng jack. Kiểm liên lạc với peer, IP/route và phục hồi khi cắm lại. Lưu jack ↔ interface/MAC ↔ vai trò WAN/LAN theo profile bench. |
| RS485 | Đối chiếu switch/pinout theo revision và mapping đầu nối ↔ node TTY. Boot log có `ttyS2` và `ttyS9` để đối chiếu. Dùng một master trên mỗi bus, đọc giá trị đối chứng, ngắt peer để thấy timeout rồi nối lại để có mẫu mới đúng giá trị. Lưu kết quả từng bus. |
| RTC và `/data` | Log boot nhận RX8010 là `rtc0`. Đọc `date -u` và `cat /sys/class/rtc/rtc0/date /sys/class/rtc/rtc0/time` trước và sau khi tắt sạch rồi ngắt nguồn trong khoảng đã ghi. Giữ mạng đồng bộ giờ ngắt tới khi đọc RTC sau boot. Ghi sai lệch so với UTC đối chứng và SHA-256 trước/sau của một tệp thử riêng trong `/data`. Khôi phục đồng bộ giờ trước khi kiểm TLS. |
| Watchdog | Thực hiện cuối lượt, sau khi lưu PL10 ra máy bench. Đọc driver, owner và timeout hiệu lực qua sysfs/journal. Dùng phép thử ngừng nuôi có kiểm soát của owner đã xác định. Lưu mốc ngừng nuôi, serial tự reset, boot ID mới, trạng thái slot và hash tệp thử. Nếu chưa có phép thử phù hợp với owner, ghi `BLOCKED`. |

Trên carrier OK3562-C của Forlinx, UART2 và UART9 lần lượt tương ứng
`/dev/ttyS2` và `/dev/ttyS9`. UART9 dùng chung đường debug và RS485
qua DIP switch S4. Bắt đầu với UART2, kiểm revision và đầu nối trước khi
thao tác với S4. Có thể dùng `command -v fltest_uarttest` và
`command -v mbpoll` để xem ảnh đang chạy có sẵn công cụ nào.
`fltest_uarttest` kiểm truyền byte. Phép thử Modbus cần peer có thông số
và thanh ghi đối chứng. [Tài liệu carrier Forlinx](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_User_Hardware_Manual.html#rs485) ·
[Hướng dẫn UART Forlinx](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_Forlinx_Desktop22_04_User_Manual.html#uart-test).

COM9 trên `full-gpt-r2` xác nhận PATH của console thiếu cả hai công cụ.
Gói bench `mbpoll` và `libmodbus` đã cross-build bằng SDK R1 trên Ubuntu
VMware. Native và gói ARM64 chạy với rootfs Horus qua QEMU user-mode đều
đạt đọc, timeout và phục hồi với peer mô phỏng. Phép thử thật bắt đầu
từ UART2, chạy gói tạm trong `/run`. [Log kiểm công cụ](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rs485-tool-check.txt) ·
[Gói và hướng dẫn kiểm UART2](pl02-uart2-bench.md).

Có thể lấy mốc giờ RTC bằng lệnh chỉ đọc trong khi chuẩn bị RS485.

```sh
date -u
cat /sys/class/rtc/rtc0/name /sys/class/rtc/rtc0/date /sys/class/rtc/rtc0/time
```

COM9 ngày 11/12/2026 đọc được RX8010 tại `rtc0`, lúc `09:19:00` UTC.
Lệnh `date -u` chạy trước trả `09:18:53` UTC. Hai lần đọc tuần tự nên
cần ghi mốc UTC đối chứng gần thời điểm đọc RTC trước và sau lần ngắt
nguồn thật. Giữ nguồn đồng bộ giờ ngắt cho tới khi thu được mốc sau boot,
rồi so thời gian RTC đã trôi với đồng hồ đối chứng. [Mốc RTC ban đầu](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rtc-initial.txt).

Mốc COM9 sau lượt bật lại ghi RTC `09:34:21` UTC, tăng 15 phút 21 giây
tính từ mốc ban đầu. Người chạy xác nhận đã đọc ngay sau khi cấp nguồn
lại và đăng nhập. Slot A ổn định và `/data` tiếp tục mount ext4 `rw` từ
p8. Kernel log của cùng lượt ghi RX8010 là `rtc0` và đặt giờ hệ thống
thành `09:33:52 UTC` ở giây thứ 5,5 sau boot. Mốc này sớm hơn lần đọc
RTC lúc đăng nhập 29 giây. Ca giữ giờ qua mất nguồn đạt theo lượt bench
này. Độ lệch tuyệt đối so với UTC chưa được đo bằng đồng hồ đối chứng.
[Mốc RTC sau bật lại](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rtc-after-power-cycle.txt).

Log phát hiện thiết bị giúp chọn phép thử. Nghiệm thu PL02 cần bằng chứng
truyền nhận Ethernet và RS485, RTC qua mất nguồn và reset do watchdog.

### PL10 trên cùng board

1. Đối chiếu SHA-256 của archive sau khi chuyển bằng kênh bench đã cấp.
   Làm theo mục 5 của checklist để giải nén vào tmpfs `exec` 64 MiB dưới
   `/run/horus-pl10-exec`, chuẩn bị `/run/horus-pl10-private`, khóa CURVE,
   TLS cho `localhost` và hai tài khoản Web `viewer`, `restricted`.
   `/data` có thể chứa archive trước khi giải nén và đang mount `noexec`.
2. Điền revision và mapping MAC/UART đo từ PL02 vào bản riêng của
   `hardware.json`. Mẫu có một RS485. Thêm mục nếu đã xác minh thêm cổng
   vật lý, với ID riêng, node thật và cấu hình chiều DE/RE đã đo.
   Giữ nguồn `production_uart`, trỏ config sang các đường dẫn `/run` thực
   tế. Trong bản chạy của `manager-web.json`, đặt
   `session_ttl_seconds` bằng `900` và giữ `session_idle_seconds` bằng
   `300`. Mẫu đóng gói đang đặt TTL là `1800`, vượt giới hạn 900 giây của
   Manager. Giữ archive nguyên để đối chiếu hash. Chạy Runtime và Manager
   bằng UID thường với hai transient unit trong checklist.
3. Manager nghe HTTPS tại `127.0.0.1:8443`. Dùng client HTTPS có sẵn hoặc
   client bench ARM64 đã kiểm ABI trên board để kiểm API qua loopback
   với CA bench. Ảnh compact đang dùng có SSH mặc định
   `AllowTcpForwarding no`. Lệnh `ssh -L` ở checklist cũ chỉ áp dụng khi
   đã có kênh bench được cấp quyền chuyển tiếp riêng. Firefox cần kênh đó
   để mở `https://localhost:8443/web.html#gw-ports-horus`. Nếu thiếu kênh,
   lưu kết quả API tại board và ghi ca Firefox `BLOCKED`. Ví dụ kiểm
   HTTPS và mã `401` nếu có curl tương thích. `BENCH_CA` là đường dẫn
   tới chứng chỉ CA công khai của lượt bench.

   ```sh
   curl --noproxy '*' --max-time 10 --cacert "${BENCH_CA:?}" \
     --resolve localhost:8443:127.0.0.1 -sS -o /dev/null -w '%{http_code}\n' \
     https://localhost:8443/api/v4/hardware/capabilities
   ```

4. Kiểm `GET /api/v4/hardware/capabilities` lần lượt chưa đăng nhập `401`,
   `restricted` `403`, `viewer` `200`. So ID và carrier từng RJ45 với
   kernel khi rút/cắm, so metadata UART với `stat` và sysfs. Dừng Runtime
   để nhận `503` và thấy Web xóa dữ liệu cũ, rồi khởi động Runtime để
   nhận `200` với epoch mới và cùng ID cổng.
5. Lưu journal hai unit, kết quả HTTP đã bỏ cookie/token, mapping và ảnh
   Web ra ngoài board. Sau khi dừng hai unit và đóng kênh bench, dọn
   staging, khóa và cấu hình tạm do lượt này tạo. Giữ file thử `/data`
   đến khi hoàn tất watchdog và lưu SHA-256 đối chiếu.

[SHA-256 archive](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/horus-r1-pl10-arm64-20261211-r1.tar.gz.sha256) ·
[Hợp đồng HTTPS](../../development/pl10-manager-https.md) ·
[Cấu hình SSH mặc định](../../../packaging/buildroot/board/sbk-edge-horus/overlay/etc/ssh/sshd_config).
