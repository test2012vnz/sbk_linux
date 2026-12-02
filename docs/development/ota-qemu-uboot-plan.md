# U3D1 — nền bootloader QEMU A/B thật

Ngày02/12/2026, tự duyệt theo ủy quyền P0 active. C4D5 native checkpoint đã đạt
source589 SHA24be59453f8185535f5b59a86d20e6f9240a7dbe0bd27b3f1fd61ff509bf8123;
mọi job terminal, không đổi inputs của job đang chạy. Giữ [U3](ota-release-admission-plan.md)
và [actual target plan](ota-target-catalog-plan.md), không thay toàn mục tiêu bằng
metadata compatible. Native files/flags không chứng minh boot pipeline; QEMU
direct-kernel hiện tại không có bootloader A/B source để cấp actual target proof.

## Mục tiêu và scope trước source

Dựng lab bootloader ARM64 có persistent boot state, boot real Linux root A/B trên
hai disk image khác nhau, trial hết lượt phải fallback và còn đúng sau QEMU process
restart. RAM256MiB, hai Ethernet có MAC/role WAN-LAN trong lab profile. Đây là bước
boot pipeline trước RAUC/gate integration, chưa signed install hoặc health-confirm
production. Không tạo install grant hoặc capabilities thật từ successful UART JSON.

Files dự kiến: dependency lock cho firmware LAB, tools/ota/prepare-qemu-uboot.py;
tools/qemu runner/boot-script helpers, tests/qemu guest init và focused Python tests;
layout/profile lab riêng, packaging/ota/README và technical/SESSION. Không sửa SDK/
board thật, business logic hardware counts, network/tunnel, OTA service hiện tại
hoặc production keys. Firmware không nạp board thật; host chỉ ghi regular image
files trong fresh isolated directory, không loop/mount/write host block devices.

## Các bước gom triển khai

1. Pin Ubuntu u-boot-qemu2025.10-0ubuntu0.24.04.4, architecture all, package2,791,708
   bytes/SHA997cd55ca82e64163595249d1b8117732e6ad4c22a67634e605286cc61508c27
   từ local signed Ubuntu metadata. Tải HTTPS có hash/size cap, extract package
   vào fresh LAB root bằng dpkg-deb, không install/scripts host. Chỉ chọn payload
   qemu_arm64, ghi artifact/version/checksum/provenance; không package production.
2. Tái sử dụng cached kernel6.8.0-151-generic ARM64/busybox/QEMU inputs đã có, ghi
   exact package/binary hashes. Không rebuild toàn bộ app hoặc toolchain để thử
   bootloader. Chuẩn bị boot disk readonly + hai root disks readonly có slot marker
   khác nhau, serial/topology cố định trong LAB layout; state pflash riêng writable.
   Host image builder dùng fresh regular files, size caps/RAII, không overwrite path
   caller hoặc dùng arbitrary device path. Không rẽ model board trong core.
3. Boot script dùng BOOT_ORDER và BOOT_A_LEFT/BOOT_B_LEFT; decrement và save trước
   boot kernel, truyền slot/root selection cho kernel. Không reset tries mỗi boot.
   Thử B một lần rồi guest không confirm/reboot: boot sau phải A. Restart QEMU giữ
   environment, B hết lượt không tự sống lại. Readback environment trên UART và
   Linux actual root device/slot marker/boot ID/RAM/NICs phải cùng khớp.
4. Guest bare init chỉ đo boot/root và chủ động reboot/poweroff trong lab. UART
   reports là evidence fixture, không typed Root service authority cho updater.
   ROOT-only environment edit qua console là setup, không ProductionBackend.Mark.
   Chưa chạy full Manager/Runtime/Connector ở scope boot-only thì ghi đúng giới hạn.
