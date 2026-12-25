# Build image SBK OK3562-C — B2.1

B2.1 được duyệt ngày 07/12/2026 theo [phương án](sbk-image-plan.md).
Đã build và kiểm file image/SDK ở lượt `b2-sbk-11`; xem
[checkpoint B2.1](b2-checkpoint.md) cho artifact, checksum và evidence.
Log board của bản 11 đã xác nhận nạp được và tới `sbk-edge login:`, nhưng
pre-init thiếu stat dẫn vào Emergency Mode trước đó, console chưa được
provision. Scope sửa đã được duyệt; [rootfs console lab](console-lab-rootfs.md)
ghi triển khai và kiểm riêng. **Boot bench của bản sửa vẫn chờ nạp thử.**
Xem [rà log boot](boot-log-review.md) và checkpoint.
Ứng dụng/production bootstrap thuộc B2.2; boot A/B/OTA thuộc B3.

## Nguồn cấu hình

Windows giữ các file sau; VM chỉ áp bản snapshot và chạy build.

| File | Vai trò |
| --- | --- |
| [sbk-image.json](../../../tools/boards/sbk-edge-horus/sbk-image.json) | Profile, source pin/hash, hash baseline vendor và điều kiện config cuối |
| [defconfig](../../../packaging/buildroot/configs/sbk_edge_horus_dev_defconfig) | AArch64/glibc/GCC 12.3, systemd, package nền và ext4 |
| [board recipe](../../../packaging/buildroot/board/sbk-edge-horus/) | Kernel/BusyBox fragment, overlay, users và hook rootfs |
| [vendor recipes](../../../packaging/buildroot/vendor-patches/sbk-edge-horus-r2/) | Recipe OpenSSL/SQLite/strongSwan, host CMake và CA bundle; kiểm baseline trước khi áp vào scratch |
| [runner profile](../../../tools/boards/sbk-edge-horus/build_sbk.py) | Snapshot config, kiểm baseline/cache, áp recipe và thu SDK/evidence |
| [runner BSP](../../../tools/boards/sbk-edge-horus/build_bsp.py) | Chọn stock hoặc sbk-dev, chạy vendor command và publish artifact có kiểm hash |
| [launcher](../../../tools/boards/sbk-edge-horus/run-sbk-build.sh) | Thực thi qua bubblewrap/Jammy riêng, mount repo/BSP chỉ đọc |
| [guard tests](../../../tools/boards/sbk-edge-horus/test_build_sbk.py) | Regression các đường từ chối đầu vào/cây build không phù hợp |
| [CA tests](../../../tools/boards/sbk-edge-horus/test_ca_bundle.py) | NSS trust/blacklist, PEM nguyên byte và lỗi backend tạo CA bundle |
| [SDK smoke](../../../tools/boards/sbk-edge-horus/sdk-smoke.cpp) | C++20, thread, OpenSSL digest và SQLite SQL cho SDK/runtime |
| [verifier](../../../tools/boards/sbk-edge-horus/verify_sbk.py) | Kiểm file image và SDK đã relocate; ARM userspace trong môi trường cách ly |

Recipe dùng OpenSSL 3.5.10, strongSwan 6.1.0 và SQLite 3.54.1. SDK kèm
host CMake 3.31.8; CMake không nằm trong rootfs target.
Archive ở cache Windows, được kiểm SHA256 trước khi seed vào Buildroot dl.
SQLite khớp dependency lock ứng dụng; hash OpenSSL đã đối chiếu checksum
upstream. Các package khác thuộc nền vendor R2, cần policy cập nhật riêng
trước production. Không có claim toàn image đã được cập nhật bảo mật.

Không giữ package GUI/demo trong defconfig SBK. Không đóng gói ứng dụng,
Python lab, RAUC install service hoặc credential dùng chung trong B2.1.
Các flag OpenSSL cũ trong Kconfig vendor không điều khiển replacement
recipe; recipe 3.5 đóng legacy provider, TLS 1.0/1.1, SSL3, compression
và weak SSL cipher. Kiểm binary/crypto thực tế trước nghiệm thu.

CA bundle giữ nguồn Debian/NSS 20211016 của BSP và các điều kiện trust/
blacklist gốc. Parser thay phép kiểm hạn bằng host OpenSSL CLI để tránh
host-python-cryptography 3.3.2 gọi FIPS_mode đã bị loại khỏi OpenSSL 3.
Phép kiểm này chỉ phát cảnh báo hạn như vendor; lỗi đọc/chạy backend làm
build thất bại. Nó không thay kiểm chain/hostname/hạn chứng chỉ của TLS.
Mốc dữ liệu CA cũ và các daemon vendor phải được rà cập nhật trước release.

