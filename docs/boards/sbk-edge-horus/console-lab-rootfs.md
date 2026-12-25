# Rootfs sửa boot và console lab OK3562-C

Bản mới bổ sung DHCP/SSH ngày 08/12/2026 là **b2-sbk-net-02**;
xem [artifact và hướng dẫn RKDevTool hiện tại](lab-network-ssh.md#nạp-bằng-rkdevtool-trên-windows).
Các build ID/checksum bên dưới là checkpoint console trước đó.

Scope được người dùng duyệt ngày 07/12/2026: sửa lỗi pre-init bắt buộc,
quyền file và đăng nhập console lab; build/xuất rootfs riêng để người dùng
nạp, giữ userdata. Source/config/script ở Windows; VM chỉ build/kiểm.
Đã build và kiểm bản bàn giao **b2-sbk-lab-04**, kết thúc 20:20 ngày
07/12/2026 (UTC+7). Chưa nạp bản này lên board; boot/login bench còn chờ.

## Hành vi đã triển khai

- BusyBox bật stat/format, passwd/mkpasswd và SHA-512 crypt. Pre-init kiểm
  utility trước khi dùng. Lỗi giữ PID 1 ở trạng thái dừng boot có thông báo,
  không chạy systemd-sulogin-shell rồi tự chuyển default.target.
- Hook chuẩn hóa file thuộc overlay thành 0644; script usr/libexec thành
  0755. Không chmod hàng loạt package executable hoặc setuid helper.
- mkusers hoàn tất rồi hook fakeroot tạo passwd/shadow template chỉ có
  password khóa, chuyển /etc/passwd và /etc/shadow thành symlink tới
  /data/os/console-auth/. Pre-init tạo file lần đầu nếu chưa tồn tại, giữ
  file đã có và kiểm account set, mode/owner, root vẫn khóa. Không tự
  migration hoặc reset credential khi state không hợp lệ.
- Console enrollment yêu cầu sbk-data thành công và chạy trước mọi getty.
  COM9/ttyFIQ0 hỏi đặt mật khẩu sbk-maint hai lần bằng passwd có sẵn; không
  có mật khẩu mặc định. SHA-512 hash của mật khẩu rỗng không được coi là
  enrollment hoàn tất. Reboot dùng credential đã có, không hỏi đặt lại.
- UID/GID sbk-maint vẫn 1104, quyền thường; root login và SSH password
  login vẫn khóa, SSH vẫn loopback. Đây là truy cập lab, chưa là enrollment
  production hoặc cấp quyền điều khiển phần cứng.

Thư mục console-auth root:root 0755 để libc đọc passwd công khai; passwd
0644, shadow 0600. Shadow/backup thuộc dữ liệu riêng của board, không xuất
trong source/config archive/log. Template image không chứa credential thật.
Mật khẩu nhập cục bộ với echo tắt; không gửi qua chat. Passwd/shadow dùng
symlink vì BusyBox cập nhật atomic theo đường dẫn đã resolve, trong khi
rootfs vẫn ro. Tập tài khoản thay đổi về sau cần migration riêng.

## Build và artifact

Runner nhận --rootfs-only --base-artifacts DIR cùng prepared work sbk-dev.
Nó so BSP/kernel.config và non-rootfs component với full image nền đã kiểm,
reconfigure BusyBox, build rootfs và legal-info; không build kernel/recovery
hoặc đóng update.img. Sau build so lại component giữ nguyên.

Manifest cũ chỉ liệt kê boot/rootfs/parameter/uboot. Vì vậy runner còn
kiểm hash update.img nền rồi mở RKFW/AFP trong scratch để lấy hash thực của
boot, parameter, uboot, recovery, misc, OEM, userdata và MiniLoader. Cả tám
file phải khớp rockdev trước và sau build; verifier mở lại base độc lập.
Đây là kiểm file nền trong build, không đọc hoặc ghi userdata thật của board.

Đầu ra rootfs.img, rootfs-flash.json, legal-info/configuration tar,
SHA256SUMS và manifest. Base SDK dùng lại khi kiểm ABI vì không đổi libc/
compiler/thư viện ứng dụng. Build không xuất SDK mới hoặc update.img.
Configuration tar giữ profile, hook, runner/verifier/test snapshot và
config cuối; metadata có commit nền cùng digest input chưa commit.

File chính trong repo:

| Đường dẫn | Cấu hình/hành vi |
| --- | --- |
| packaging/buildroot/board/sbk-edge-horus/busybox.fragment | stat/format, passwd/mkpasswd, shadow và SHA-512 |
| packaging/buildroot/board/sbk-edge-horus/post-build.sh | mode file overlay, ánh xạ state và init |
| packaging/buildroot/board/sbk-edge-horus/post-fakeroot.sh | account template khóa sau mkusers, symlink state |
| overlay/usr/libexec/sbk-edge/pre-init.sh | mount root ro/data, kiểm state, fail chặn boot |
| overlay/usr/libexec/sbk-edge/auth-state.sh | khởi tạo/xác thực state account, không reset |
| overlay/usr/libexec/sbk-edge/console-enroll.sh | đặt mật khẩu qua TTY, không echo/ghi log |
| overlay/etc/systemd/system/sbk-console-enroll.service và getty drop-ins | chỉ chạy getty sau enrollment |
| overlay/etc/profile.d/sbk-maint.sh | HOME lab ở /data/maintenance |
| tools/boards/sbk-edge-horus/{build_bsp.py,build_sbk.py,run-sbk-build.sh} | build rootfs-only với base đã kiểm |
| tools/boards/sbk-edge-horus/{verify_sbk.py,runtime_checks.py,test_build_sbk.py} | kiểm artifact và regression |

Các đường overlay ở trên tương đối với packaging/buildroot/board/sbk-edge-horus/.
Thay account/UID hoặc toolchain không thuộc cơ chế refresh này; phải chốt
migration/output phù hợp. Mật khẩu không được thêm vào users.txt/config.

Ví dụ trên VM (thư mục output phải mới; đường dẫn từ share/runtime, không
hard-code trong recipe):

~~~bash
entry="$repo/tools/boards/sbk-edge-horus/run-sbk-build.sh"
script=$(cat "$entry")
bash -c "$script" "$entry" "$jammy" "$repo" "$bsp" "$scratch" "$output" \
  "$repo_commit" "$prepared_work" --refresh-profile \
  --rootfs-only --base-artifacts "$base_artifacts"
python3 -B "$repo/tools/boards/sbk-edge-horus/verify_sbk.py" \
  --artifacts "$output" --bsp-source "$prepared_work/OK3562-linux-source" \
  --factory-parameter "$factory_parameter" --scratch-root "$scratch" \
  --base-artifacts "$base_artifacts"
~~~

Runner từ chối khi BSP/kernel.config hoặc non-rootfs component khác
payload của base full đã kiểm. Receipt base phải đúng image/build ID.
Không dùng prepared work B1 hoặc chỉ đổi tên thư mục để bỏ guard.
Build cache và ccache ở native Linux; source/config/script gốc vẫn Windows.

## Nạp lại giữ userdata

Chỉ nạp partition rootfs bằng chức năng Download Image của RKDevTool trong
Loader mode. Phải đọc partition table thật và đối chiếu label rootfs/layout
R2 trước khi chọn file. R2 tham chiếu: rootfs bắt đầu LBA 0x00078000,
kích thước 0x00c00000 sector 512 byte (6 GiB), PARTUUID
614e0000-0000-4b53-8000-1d28000054a9; userdata bắt đầu LBA 0x00cba000.
Không nhập địa chỉ này khi partition table thực khác.
Không dùng Upgrade Firmware, không chọn userdata/oem/misc/boot/recovery
và không erase/repartition. Chỉ tick dòng rootfs và chọn rootfs.img của
bản bàn giao bên dưới. Agent chưa nạp hoặc ghi board trong checkpoint này.

Sau nạp, mở COM9 115200 8N1, tắt flow control. Lần đầu sẽ hiện
SBK lab console enrollment rồi New password:/Retype password:. Nhập
mật khẩu tự chọn hai lần (không hiện ký tự). Khi hiện sbk-edge login:,
dùng sbk-maint và mật khẩu vừa đặt. Reboot dùng lại mật khẩu đó.
Tài khoản này không có sudo hoặc quyền root; không đưa lệnh quản trị yêu
cầu root vào checklist người dùng sbk-maint. Nếu pre-init báo lỗi state,
giữ log và xử lý qua recovery theo lỗi cụ thể, không xóa userdata.

Thu log từ đầu boot tới đăng nhập, sau đó kiểm bằng quyền thường:

~~~sh
id
cat /etc/sbk-edge/image-release.json
cat /proc/mounts
systemctl --failed --no-pager
systemctl is-active sbk-data.service sbk-console-enroll.service
printf '%s\n' "$HOME"
~~~

Cần thấy UID 1104, build ID đúng, root ro, userdata tại /data và unit data/
enroll active. Reboot rồi đăng nhập lại, không hỏi đặt mật khẩu lần nữa.
Đây là checklist bench còn chờ, chưa là kết quả đã chạy. Không cat shadow,
private key hoặc gửi mật khẩu trong log kiểm.

## Kết quả và artifact bàn giao

Thư mục Windows: `E:\NamNN\sbk_linux\build\boards\ok3562-c\artifacts\b2-sbk-lab-04`.

| File | Byte | SHA-256 |
| --- | ---: | --- |
| rootfs.img | 135266304 (129 MiB) | e8d5425ea9b65952287c5c7532e605961ef76f5d5d316e98b754bc49564dd686 |
| legal-info.tar.gz | 681815 | 2cb822b4ad789bce09bcacd4307de7fefee755cacb9b2a475a35bcc35770f69e |
| configuration.tar.gz | 119343 | 8b61b35cd050c6566c5c44e41c334a8773791901cbc94512645055b85b0bf755 |
| rootfs-flash.json | 645 | f417c7997edb4b54585f1b0a6d455c80332542f0004e36a16d8c4bf6c2c24171 |

- CP1 native Ubuntu: **26/26** guard/hook/process tests đạt, log tại
  `build/boards/ok3562-c/artifacts/b2-console-fix/profile-tests-final.log`.
  Gồm từ chối receipt khác image, kernel/layout đổi, base firmware sai hash.
- CP2 artifact/userspace: sbk-verification.json passed; log
  `checks/sbk-7c8djl2l/verification.log` theo evidence_log trong receipt.
  Kiểm hash tất cả artifact, mở lại base RKFW/AFP đối chiếu tám thành phần,
  ext4 e2fsck chỉ đọc, root ro bootargs, metadata release, 328 ELF ARM64.
- Trong qemu-aarch64-static/rootless bubblewrap cách ly mạng: utility
  pre-init thật; fault thiếu utility không chạy systemd; config 0644,
  script 0755; enrollment TTY từ chối rỗng/sai xác nhận; SHA-512 đúng khớp
  hash, sai không khớp; khởi tạo lại giữ credential và sentinel userdata;
  mode/digest hỏng bị từ chối, không reset. Fixture dùng mật khẩu ngẫu
  nhiên trong bộ nhớ/TTY riêng, không xuất transcript/hash.
- Relocate SDK từ base b2-sbk-11, CMake/C++20 cross-build và chạy probe
  crypto/SQL/thread, kiểm closure thư viện, TLS nhận CA tin cậy/từ chối
  CA không tin, OpenSSL provider và effective sshd key-only/loopback đạt.
- Windows đọc lại SHA256 của bốn artifact đạt. 45 file profile và 11 file
  tool snapshot khớp canonical repo; verifier khớp receipt. Báo cáo
  windows-verification.json. Metadata ext4 root:root/mode được đọc trực
  tiếp bằng debugfs trong metadata-cleanup-check.log.

Base source commit `3a1c9883efe793295b02ecaf19fe3f959c66543f`; thay đổi
checkpoint còn trong working tree, chưa commit/CI. Manifest và snapshot
ghi digest cụ thể, không suy commit đơn lẻ là toàn bộ source build.
Không thay ABI/kernel/DTS hoặc package dependency pin. Bản 01/02/03 là
intermediate có log/receipt, dùng bản 04 để nạp.

Fixture, SDK relocate tạm, base payload tạm, host-tools và process group
của lượt kiểm đã dọn; Windows không còn publish staging/pycache do lượt
này. Giữ artifact/evidence còn tham chiếu, cache native B1/B2 và ccache
để incremental tiếp; VM còn khoảng 35 GiB trống.

Chưa kiểm boot systemd, phiên sbk-maint UID 1104 thật, reboot giữ account/
machine-id trên board, IO/RTC/watchdog, VPN, SSH từ mạng, app hoặc OTA.
Namespace hiện chỉ ánh xạ UID 0 nên phép thử digest/enrollment không
thay phiên login UID 1104. Warning BPF/seccomp/DTS headless trong rà log
vẫn ở scope capability riêng; không tuyên bố đã sửa trong rootfs này.

## Gói tổng update.img

Ngày 08/12/2026, người dùng yêu cầu build lại thành một file tổng. Dùng
pipeline full sbk-dev có sẵn: defconfig SDK/rootfs, vendor all, Buildroot
sdk/legal-info và updateimg. Không đổi cấu hình phần cứng, package pin,
account hoặc ABI của bản sửa. Source/config/script vẫn ở Windows.
Attempt **b2-sbk-full-01** đã build_exit=0 và kiểm đạt ngày 08/12/2026:
native receipt lúc 09:45, Windows readback lúc 09:46 (UTC+7). Chưa nạp board.

Firmware tổng chuẩn R2 là RKFW/AFP, chứa parameter, loader/uboot, misc,
boot, recovery, rootfs, OEM và userdata khởi tạo. Đây là gói nạp toàn bộ:
không coi việc nạp gói này là bảo toàn userdata cũ. Khi cần giữ dữ liệu/
credential/identity trên board, tiếp tục dùng rootfs riêng và chỉ ghi
partition rootfs như hướng dẫn phía trên. Yêu cầu build file tổng không
được coi là ủy quyền xóa/nạp board; checkpoint này chỉ tạo file.

Verifier nhận biết sbk-console-enroll.service trong rootfs để chạy cùng
kiểm ARM boot/auth trên cả firmware tổng và rootfs riêng. Nó khởi tạo
account fixture trong scratch trước kiểm sshd; image mẫu cũ chưa có
enrollment vẫn dùng các phép kiểm tương ứng của nó. Hash/transcript/
credential fixture không xuất ra artifact. Không đổi hành vi login board.

Lệnh full dùng launcher như ví dụ phía trên nhưng bỏ --rootfs-only và
--base-artifacts. Verifier full cũng bỏ --base-artifacts; nó mở RKFW/AFP,
so từng payload với rockdev và factory parameter, kiểm boot/recovery FIT,
kernel/DTB/ramdisk, rootfs/OEM/userdata ext4, SDK và target userspace.
Một file để nạp là update.img; SDK/legal/config/log là tài liệu đi kèm,
không cần chọn chúng trong RKDevTool.

Thư mục bàn giao:
`E:\NamNN\sbk_linux\build\boards\ok3562-c\artifacts\b2-sbk-full-01`.

| Artifact | Byte | SHA-256 |
| --- | ---: | --- |
| update.img | 511752778 (khoảng 488 MiB) | d6ca71aff22988c68da3e90a59a2c13ca4eff698bfba6b5120059addd94ea76d |
| application-sdk.tar.gz | 242556921 | 8e01ecae0a6a15656757fe89af99b3dccfd7249a13d1afaec886fca84601b90e |
| legal-info.tar.gz | 681823 | 57e8ff0b6e96021efb1c7c352063cd8076153dadde48f8ce4fe584216af3f04d |
| configuration.tar.gz | 119366 | d1e91cf2755644064f0d3de584887ed6b83620ed05c36ca4006ee14acf5ed7f8 |

Kết quả thực tế:

- sbk-verification.json passed; log `checks/sbk-hjmxp4_y/verification.log`.
  RKFW/AFP có đủ chín payload, so byte với rockdev, đúng layout R2; boot/
  recovery kernel/DTB/ramdisk khớp, ext4 kiểm chỉ đọc, OEM/userdata rỗng.
  package-components.json lưu hash của chín file đã đối chiếu. Userdata
  trong gói là image 268435456 byte khởi tạo, không là backup của board.
- Rootfs mới có release ID b2-sbk-full-01, 328 ELF ARM64, mode overlay và
  mapping account đúng. Các ca pre-init thiếu utility, enrollment rỗng/
  mismatch/đúng, digest đúng/sai, giữ state/sentinel và từ chối state hỏng
  đều đạt trong ARM userspace cách ly.
- SDK vừa xuất đã relocate, cross-build CMake/C++20, chạy probe crypto/
  SQL/thread; closure thư viện, TLS trust/reject, provider và SSH loopback/
  key-only đạt. Không suy userspace thành boot/login UID 1104 trên board.
- Windows đọc lại SHA256 bốn artifact và RKFW header đạt; 45 profile file
  và 11 tool snapshot khớp canonical repo. windows-verification.json ghi
  userdata_payload_included=true, full_flash_preserves_existing_userdata=false,
  board_written=false. metadata-cleanup-check.log có owner/mode ext4 và
  xác nhận hết process/fixture tạm. VM còn khoảng 29 GiB.

Dùng lại kết quả 26 runner/hook/process tests ngày 07/12 vì runner, hook,
config/fixture liên quan không đổi. Delta verifier nhận biết enrollment
trong gói full được kiểm trực tiếp bằng CP2 trên file mới; không chạy lại
full CTest ứng dụng. Commit nền vẫn 3a1c9883efe793295b02ecaf19fe3f959c66543f,
source thay đổi chưa commit/CI. Bảo toàn artifact rootfs riêng trước đó và
cache incremental; không có thao tác flash/erase/partition trên board.

## Bench console/IP và lỗi SSH — 08/12/2026

Người dùng cung cấp output trực tiếp từ board: id xác nhận UID/GID 1104
sbk-maint, pwd là /data/maintenance, image-release.json là b2-sbk-full-01,
recipe digest 836d4a7a49f455f7d19dc2e15c7fbfc9078d6676f60d5a7afee7df48d1813861.
Đã xác nhận phiên đăng nhập console thật; reboot giữ credential/machine-id,
mount cuối boot, I/O và nghiệm thu đầy đủ vẫn chưa kiểm.

Hai cổng chưa có inet/inet6 trong output ip addr. eth0 ban đầu link 1 Gbps
rồi xuống; eth1 lên/xuống nhiều lần ở 100 Mbps rồi lên 10 Mbps. Đây là
bằng chứng dao động link, chưa đủ kết luận lỗi PHY/DTS. no-auto-default=*
chưa tự tạo DHCP profile. Đường SSH hiện vẫn loopback/key-only và firewall
chưa mở management zone; cần scope cấu hình IP/zone/public key riêng nếu
muốn truy cập qua Ethernet.

systemctl --failed có sshd.service; ExecStartPre ssh-host-keys.sh trả 0,
sshd -D -e trả 255. sbk-maint không thuộc systemd-journal nên journal bị
từ chối, không tự cấp thêm quyền. Người dùng xác nhận cả /var/empty và
/usr/share/sbk-edge/var-template/empty không tồn tại trên board.

Nguyên nhân đã đối chiếu source/image: OpenSSH 8.8p1 compile privsep path
/var/empty; ext4 gốc có thư mục này root:root 0755, nhưng var-template
không có. post-build chụp template trước mkusers/fakeroot tạo home sshd.
Pre-init mount tmpfs lên /var rồi seed template nên che mất /var/empty.
Không có tmpfiles rule tương ứng để tạo lại.

Chẩn đoán runtime trên VM dùng đúng rootfs của full-01, mount riêng /var
từ template và account/host-key fixture. Namespace mạng riêng chỉ loopback,
cổng cao 22222: daemon thoát 255 với Missing privilege separation directory:
/var/empty. Chỉ thêm /var/empty mode 0755 trong fixture root-owned thì
daemon listen được và sống hết cửa sổ 3 giây, sau đó dừng process group.
Không kiểm SSH authentication/session trong fixture. Lượt đầu thử port
22 vướng quyền bind trong sandbox; dùng port cao để kiểm đối chứng startup,
không suy lỗi bind đó là lỗi board.

Evidence tại `build/boards/ok3562-c/artifacts/b2-sshd-review-20261208/`:
report.json, image-var-template.log, private-fixture-with-empty.log và
fixture-setup.log. Đã dọn scratch và fixture host key, không đổi source/
config/image hoặc board trong lượt chẩn đoán này.

### Kế hoạch sửa đề nghị, chưa triển khai

1. post-build.sh tạo thư mục privsep rỗng đúng mode trước chụp var-template;
   bảo đảm owner root:root trong ext4/fakeroot. Không đổi đường dẫn/chroot
   hoặc nới permission của OpenSSH, không đổi credential persistent.
2. busybox.fragment bật CONFIG_GROUPS=y để /etc/bash.bashrc không báo
   groups: command not found khi login. Không thêm sudo/nano hoặc quyền
   đọc system journal trong scope này.
3. test_build_sbk.py kiểm hook tạo template có privsep directory.
   runtime_checks.py và verify_sbk.py phải kiểm daemon startup với /var
   được seed như boot, private host keys/loopback và timeout/cleanup.
   Giữ ca thiếu thư mục làm negative regression; không chỉ dùng sshd -T
   trên /var nguyên bản của ext4. Recipe runner reconfigure BusyBox nếu
   cần để applet có hiệu lực; không đổi package pin/toolchain/ABI/GPT.
4. CP1 theo hook/runner liên quan, CP2 ARM daemon/console/SDK và artifact.
   Build/xuất rootfs sửa và gói tổng kèm hash. Để giữ userdata trên board,
   dùng rootfs riêng; nạp gói tổng có userdata vẫn có nguy cơ ghi đè dữ liệu.
   Không tự flash/erase board. Cập nhật evidence/technical doc/SESSION
   khi triển khai; giữ source/config/script canonical trên Windows.

Kế hoạch sửa source/config ở trên chờ người dùng duyệt theo AGENTS.md.
Việc mở DHCP hoặc SSH qua mạng chưa nằm trong kế hoạch ban đầu này.
Người dùng sau đó yêu cầu gộp mạng hai cổng và agent SSH từ Windows cùng
router; [kế hoạch mở rộng](lab-network-ssh-fix-plan.md) đang chờ duyệt,
chưa thay source/config.