5. Sau boot spike mới nối actual boot/environment/layout discovery và privileged
   one-owner effect gate/RAUC in-flight lease/readback. Stock environment persistence
   không là redundant/power-cut-safe environment, secure boot, antirollback counter,
   rootfs dm-verity hay image-reader conformance. Không nâng các thuộc tính đó để
   làm admission green. U3D2 phải kiểm boot-state atomicity và fail-after-remote-effect.

## Tương thích và kiểm thử

R5 boot-only đã đạt: [checkpoint](ota-qemu-uboot-checkpoint.md),596 inputs
SHA733ba18e961fdbee5ae11c37ceaccc6b89693935b47a0e92871fd1fc3272c3c4,7 Python cases,
firmware make43,458s và QEMU28,495s. Actual Linux B→A→A/raw CRC/counters/tail/readonly
hashes đúng, RAM256MiB/hai NIC. No signed install/health authority/production pass;
U3D2 actual privileged boot source/effect gate và RAUC integration còn tiếp tục.

LAB dependency không đổi C++ runtime/IPC/schema/data layout hoặc current source
catalog contract. Existing direct-kernel runner và C4D5 install_authority=false giữ
nguyên; image mới có boot profile riêng và không dùng cho board chưa chốt.

Gom package prep/image/boot script/guest assertions/technical rồi một Python
checkpoint: strict image/profile/CRC/path bounds và QEMU boot/fallback/restart dưới
256MiB/hai NIC. Dependency prep có thể kiểm hash/package/firmware shape trước để
tránh viết flow dựa vào firmware không tồn tại, không coi nó là boot test. Không
chạy C++ Debug/ASan/TSan/Release sau từng helper; full CP2 gom khi actual platform/
boot source/gate nối vào updater. Source/evidence freeze theo checkpoint, giữ lỗi
thật, không tăng RAM/số NIC/consumer freshness hoặc giả mark-good để pass.

## Nguồn chính thức

### U3D1 r3: kiểm tra treo sau warm reboot

R3 đã terminal: firmware word-write lưu environment trước boot và Linux slot B
đọc đúng root vdc/serial SBKLAB-B, RAM209348KiB/hai MAC. Linux reboot về U-Boot,
đọc environment OK và chọn A/A_LEFT2/B_LEFT0, nhưng treo ở lần saveenv tiếp theo;
host deadline153,845s đã kill/reap. Chưa fallback pass. Tự duyệt chẩn đoán bằng
monitor Unix private/QEMU registers và symbol mapping trên firmware LAB, fresh
environment riêng, reuse readonly images; không thay bộ đếm hoặc bỏ saveenv.
Chỉ sửa runner/firmware LAB khi xác định được cause; giữ failed evidence r1/r3,
không chạy full application matrix. Nếu cần thay config phải ghi exact delta và
verify lại boot/fallback/restart, không nâng source capability của updater.

Diagnostic private monitor r4 chứng minh không deadlock: PC tại flash_read16/
flash_write16/flash_isset/flash_write_cfiword, remaining-word counter giảm liên tục
qua bốn samples. Word-programming cả ENV_SIZE256KiB tốn thời gian TCG; không quy
kết warm-reset hỏng chỉ từ timeout. Tự duyệt variant LAB env16KiB: ngoài buffered
write y→n, đổi CONFIG_ENV_SIZE0x40000→0x4000; ENV_SECT_SIZE0x40000/offset/CRC giữ
nguyên, không cache unsafe hoặc bỏ saveenv. Build incremental đúng firmware đã
pin49 distro patches, metadata ghi cả hai deltas và firmware mới; same checkpoint
Python/QEMU với fresh state, không rebuild C++ apps. Metadata LAB cũ có variant
khác phải bị từ chối, không migration production/data owner. Test bounds/CRC/root
observations và read-only hashes giữ nguyên; trial/health/install còn tách riêng.