strongSwan dùng layout thư viện như recipe R2: core library tại `/usr/lib`,
plugin tại `/usr/lib/ipsec/plugins`. Tar upstream 6.1.0 có libtool 2.5.4,
không thuộc nhánh 2.4 mà hook patch cross-compile của BSP hỗ trợ. Recipe
bật autoreconf với host libtool 2.4.6 và truyền `--with-sysroot`; không tắt
guard đường dẫn host của compiler. Lượt 07/08 dừng ở relink do đường `-L`
host; riêng đổi layout ở 08 chưa đủ để xử lý nguyên nhân này.

Recipe bật `--enable-ikev2` rõ ràng vì `--disable-defaults` cũng tắt mặc
định protocol trong strongSwan 6.1. Guard ngay sau configure và kiểm cuối
đều yêu cầu `USE_IKEV2`. Lượt 10 bị kiểm cuối chặn publish; đã lưu metadata/
hash rồi tạo lại toàn bộ output rootfs chính cho lượt 11, giữ kernel,
recovery và cache. Không sửa stamp để lách guard dependency đã cài.

## Thay đổi cấu hình ở đâu

| Muốn thay đổi | Nguồn chuẩn trong repo | Cách áp và kiểm |
| --- | --- | --- |
| Thêm/bỏ package, init, libc/compiler, filesystem | `packaging/buildroot/configs/sbk_edge_horus_dev_defconfig` | Cập nhật required/forbidden của manifest nếu contract đổi; build cây mới, kiểm graph/package/ELF và SDK |
| Driver/kernel feature | `board/sbk-edge-horus/kernel.fragment` dưới BR2_EXTERNAL | Đối chiếu symbol Kconfig BSP 5.10, build cây mới; runner so từng symbol với kernel.config cuối; driver thực cần bench |
| BusyBox applet | `board/sbk-edge-horus/busybox.fragment` | Kiểm trùng owner với daemon/utility khác; build cây mới và kiểm binary/runtime |
| Unit, firewall nền, SSH, sysctl, mount và giới hạn log/RAM | `board/sbk-edge-horus/overlay/` | Sửa file thuộc owner tương ứng, kiểm dependency/mount/permissions; retry hook có guard hoặc cây mới, kiểm image và boot bench |
| UID/GID service | `board/sbk-edge-horus/users.txt` | Kiểm toàn bộ ownership persistent và migration; không đổi UID của dữ liệu đã dùng mà chưa có phương án |
| OpenSSL, SQLite, strongSwan, CMake/CA recipe | `vendor-patches/sbk-edge-horus-r2/` và `tools/boards/sbk-edge-horus/sbk-image.json` | Pin archive/hash/baseline/license; SQLite còn phải khớp dependencies.lock.json; đổi dependency đã cài dùng cây mới |
| OEM/userdata image tạo mới | `board/sbk-edge-horus/sdk.fragment` | Giữ GPT R2 trong B2.1; thay layout/boot backend thuộc B3 |
| IP, WAN/LAN, peer VPN, NTP, public key/identity của một board | Site/provisioning persistent theo owner | Không nhúng credential hoặc binding giả định vào image chung; phần ứng dụng/target provisioning chưa triển khai ở B2.1 |

Các đường `board/` và `vendor-patches/` trong bảng thuộc
`packaging/buildroot/`. Thay đổi phải đi qua scope được duyệt, cập nhật tài
liệu và phép kiểm phù hợp. Không dùng menuconfig trong scratch làm nguồn
duy nhất; nếu khảo sát bằng menuconfig, đưa kết quả tối thiểu về fragment/
defconfig của repo rồi kiểm lại bằng runner trên cây phù hợp.

## Boot, dữ liệu và ownership

