# Audit flash 256 MB cho image SBK — bước 2

Ngày08/12/2026, người dùng đã **duyệt bước2**: đo dung lượng và lập phương
án image cho flash256MB. Source/config/script ở repo Windows; VM chỉ chạy
build/đo. Trạng thái: **đã đo OS, nén/roundtrip, kiểm closure và lập phương
án**. Cross-build app đầy đủ bị chặn bởi tương thích SDK5.10 và GCC12,
được ghi rõ bên dưới; chưa có kết luận production fit hoặc layout mới để nạp.

## Scope và checkpoint

- Đầu vào OS: artifact đã verify `b2-sbk-net-02`, rootfs cuối sau fakeroot,
  FIT kernel/DTB và metadata package Buildroot. Không lấy target staging
  trước hook/mkusers làm filesystem cuối.
- Công cụ: `footprint_model.py`, `measure_footprint.py`, `measure_apps.py`,
  toolchain đo `sbk-edge-horus-audit.cmake`, test `test_footprint_model.py` trong
  `tools/boards/sbk-edge-horus/`. Không đổi C++ business logic, dependency lock,
  profile BSP đang chạy hoặc quyền của tài khoản board.
- App: snapshot source Windows đang có, locked dependency archives, SDK
  Buildroot GCC12.3/glibc2.37. Build **Release -O3 -DNDEBUG**, giữ Werror.
  Chọn các executable development hiện có, giữ production admission gate;
  không đổi tên chúng thành payload production hoàn chỉnh.
- Phép nén nằm trong output measurement riêng, có roundtrip hash/file/link.
  Không thay kernel/DTS/GPT, tạo UBIFS theo geometry giả hoặc flash board.
- CP1 kiểm accounting/budget/symlink/claim boundary; CP2 đo actual OS và
  cross-build/closure/roundtrip. Không chạy full C++/sanitizer/QEMU matrix.
  Source/dependency hash được freeze, báo phần thiếu và dọn scratch riêng.

## Công cụ và ý nghĩa số đo

`measure_footprint.py` chỉ nhận rootfs có hash component và receipt verify
khớp artifact. Nó kiểm cache BSP, dump ext4 chỉ đọc, lấy kernel/DTB từ FIT,
đối chiếu same-build tar với contents ext4 trước dùng uid/gid/mode.

`os-files.json` liệt kê file cuối, symlink, mode/uid/gid và hash. Tổng
regular payload là byte theo pathname, có thể tính nhiều hardlink names;
unique-content là tổng theo hash, **không phải dung lượng filesystem**.
`dumpe2fs` cung cấp used blocks gồm journal/metadata; file ext4 còn có free
space. Không dùng `du` của thư mục giải nén để báo storage target.

`packages.csv` gán file cuối theo `packages-file-list.txt`; file đã bị xóa
không được tính. Multiple claims vào một bucket shared, không cộng lặp;
overlay/generated/vendor file không có claim vào nhóm unattributed.
Các số package là payload attribution, không phải phần overhead flash
độc lập có thể cộng/xóa tùy ý. Dependency reverse graph từ `packages.json`
giúp xác định phần shared trước khi đề xuất bỏ package.

Thử kernel gzip/xz/LZ4 và root SquashFS gzip/xz/zstd; hash nội dung sau
giải nén phải khớp. File `kernel-measurement.*`/`*.squashfs` là **measurement
only, không flashable**. Same-build tar metadata được replay để gần với
filesystem cuối; hardlink/xattr và boot behavior vẫn cần target gate riêng.

`measure_apps.py` snapshot CMake/source/schema/config/tests từ Windows,
kiểm thay đổi trong lúc copy và ghi manifest/archive. Dependency lấy đúng
lock SHA vào cache output trên Windows, VM build trong scratch riêng.
Host protoc được pin SHA và kiểm version bởi CMake hiện có. Libmodbus
được cross-build từ source pin bằng cùng SDK; không lấy Ubuntu ARM64 .so
để thay ABI board. CMake giữ explicit cross opt-in hiện có, SDK/sysroot là
Buildroot board; không phải build bằng toolchain Ubuntu của QEMU.