Checkpoint env16KiB dùng public firmware builder từ fresh root để kiểm recipe
reproducible thay vì dựa vào resumed workspace thủ công; config-header đổi vốn
cần compile firmware. Chỉ một firmware build, không C++ gateway/matrix. Runner
ghi elapsed selection/guest và kiểm exact counters B3/0→A2/0→A1/0 qua restart,
không chỉ nhận đúng tên slot. Guest report phải có đúng một selection trước nó,
cardinality bounded, thêm observations này là LAB evidence không install grant.

### Tối ưu phần dư sector đúng ngữ nghĩa NOR

Source env/flash.c của đúng pin bảo toàn và ghi trả ENV_SECT_SIZE-ENV_SIZE, nên
env16KiB riêng lẻ vẫn ghi cả sector. Phân tích này không là boot pass r4. Tự duyệt
patch LAB tối thiểu trong packaging/ota: flash_write_cfiword trả OK sớm chỉ khi
đọc đúng port width thấy word hiện tại đã bằng word cần ghi; khác giá trị vẫn đi
đường erase/program/status/timeout cũ. Không sửa signature/security/CRC/erase size.
Pin SHA patch vào dependency lock, snapshot/apply sau49 distro patches và ghi
provenance trong firmware metadata; chỉ variant QEMU riêng được dùng patch này.

Khởi tạo image NOR fresh bằng0xff đúng erased state, thêm sentinel ngoài vùng
environment nhưng trong sector để kiểm phần dư được giữ thật. Sau mỗi QEMU process
đọc CRC32 environment16KiB và BOOT_ORDER/A_LEFT/B_LEFT từ raw image, đối chiếu UART
và sentinel; không chỉ nhận file tồn tại là persistence. Bổ sung regression CRC/
duplicate/truncated/bounds/tail-change, gom Python+firmware+QEMU một checkpoint;
không C++ app/matrix. Bỏ saveenv bootstrap thừa vì boot script đã lưu bootcmd cùng
selection trước jump; bảo toàn save-before-each-boot. Không viết source trong lúc
r4 còn chạy; thu terminal trước. Không power-cut/secure-counter/real install claim.

Prep r1: archive.ubuntu.com trả403, security.ubuntu.com trả200/exact2,791,708 bytes
cho cùng package đã pin. Chuyển URL sang official Ubuntu security mirror, giữ SHA/
version/TLS; redirect allowlist chỉ hai official HTTPS repository prefixes, không
fallback HTTP. Source metadata/Ubuntu package page xác nhận cùng2025.10 release;
không đổi version để tránh lỗi tải. Private snapshot được hash trước extract,
shared cache chỉ đọc, không extract trực tiếp từ cache có thể thay đổi.

First grouped checkpoint r1: shell syntax/3 Python cases đạt, image prep đạt;
actual U-Boot chọn B/decrement B_LEFT=0 nhưng CFI saveenv buffer-write timeout tại
0x4000000, script fail closed không boot Linux. QEMU được killed/reaped theo150s
host deadline, source594 SHAd9e42871c737a3b72489fda1cf80c81ef8cb55f03c1077ac6b03ff1e1457408e.
Tự duyệt thử actual wall-clock TCG (bỏ icount artificial time của old app harness)
cho firmware/flash timing, RAM/NIC/counter/write guards không đổi. Đây là giả thuyết
cần thử, chưa kết luận root cause. Không fallback file-state hoặc skip saveenv;
chỉ rerun boot group/focused tests, không C++/matrix. Nếu flash vẫn fail phải xử lý
firmware/backend tương thích trước Linux boot proof. Preserve failed logs r1.

