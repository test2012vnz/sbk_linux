# U3D1 — QEMU bootloader lab

Ngày02/12/2026, boot-only checkpoint đã đạt theo [plan](ota-qemu-uboot-plan.md) và
[kết quả U3D1](ota-qemu-uboot-checkpoint.md). Package prep
Ubuntu u-boot-qemu2025.10-0ubuntu0.24.04.4/all đã kiểm hash/shape; payload1533992
bytes SHA c06841c0f6566f27dac0e71182011216883a30158a2de31614937f73b10ec04c
được pin riêng. R5 đã boot Linux B→A→A, CRC/counter/tail readback đúng, ba boot ID
khác nhau trên256MiB/hai NIC. Chỉ bare Linux, chưa signed install/full OTA/board.

## Artefact boot ngoại tuyến trên VMware

Ngày 05/12/2026, recipe `build-qemu-uboot.py` build lại U-Boot 2025.10 trên
Noble x86_64, dùng đúng 2 archive, 3 gói công cụ, 49 patch distro và 1 patch
LAB theo lock. Config giữ sector 256 KiB, environment 16 KiB và CFI word
write. `fw_printenv` và `fw-env-guarded` cùng build từ firmware/config này.
`stage_executable` kiểm ELF AArch64, interpreter và closure của cả hai helper
trên sysroot LAB từ các gói đã xác minh. Binary và SHA của checkpoint nằm ở
[manifest](../../build/evidence/native-arm64-boot-inputs/attempt1/reports.sha256).

Kernel ARM64 `6.8.0-151.151` và BusyBox xác minh bằng chỉ mục APT đã ký. Hai gói
module đối chiếu SHA theo lock. Helper hiện có xác nhận kernel Image, ABI và
`vermagic`, dependency order của chín module MTD và ba module cài đặt
`dm_bufio`, `dm_verity`, `rtc_pl031`. Xem [kiểm kernel và module](../../build/evidence/native-arm64-boot-inputs/attempt1/kernel-static.json).
Các bước này đọc tệp, build và kiểm tra nội dung ngoại tuyến. Boot, hiệu ứng
ghi NOR và install/rollback thực tế còn mở trên máy mới.

Cache dùng lại ở `~/work/sbk-arm64-boot-inputs` trên VM, bind vào
`/var/tmp/boot` để dùng các đường dẫn trong metadata. Cache ARM64 cơ sở bind
vào `/var/tmp/arm64`. Giữ firmware, `.config`, source/build cache phục vụ
incremental, gói đã ghim và hai helper. Bản clone riêng khi build guarded
helper cùng các tệp giải nén phục vụ kiểm kernel đã được dọn.

## Recipe và giới hạn

First boot checkpoint đã fail closed ở stock CFI buffered saveenv; no Linux slot
pass. Actual emulator8.2.2 Ubuntu1.18 khớp upstream reported issue2343, wall-clock
control vẫn fail; bỏ icount không là fix. Runner nay fail-fast khi controlled boot
script báo lỗi (control0,403s), không chờ timeout150s. Source-builder firmware
variant hiện tại qemu-arm64-cfi-word-write-env16k-noop dùng orig+distro đúng pin,
qemu_arm64_defconfig có hai config deltas và một patch LAB bên dưới. Không tự cấp
capability hoặc bỏ saveenv/readback/CRC guard. Build source/toolchain/config/patches
SHA vào metadata format2; đây là local LAB input, không authenticated updater DTO.

`python3 tools/ota/prepare-qemu-uboot.py --output NEW_LAB_ROOT --package-file FILE`
chỉ nhận fresh output dưới /var/tmp hoặc repository/build, không overwrite/
recursive cleanup. Package được tải riêng từ locked HTTPS URL, exact bytes/SHA
và32MiB cap kiểm trước extract; default khi không có --package-file là cache local.
Input regular/single-link/no-follow chỉ đọc vào private snapshot rồi hash lại,
không overwrite/publish cache; recipe không tự fetch hoặc install network input.
dpkg-deb metadata version/architecture được kiểm trước
extract payload vào isolated package root. Không dpkg install/apt upgrade/maintainer
scripts hoặc host device writes. Firmware payload phải regular/single-link/64KiB..
8MiB, metadata uboot.json ghi package+firmware SHA và boot_verified=false/
real_ab_verified=false/install_authority=false. Đây là local LAB artifact report,
không authority input cho current updater/catalog.

Boot profile/image builder/guest observations/UART fallback checkpoint còn đang
triển khai. Stock package không tự chứng minh redundant environment/secure boot/
rootfs verity/antirollback/board compatibility. Giữ C4D5 target unknown khi thiếu
actual privileged boot source. Package prep không cần C++ build hoặc sanitizer.