Các binary được strip trên bản copy; archive source/debug không đưa vào
payload đo. Closure DT_NEEDED theo target root và actual ARM dynamic-loader
`--list` kiểm riêng library/symbol version. Điều này không chứng minh daemon
production chạy đúng chức năng. Script supervisor Python hiện có cần Python3,
chưa có trong OS lab: ghi missing closure, không tính runtime đó bằng0.

## Ngân sách và điều kiện chốt

Mặc định trần **256000000 byte** (244,14MiB), phân biệt256MiB. Mỗi scenario
gồm boot8MiB, recovery32MiB, data32MiB, reserve8MiB; một slot gồm kernel +
root/app đo + FIT allowance8MiB + growth8MiB, round lên MiB. Tổng luôn có
**hai slot** và staging **một full-slot bundle +4MiB allowance**.

Các phần boot/recovery/data/reserve/growth/allowance là **ngân sách đề xuất**,
chưa có implementation hoặc bằng chứng sẽ đủ. Thuật toán không dùng
streaming để bỏ staging. Dùng sensitivity usable100/95/90%; đây không phải
công thức geometry/ECC/bad-block/UBI chính thức cho NAND.

`arithmetic_fits` chỉ là cộng số theo giả định; `production_fit_proven`
luôn false trong bước2. Cần payload production đầy đủ, backend/chip usable,
layout, boot compressed kernel/root, quota và OTA overhead thực trước chốt.
Nếu số đo không vừa, báo thiếu bao nhiêu; không bỏ A/B/rollback/verification.

## Kết quả

Evidence: `build/boards/ok3562-c/artifacts/b2-flash-audit-01/`.
**Dùng `final-03/footprint.json` làm số đo/budget cuối**; os-baseline/os-02/
final/final-02 là lượt sơ bộ về allowance/metadata, không phải bản chốt.
Final03 đã kiểm cả UID/GID nonroot từ metadata tar, không force-all-root.
CP1 **8/8** đạt; CP2 có3 kernel roundtrips,9 SquashFS roundtrips,
OS DSO closure không thiếu, ARM loader cho sandbox pass. App build partial
được giữ nguyên lỗi thật; không nhận full app build pass. Audit không thay
image net02 đang chạy hoặc build/cache của các session khác.

### Dung lượng đã đo

| Thành phần | Byte | MiB |
| --- | ---: | ---: |
| File rootfs ext4 đã bàn giao | 135266304 | 129,00 |
| Block ext4 đang dùng, gồm journal/metadata | 86673408 | 82,66 |
| Regular file payload theo pathname | 72207478 | 68,86 |
| Root OS SquashFS gzip | 26398720 | 25,18 |
| Root OS SquashFS xz | 20561920 | 19,61 |
| Root OS SquashFS zstd | 24399872 | 23,27 |
| Kernel không nén trong FIT | 37382656 | 35,65 |
| Kernel thử gzip | 13128284 | 12,52 |
| Kernel thử xz | 9485588 | 9,05 |
| Kernel thử LZ4 legacy | 15903610 | 15,17 |
| DTB | 155711 | 0,15 |
| Boot FIT R2 hiện tại | 43845120 | 41,81 |
| Recovery FIT R2 hiện tại | 54824960 | 52,29 |
| Recovery ramdisk gzip | 10979519 | 10,47 |

Boot FIT lớn hơn kernel thô **6,16MiB**, gồm DTB/resource/packaging overhead;
không giả định phần này là padding có thể bỏ. Allowance8MiB/slot là bảo thủ
theo phép đo. Recovery32MiB là ngân sách ứng viên nếu đường boot kernel
gzip hoạt động; lấy kernel gzip + ramdisk hiện có + overhead hiện có khoảng
29,15MiB, chưa build/boot một recovery FIT32MiB. Recovery8MiB không phù hợp
với kernel/ramdisk hiện tại nên không dùng trong budget cuối.