Upstream QEMU issue2343 mô tả đúng CFI write-buffer timeout với8.2.2; actual cached
binary8.2.2 Ubuntu1.18. Chưa coi wall-clock là fix. Thêm runner fail-fast khi boot
script đã được setup báo SBK_BOOT_FAILED/NO_BOOTABLE, thay chờ host150s ở prompt;
timer budget không tăng. Chạy một control wall-clock trên readonly images đã prep
với fresh env file để phân biệt timing và backend. Nếu reproduces thì chốt r1/r2
negative evidence, xử lý buffered-CFI compatibility ở firmware/emulator thực; không
giảpersist/drop guard. Không re-extract/rebuild apps/kernel cho control probe.
[Primary issue](https://gitlab.com/qemu-project/qemu/-/issues/2343).

Control r2 wall-clock vẫn CFI timeout, fail-fast0,403s; không phải fix icount.
Tự duyệt build firmware QEMU riêng từ Ubuntu2025.10 orig+debian source đã pin,
apply đầy đủ distro patches, qemu_arm64_defconfig với duy nhất buffered CFI write
disabled (CONFIG_SYS_FLASH_USE_BUFFER_WRITE=n). Single-word programming vẫn là
real NOR driver/saveenv/checksum/readback, không RAM/file-model state. Không tắt
chữ ký, CRC hoặc boot-state guards. Đây là LAB workaround cho emulator, không đổi
firmware board chưa chốt hoặc production profile/capability. Theo [U-Boot Kconfig](https://raw.githubusercontent.com/u-boot/u-boot/v2025.10/drivers/mtd/Kconfig).

Scope bổ sung tools/ota/build-qemu-uboot.py, source/tool pins trong dependency lock,
runner nhận metadata source-build format2, cùng technical/SESSION. Inputs orig
tar SHA b4f032848e56cc8f213ad59f9132c084dbbb632bc29176d024e58220e0efdf4a/33803092
bytes và distro tar SHAe1cd6ae30620d4690f0c2969255b8957ed8ab0cb5c6957352e44b0e8413f14cc/222252
bytes từ official Ubuntu dsc. Native bison/flex extract private; existing ARM64
cross compiler argument riêng. Không apt install, không sửa cached stock firmware/
emulator hoặc existing toolchain. Source tar limits/hash/private snapshots trước
extract/apply patches, fresh build output, record config/compiler/binary SHA. Test
Word-CFI actual boot/fallback/restart trên same readonly images bằng new env file,
không recompile application/matrix. Stock failed images/logs giữ riêng.

Source-build r1 apply49 distro patches/config delta đúng one bit đã đạt, make
chặn ở host mkeficapsule thiếu gnutls/gnutls.h. Tự duyệt thêm pinned GnuTLS dev
headers vào private host-tools và explicit current host libgnutls argument/checksum
cho riêng host utility flags. Không tắt secure boot/capsule/signature configs để
né dependency, không apt install hoặc sửa system library. Resume incremental make
trong chính failed build root đã kiểm snapshots/config/patch statuses, giữ logs
r1 và ghi resume log mới; public fresh recipe bổ sung header/library input tương
ứng. Core/runtime app sources và firmware config delta không mở rộng.

Python urllib GET bị403 ở cả hai official repositories, trong khi standard curl
HTTPS GET từ security mirror thành công, size/SHA đúng pin. Để recipe offline và
tránh lặp network download, prep tách fetch: nhận --package-file hoặc cache có
sẵn, copy bounded vào private snapshot/hash rồi extract. Tải public artifact bằng
curl TLS đã kiểm, không nới TLS/hash hoặc đổi firmware. Boot/image runner nhận
prepared metadata, không tự tải/cài package. Đây là dependency preparation, chưa
boot/slot/environment proof.

[U-Boot QEMU ARM](https://docs.u-boot-project.org/en/v2026.10/board/emulation/qemu-arm.html)
chỉ cách boot firmware và persistent pflash environment; package version LAB pin
riêng, không suy mọi tính năng của docs mới vào binary Ubuntu2025.10.
[RAUC1.15.2 integration](https://rauc.readthedocs.io/en/v1.15.2/integration.html)
mô tả boot-order/tries, redundant environment và userspace fw tools. Thiếu readback/
grant/quiescence vẫn pending/unknown, không coi API timeout là remote effect hủy.