`tools/ota/build-qemu-uboot.py --packages DIR --cross-prefix PREFIX --host-gnutls-library LIB --output NEW`
nhận các archives/tools theo source lock, copy+hash snapshot, extract data-only
tar có bounds và apply distro patch series bằng fixed patch invocation. Bison/flex
private prefix, existing ARM64 compiler argument; no host install/SDK alteration.
Make chỉ firmware LAB, no application matrix. Baseline/after config diff phải đúng
buffer write y→n và ENV_SIZE0x40000→0x4000, giữ ENV_SECT_SIZE0x40000. Một local
patch CFI no-op được snapshot/hash rồi apply sau49 distro patches, ghi riêng trong
local_patches; exact lock policy/config/patch list kiểm trước boot. Patch chỉ bỏ
programming khi word hiện tại bằng word cần ghi theo đúng port width; khác giá trị
giữ erase compatibility/status/timeout cũ. Không thay security config/CRC/erase.

Historical word-write source build đã apply49 distro patches, config delta một flag;
private GnuTLS dev headers và explicit host runtime library giải quyết host
mkeficapsule dependency, không tắt security configs. Incremental firmware36,363s
đạt,1532584 bytes SHA c4799b35938f0f5183bb85e2372081843c967bc88d22e5058e4a3b42dd5d5ec2.
Build này boot Linux B được nhưng chưa đạt fallback trong host deadline; không
coi historical binary này là variant tối ưu hoặc toàn luồng pass.

R3 actual Linux B đã boot rồi warm-reset chọn A; saveenv chưa xong trước host
deadline. Diagnostic r4 registers/symbols xác nhận remaining-word counter vẫn
tiến, không chứng minh deadlock. R4 env16KiB riêng lẻ vẫn timeout153,821s do upstream
env/flash.c ghi trả phần dư sector. Bản tối ưu kết hợp env16KiB, no-op CFI patch
và fresh NOR0xff để phần dư erased không bị lập trình thừa; không đổi geometry.
Metadata LAB variant cũ bị từ chối, cần rebuild LAB; không đổi schema dữ liệu hay
config của gateway. Bản tối ưu đã đạt checkpoint r5, toàn QEMU28,495s gồm image prep
và hai processes; firmware build43,458s, không C++ app/full matrix.

Runner còn kiểm exact UART counters B(3,0)→A(2,0)→A(1,0) và mỗi Linux boot có
duy nhất một selection trước nó, ghi wall elapsed để phân biệt ghi CFI chậm với
deadlock. Counter/guest observations là bounded LAB evidence, không authority.
NOR image fresh được ghi0xff, sentinel tại0x8000 ngoài environment16KiB nhưng trong
sector256KiB. Sau trial và cold restart, đọc raw environment/CRC32 little-endian,
reject duplicate/shape/padding/size sai, đối chiếu BOOT_ORDER/B_LEFT/A_LEFT và giữ
sentinel. Không xuất toàn bộ environment. Bỏ saveenv bootstrap thừa; script vẫn
lưu bootcmd và counter trước mọi kernel jump. Test này không chứng minh power-cut.

Runner `tools/qemu/run-ota-uboot-lab.py --uboot-json FILE --output NEW_ROOT` dùng
cached packages/kernel release qua arguments, tạo boot ext4192MiB + root A/B mỗi
16MiB readonly và state pflash64MiB riêng; không host mounts/loop/block I/O. Kernel
Image ARM64 magic và busybox ELF AArch64 được kiểm, package/input hashes ghi trong
inputs.json. Three virtio disks có serial SBKLAB-boot/A/B và fixed LAB topology;
đây là lab layout, không áp đặt device names lên platform adapter của board.

Script giảm tries và saveenv trước boot, B deliberately reboot không confirm,
A poweroff. Hai QEMU processes phải quan sát B,A rồi A, three distinct Linux boot
IDs, actual mount major:minor→sysfs device serial/slot marker/cmdline khớp, MemTotal
196608..262144KiB và hai configured MACs. UART bounded2MiB/line16KiB/host150s mỗi
process; timeout kills/reaps own group. Stock bootdelay0 được abort bằng queued
UART key ở setup; restart không inject selection/reset tries. Image files không
được đổi checksum khi readonly. Chưa full apps/route/firewall/health mark/gate.

## Boot theo cặp slot khi kernel lỗi

Trong script LAB dùng kernel riêng theo slot và biến chọn slot cục bộ,
`saveenv` lưu bộ đếm trước khi đọc kernel của slot đã chọn. Script chỉ đặt
`bootargs` sau khi đọc kernel thành công. Nếu `booti` trả về, script khôi
phục giá trị `bootargs` đã có hoặc xóa biến nếu trước đó chưa đặt, rồi mới
thử slot tiếp theo. Lần `saveenv` sau giữ nguyên giá trị `bootargs` ban
đầu, tránh lưu nhầm root device và slot của kernel lỗi. `fileaddr` và
`filesize` vẫn do U-Boot cập nhật khi lệnh `load` thành công.

Khi hết lượt và không slot nào boot được, script LAB dừng ở
`SBK_NO_BOOTABLE_SLOT`. Bootloader/BSP của board cần xác minh riêng đường
factory recovery. Thay đổi script áp dụng cho boot image LAB mới, không
cần migration dữ liệu hay đổi định dạng NOR. Script legacy và bộ đếm A/B
giữ hành vi cũ. Hồi quy thuộc `qemu_generation_lab_test.py` và checkpoint
OTA-T16 trong [ma trận RL10](rl10-ota-transfer-interruption-plan.md#đối-chiếu-ma-trận-đóng-rl10).