Bootloader/SPL và partition map giữ R2. OEM và userdata mới không chứa demo
media của vendor; userdata image khởi tạo 256 MiB, không đổi kích thước
partition trong GPT và không tự resize lúc boot. Kernel cùng DTB R2 bổ sung fragment
cgroups/namespace/seccomp, ESP/XFRM/nft và sửa root boot argument sang ro.
Init là wrapper nhỏ chạy trước systemd. Wrapper tìm đúng một partition
userdata bằng PARTLABEL trên eMMC (bỏ qua thẻ SD có cùng nhãn), mount ext4 tại /data với
`noatime,errors=remount-ro`, kiểm OS state directory,
tạo machine-id lần đầu bằng UUID ngẫu nhiên và giữ ID ở /data/os/machine-id.
Không format, resize hoặc fsck partition ở bước boot này. Lỗi in lý do ra console và
dừng boot; PID 1 vẫn sống 300 giây rồi `reboot -f` để thử lại (lỗi tạm thời như eMMC
lên chậm tự hết, trạm không treo vĩnh viễn); không chạy emergency
wrapper có thể tự chuyển default.target. Không tự tạo config ứng dụng
mặc định để chạy tiếp.

Việc mount data trước PID 1 systemd đọc machine-id nhằm giữ identity nhất
quán qua boot khi rootfs chỉ đọc. Đây là đường cần kiểm boot bench, chưa
được chứng minh chỉ bằng cấu trúc file image.

Wrapper mount `/var` tmpfs 32 MiB và khởi tạo từ template chỉ đọc; bind
`/data/os/systemd` vào `/var/lib/systemd` để giữ random seed/state cần thiết.
Machine-id đã tồn tại phải đúng định dạng và owner/mode; thư mục persistent
sai quyền hoặc là symlink bị từ chối, không tự sửa để che lỗi dữ liệu.

sbk-data.service chuẩn bị state OS cho NetworkManager, chrony và SSH.
Nó không tạo kho ứng dụng hay cấp quyền install. UID Manager/Runtime/
Connector lần lượt 1101/1102/1103; chúng chưa chạy ở B2.1. Maintenance UID
1104. Bản sửa console lab yêu cầu đặt mật khẩu cục bộ lần đầu, giữ hash
riêng trong userdata; SSH chỉ nhận public key được provision riêng.
[Account lifecycle và phép kiểm](console-lab-rootfs.md).

State SSH host key nằm dưới /data/os/ssh, machine-id là thông tin public,
secret/identity ứng dụng có policy riêng. Không bake SSH host key vào image.
Root/password SSH tắt. sshd chỉ listen loopback IPv4/IPv6; chưa mở truy cập
từ mạng. Public key bảo trì dùng `/data/maintenance/authorized_keys`.
Không dùng key VM làm key board mặc định.

Root ext4 chỉ đọc; run và tmp là tmpfs có giới hạn. Journal volatile tối đa
16 MiB, source data không tự bị xóa khi đầy. Hardware watchdog có driver/
sysfs nhưng RuntimeWatchdogSec=0 trong image này, chờ kiểm timeout/owner
và health policy trên bench.

## Mạng chưa có site binding

NetworkManager không tự tạo connection DHCP mặc định. Không tự gán eth0/
eth1 thành WAN/LAN. Profile và cổng thật cần được xác minh và provision
khi tích hợp target. IPv4/IPv6 forwarding mặc định tắt.

Firewall nền chặn inbound connection mới và forwarding, cho loopback,
established/related và ICMP. Vì chưa có management-zone rule, SSH từ mạng
chưa được mở. Quy tắc site/VPN phải do net-agent của bước tích hợp sở hữu.
B2.1 chưa chứng minh policy chặn plaintext cho một tunnel cụ thể.

chrony không có server giả định trong image. Provision nguồn NTP tin cậy
vào state persistent; thiếu nguồn không được coi UTC đã đồng bộ. strongSwan
có IKEv2/VICI tools nhưng chưa tự khởi tạo tunnel.

Trước lần nạp bench phải chốt đường provisioning public key, port/subnet
quản trị, nguồn giờ và kiểm userdata hiện có. Không nạp image chung để
thay identity/config/data của board đang dùng. Flash/IO control không tự
được kèm trong quyền build B2.1.

## Thực thi

Thêm một VMware share chỉ đọc cho repo Windows. Ba share B1 tiếp tục giữ
nguyên quyền. Host gọi launcher bằng bash từ share, truyền đường dẫn VM
qua đối số, không chỉnh recipe trong VM.

Launcher nhận theo thứ tự môi trường Jammy, repo, BSP, scratch, output,
commit và prepared-work tùy chọn. Mỗi attempt dùng output mới. Scratch
phải là filesystem Linux, đường dẫn ngắn và ổn định. Stock vẫn là profile
mặc định của runner BSP; sbk-dev cần repo-root và source-cache.