Kernel.config R2 có SquashFS zlib/xz, chưa có SquashFS zstd. Chỉ chọn root
xz/gzip để ưu tiên xác minh trên BSP hiện tại; zstd là số đo so sánh. Kernel
xz không đồng nghĩa U-Boot hỗ trợ XZ hoặc có thể khai báo thành LZMA.
Bootloader R2 là blob/prebuilt, không có source/config U-Boot tương ứng
trong cây build để nhận hỗ trợ decompression từ source. Cần kiểm FIT/boot
thật cho gzip/LZ4/xz trước chọn, kể cả khi phép roundtrip trên VM đạt.

### Package và phần có thể tối ưu

| Thành phần payload cuối | MiB | Hướng đề nghị |
| --- | ---: | --- |
| systemd | 8,25 | Giữ init/ownership; rà unit và tiện ích theo nhu cầu, không đổi init chỉ để giảm size |
| OpenSSL | 6,88 | Giữ crypto/TLS/certificate verification; version recipe được pin |
| NetworkManager | 6,84 | Giữ một owner backend cho DHCP/route/DNS, không chạy thêm DHCP daemon |
| OpenSSH | 4,67 | Giữ server/key provisioning; client/tool tùy yêu cầu quản trị và recovery |
| GLib | 3,52 | Shared dependency của network/init stack, không cộng lại theo mỗi consumer |
| util-linux + bucket shared util-linux-libs | 4,56 | Rà executable cần boot/data/maintenance, giữ mount/fsck đang được script gọi |
| iproute2 | 2,43 | Giữ chức năng network cần thiết; có thể rà nhóm tool riêng |
| glibc | 2,07 | Giữ ABI, không thay libc trong bước audit |
| libstdc++/libgcc do host-gcc-final cài vào target | 1,96 | Đây là runtime thư viện, không phải compiler host để xóa |
| GnuTLS | 1,93 | Dependency hiện có của chrony; không bỏ trước khi xác minh time/NTS requirement |
| strongSwan | 1,78 | Giữ IKEv2/VICI/OpenSSL; chưa có nghiệm thu8 tunnel hoặc production config |

`packages.csv` chứa toàn bộ nhóm và byte. Khoảng12,48MiB unattributed/
post-build chủ yếu là hwdb **9,19MiB** và locale archive **2,92MiB**;
không phải file bí ẩn bỏ qua accounting. OS cuối có1219 regular files,
224 directories,737 symlinks; unique-content72159459 byte. Không có file
module/firmware hoặc docs/man/info trong root hiện tại, nên không báo tiết
kiệm giả từ việc xóa Qt/compiler/modules/docs vốn đã không nằm trong image.

Dry experiment bỏ hwdb/locale (giữ service udev và các rule khác) giảm
12699446 byte raw. Với OS + subset app đo được, root XZ từ19,64MiB còn
**18,05MiB**, chỉ tiết kiệm khoảng**1,59MiB nén**, không phải12MiB/slot.
Không nhận feature equivalence: phải kiểm locale và udev identification
của USB/modem/hardware inventory trước apply. Driver camera/display/PCIe
nằm trong kernel built-in rộng; việc trim kernel là phase triển khai sau,
chưa có size mới để hứa.

### Kết quả cross-build ứng dụng và phần còn thiếu

Source Windows được freeze thành `apps-04/source-inputs.json` và
`source-snapshot.tar.gz`; dependency lock/protoc hash được kiểm. Build
Release -O3 -DNDEBUG, warnings-as-errors giữ nguyên, SDK GCC12.3/glibc2.37.
Ninja tiếp tục các target độc lập để thu đủ lỗi và artifact có thể đo.
Snapshot có1020 file. Khi chốt Windows,1006 file còn khớp;14 file khác gồm
4 tool audit đã phát triển thêm và10 file observability/RAUC/docs/test do
session khác cập nhật đồng thời. Không ghi đè thay đổi đó. Bốn source
compile gate bên dưới vẫn khớp snapshot, nên kết luận blocker giữ nguyên;
không nhận đây là full build của mọi thay đổi app mới nhất. Evidence
`windows-verification.json` giữ danh sách chính xác.

