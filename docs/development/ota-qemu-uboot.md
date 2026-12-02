# U3D1 — QEMU bootloader lab

Ngày02/12/2026, boot-only checkpoint đã đạt theo [plan](ota-qemu-uboot-plan.md) và
[kết quả U3D1](ota-qemu-uboot-checkpoint.md). Package prep
Ubuntu u-boot-qemu2025.10-0ubuntu0.24.04.4/all đã kiểm hash/shape; payload1533992
bytes SHA c06841c0f6566f27dac0e71182011216883a30158a2de31614937f73b10ec04c
được pin riêng. R5 đã boot Linux B→A→A, CRC/counter/tail readback đúng, ba boot ID
khác nhau trên256MiB/hai NIC. Chỉ bare Linux, chưa signed install/full OTA/board.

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