Runner chụp profile vào work/sbk-recipe, kiểm baseline vendor trước khi
ghi và từ chối dùng cây B1 đã build. Thay cấu hình quan trọng phải dùng
cây output mới, không giả định bỏ package khỏi .config sẽ xóa file cũ.

Mỗi cây work có khóa độc quyền được giữ cả qua process con. Khi dừng/lỗi,
runner dừng process group, đợi tiến trình thoát rồi mới nhả khóa. Tránh
chạy vendor build trực tiếp song song với runner. Recipe đang chạy được
đóng băng; chỉnh repo Windows không sửa recipe của attempt đã khởi động.

Đối số thứ tám `--refresh-profile` chỉ dùng cho retry có kiểm tra: hook/
overlay hoặc recipe dependency lỗi và chưa được cài. Riêng lỗi host-tzdata
chưa build/cài được phép sửa duy nhất `BR2_TARGET_TZ_ZONELIST`; runner xác
nhận không đổi option khác và dirclean đúng package này. BSP nhận tên file
nguồn `asia etcetera`, không nhận tên zone `Asia/Ho_Chi_Minh Etc/UTC` ở
trường này. Đổi init, toolchain,
package selection, kernel fragment hoặc dependency đã cài cần cây mới.
Không sửa `.config` hay output target bằng tay làm nguồn cấu hình chính.

Ví dụ chạy từ Terminal Linux (các biến là đường dẫn deployment của máy):

```bash
entry="$repo/tools/boards/sbk-edge-horus/run-sbk-build.sh"
script=$(cat "$entry")
bash -c "$script" "$entry" "$jammy_root" "$repo" "$bsp" \
  "$scratch" "$output_moi" "$repo_commit" "$prepared_work"
```

Nạp launcher vào `bash -c` giúp một lần chạy giữ nguyên nội dung script kể
cả khi repo Windows được cập nhật. `prepared_work` có thể bỏ để runner tự
extract BSP; cache source tải thêm nằm ở `.cache/boards/sbk-edge-horus/` của repo.

Sau vendor all, runner gọi Buildroot sdk và legal-info rồi đóng updateimg.
Runner xuất `update.img`, `application-sdk.tar.gz`, `legal-info.tar.gz`,
`configuration.tar.gz`, `SHA256SUMS`, manifest, config cuối, package inventory,
profile input digest, log tổng và log Buildroot chi tiết. Configuration tar
giữ recipe snapshot, helper và config/kernel/DTS đã áp. Metadata trong
`/etc/sbk-edge/image-release.json` ghi build ID, commit và digest; không coi
commit đơn lẻ đại diện đủ thay đổi chưa commit. SDK cần được relocate và
kiểm tại vị trí khác với vị trí build.

Sau khi build kết thúc, chạy verifier bằng user thường, dùng Linux scratch:

```bash
python3 "$repo/tools/boards/sbk-edge-horus/verify_sbk.py" \
  --artifacts "$output" --bsp-source "$prepared_work/OK3562-linux-source" \
  --factory-parameter "$factory_parameter" --scratch-root "$scratch"
```

Verifier lưu từng lần kiểm vào `checks/sbk-*/` và trạng thái cuối vào
`sbk-verification.json`. Nó mở RKFW, so payload/layout, kernel/DTB trong
boot và recovery FIT, ramdisk recovery và gzip; kiểm ext4
chỉ đọc, ELF AArch64, OEM/userdata rỗng, release metadata và package cấm;
relocate SDK, cross-build CMake/C++20 rồi chạy probe OpenSSL/SQLite/thread
bằng qemu-aarch64-static trong rootless bubblewrap không có mạng. Đây là
phép kiểm userspace, không boot kernel OK3562-C trên máy ảo QEMU `virt`.

Verifier còn tạo chứng chỉ/key thử trong Linux scratch và TLS server trên
socket Unix: curl target phải nhận HTTPS khi cấp CA thử và trả lỗi 60 khi
CA bundle hệ thống không tin chứng chỉ đó. Không dùng Internet, credential
board hoặc bỏ xác minh TLS. Fixture được dọn cùng scratch, không đưa key
thử vào artifact. Kết quả chỉ ghi đạt sau lần kiểm artifact thực tế.