Đo được **1/8 executable**: `sbk-edge-ota-reader-sandbox`, unstripped13832
byte, stripped10272 byte; actual target dynamic-loader --list exit0.
Libmodbus3.1.10 được build cùng SDK và strip riêng. Bảy executable chính
Runtime/RuntimeService/Manager/NetAgent/Web/Update/Connector chưa link được;
không lấy binary Ubuntu ARM64/QEMU glibc khác để thay số đo board.

| Compile gate | Vị trí | Kết quả/ảnh hưởng |
| --- | --- | --- |
| Netlink parent identity UAPI | platform/linux/src/netlink_ipv4.cpp | SDK/BSP thiếu IFLA_PARENT_DEV_NAME và IFLA_PARENT_DEV_BUS_NAME |
| Root confirmation peer identity | platform/linux/src/confirmation_backend.cpp | SDK/BSP thiếu SO_PEERPIDFD; source/BSP preflight đã kiểm cả header và af_unix.c |
| GCC12 Release diagnostic | libs/config/src/hardware_loader.cpp; apps/update-agent/root_job_records.cpp | Werror=restrict chặn compile; không tắt Werror để nhận artifact |

`app-build-summary.json` và `apps-04/build.log` giữ lỗi nguyên bản.
SO_PEERPIDFD là một phần contract bảo mật Root peer identity, không thay
bằng macro hoặc bỏ check cho build qua. [Contract confirmation channel](../../development/ota-boot-confirmation-channel.md)
đã ghi kernel thiếu capability phải fail. Phạm vi sửa adapter/backport/
compiler compatibility cần duyệt riêng sau audit.

OS chưa có Python3 cho supervisor hiện tại, RAUC executable hoặc full
production app/MQTT closure; production variant vẫn bị gate trong CMake.
`os-plus-current-apps` trong JSON chỉ có sandbox + library/scripts đo được,
**không phải toàn bộ SBK**. Root subset XZ19,64MiB và trimmed18,05MiB không
được dùng làm bằng chứng full app vừa. Runtime licenses/config/trust/OTA
bundle thực và quota workload cũng cần đóng gói/đo lại khi tích hợp đầy đủ.

### Phương án và ngân sách256MB

Trần256000000 byte = **244,14MiB**. Budget sau có boot8, recovery32,
data32, reserve8MiB; growth8 + FIT8MiB trong mỗi slot; staging=slot+4MiB.
Data32MiB là volume budget gồm filesystem metadata, không phải32MiB data
payload; quota/retention chưa nghiệm thu. Đơn vị các cột sau là MiB.

| OS nền + root XZ, chưa đủ app | Slot mỗi bên | Tổng A/B + full staging + các vùng | Dư/thiếu so với trần |
| --- | ---: | ---: | ---: |
| Kernel không nén hiện tại | 72 | 300 | thiếu55,86 |
| Kernel thử gzip | 49 | 231 | dư13,14 |
| Kernel thử xz, boot chưa xác minh | 45 | 219 | dư25,14 |
| Kernel thử LZ4, boot chưa xác minh | 51 | 237 | dư7,14 |

Đây là **OS-only lower bound có allowance**, không phải full product fit.
Nếu giữ số đo OS/gzip và allowance hiện tại, slot50MiB chỉ còn khoảng
**1,87MiB** ngân sách tăng root nén cho app/dependency; slot52MiB còn3,87MiB
nhưng toàn hệ thống240MiB, dư4,14MiB trước overhead flash chưa chốt. Vì vậy
chỉ nén OS hiện tại rồi tích hợp app chưa đủ để chốt256MB.

Đề nghị target **headless compact**, chưa đo/triển khai:

| Vùng/điều kiện thiết kế | MiB |
| --- | ---: |
| Bootloader/boot metadata | 8 |
| Independent recovery, cần build/boot chứng minh | 24 |
| Slot A | 46 |
| Slot B | 46 |
| Full-bundle staging | 50 |
| Persistent config/identity/data/outbox/history với quota | 32 |
| General reserve/alignment | 8 |
| **Tổng** | **214** |