Viewer tiếp tục ở [cổng 8765](http://127.0.0.1:8765/), chọn run b2-sbk-*.
Nó là viewer Windows cho log build. Build và kiểm target có evidence riêng.

`build.log` ghi lệnh/giai đoạn vendor; `buildroot-live.log` chứa output
chi tiết compiler/package. Khi lỗi, xem cuối log chi tiết của đúng attempt,
không lấy lỗi trong log cũ làm trạng thái hiện tại. `*-launch.log` ghi lỗi
namespace/runner và mã thoát; `packages-preflight.json` ghi graph trước
build. Viewer báo complete khi build trả 0; chỉ nghiệm thu khi receipt
image/SDK và phép đọc lại checksum Windows cũng đạt.

## Dùng SDK SBK trên Linux

Giữ tar SDK và source trong repo Windows; giải nén SDK vào một thư mục
Linux riêng trên VM để chạy tool. Không chồng lên SDK Forlinx/B1. Ví dụ
sau dùng các biến đường dẫn tuyệt đối đã đặt trước, với sdk_parent/build
là thư mục mới dành cho phép thử:

```bash
mkdir -p -- "$sdk_parent"
tar -xzf "$artifacts/application-sdk.tar.gz" -C "$sdk_parent"
sdk="$sdk_parent/aarch64-buildroot-linux-gnu_sdk-buildroot"
cd "$sdk"
./relocate-sdk.sh
source ./environment-setup
"$sdk/bin/cmake" -S "$artifacts/recipe-source/sdk-smoke" -B "$probe_build" \
  -DCMAKE_TOOLCHAIN_FILE="$sdk/share/buildroot/toolchainfile.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_SKIP_RPATH=ON
"$sdk/bin/cmake" --build "$probe_build" -j2
```

Đây là project probe đã kiểm, chưa là cross-build toàn bộ app SBK.
Executable tạo ra là ARM64 và cần rootfs đúng ABI để chạy. Verifier phía
trên tự dựng môi trường đó và chạy probe; không chạy trực tiếp bằng shell
x86_64. Khi chuyển vị trí SDK, relocate lại và dùng build directory mới.
Ứng dụng thật lấy source từ repo Windows, dependency theo lock và scope
B2.2; SDK này không tự cung cấp mọi dependency ứng dụng chưa đóng gói.

## Kiểm thực tế hiện có

CP1 bản nền đạt 21 guard/runner tests và 4 CA parser tests. Đợt rootfs
console lab đã mở rộng runner thành 26 tests; kết quả riêng ở
[tài liệu rootfs](console-lab-rootfs.md). CA tests chạy
với OpenSSL 3.5 của output trước. So parser mới/gốc trên nguồn NSS thật
cho 127 chứng chỉ trùng tên và trùng byte PEM (`ca-real-equivalence.json`).
Evidence tại
`build/boards/ok3562-c/artifacts/b2-configure/profile-tests-tz.log` và
`ca-tests.log`. Lượt `b2-sbk-06` đã build kernel/toolchain nhưng dừng ở
CA bundle do host cryptography/OpenSSL không tương thích. Đã sửa recipe,
giữ NSS trust selection. Lượt `b2-sbk-07` trên cây sạch đã qua CA,
OpenSSL, CMake, systemd, NetworkManager và OpenSSH; dừng ở libtool
cross-install strongSwan. Lượt 08 đổi layout vẫn lỗi relink; lượt 09 dùng
autoreconf/host libtool 2.4.6 và sysroot rõ ràng. Mỗi lượt lỗi đã lưu/dọn
đúng 33 entry staging strongSwan cài dở trong work có khóa trước retry.
Lượt 09 đã cài strongSwan thành công, rồi dừng tại danh sách file nguồn
tzdata sai. Đã sửa và thêm 3 regression guard; lượt 10 đã tạo rootfs SBK,
recovery và SDK. Recovery giữ init và
chức năng vendor R2, dùng output/toolchain riêng; recipe thư viện thay trong
cùng BSP cũng có hiệu lực ở recovery nếu package đó được chọn.
Lượt 10 đã đóng RKFW/SDK nhưng bị guard IKEv2 chặn nghiệm thu. Lượt 11
build rootfs sạch với IKEv2 explicit và guard configure sớm, trả mã 0 và
đã qua kiểm image/SDK. Windows đọc lại hash cả 4 artifact khớp. Chưa boot
hoặc kiểm phần cứng trên board.

Bàn giao, checksum, package/license manifest, phép kiểm ELF/FIT/ext4,
SDK/TLS/SSH và cleanup được ghi tại [checkpoint B2.1](b2-checkpoint.md).