Mỗi slot46MiB yêu cầu **kernel gzip<=8MiB + full root/app XZ<=29MiB +
FIT overhead<=1MiB + growth8MiB**. Cả kernel8, root29 và FIT1 đều là
**size gates đề xuất**, chưa đạt bằng số đo hiện tại. Recovery24MiB cần
kernel/initramfs/FIT compact riêng; không giữ nguyên recovery52MiB R2.
Không tự bỏ recovery hoặc đổi bảo mật để đạt các gate này.

Tổng214MiB tương đương224395264 byte, dư30,14MiB ở trần nominal. Sensitivity
usable95% còn17,93MiB, usable90% còn5,73MiB. Các tỷ lệ này chỉ khảo sát;
raw NAND phải tính geometry/ECC/BBT/UBI/bad-block reserve theo chip, không
coi đã fit từ con số90%. [UBIFS](https://docs.kernel.org/filesystems/ubifs.html)
là backend trên UBI/MTD; không dùng thẳng layout ext4/GPT eMMC cho raw NAND.

Với managed block/eMMC: ưu tiên khảo sát [root readonly SquashFS XZ](https://docs.kernel.org/filesystems/squashfs.html),
state ghi riêng và hai slot group kernel/root cùng generation. Với raw NAND:
chốt driver/geometry trước khi chọn UBIFS hoặc SquashFS qua backend UBI phù
hợp; các số SquashFS trên chưa đo UBIFS overhead. [RAUC streaming](https://rauc.readthedocs.io/en/latest/advanced.html#http-streaming)
cần integration/xác minh riêng; budget này vẫn giữ full bundle staging.

### Thứ tự triển khai tiếp, chưa tự sửa ngoài audit

1. Chốt kernel/BSP/capability backend ứng dụng: xử lý hai UAPI và contract
   SO_PEERPIDFD bằng phương án có review, giữ identity/fencing; sửa diagnostic
   GCC12 theo code rõ ràng rồi build lại full app đúng SDK và đo closure.
2. Chốt chip/usable flash, SoC/ABI và yêu cầu data/retention/recovery. Số đo
   hiện tại thuộc ARM64 OK3562-C, không mặc định áp cho SoC/ABI khác.
3. Duyệt profile compact: kernel/headless theo inventory, root XZ, FIT,
   recovery, package/tools; giữ crypto/network/IPsec và service ownership.
4. Đo lại OS+app hoàn chỉnh, bundle staging, growth và size gates. Chỉ sau
   đó chốt layout/migration rồi build/boot/HIL/reboot/OTA/rollback/power-cut.

## Chạy lại phép đo

Các lệnh chạy trên VM, biến đường dẫn do session cung cấp; output phải mới:

```sh
python3 -B "$repo/tools/boards/sbk-edge-horus/test_footprint_model.py"
python3 -B "$repo/tools/boards/sbk-edge-horus/measure_apps.py" \
  --repo "$repo" --sdk "$sdk" --scratch-root "$scratch" --output "$out/apps" \
  --protoc "$host_protoc" --protoc-sha256 "$host_protoc_sha256" \
  --dependency-cache "$locked_cache" --jobs 2
python3 -B "$repo/tools/boards/sbk-edge-horus/measure_footprint.py" \
  --artifacts "$verified_os" --bsp-source "$bsp_work/OK3562-linux-source" \
  --scratch-root "$scratch" --output "$out/measurements" --apps "$out/apps"
```

Để retry cấu hình/build app, `--resume-from OLD_APP_OUTPUT` xác minh source
mirror giữ hash rồi tái dùng cache; không sửa snapshot hoặc source VM để
che lỗi compile. `--apps` dùng payload_root trong report cùng mirror đang
giữ, và có payload.tar.gz backup trên Windows; restore payload nếu chuyển
VM. Budget mặc định trong `footprint_model.budget`, scenario trong runner;
thay giả định phải chạy lại focused test và báo assumptions cùng kết quả.
