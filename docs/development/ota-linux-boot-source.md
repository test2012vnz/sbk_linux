# U3D2A: MTD kernel của QEMU

Ngày02/12/2026, triển khai theo [plan](ota-linux-boot-source-plan.md) sau
[boot-only U3D1](ota-qemu-uboot-checkpoint.md). Phần đang có: chuẩn bị module MTD
đúng kernel, tùy chọn load/inventory trong guest và native read-only factory B.
Chưa production bootstrap/publisher, RAUC writer/health grant hoặc install authority.
U3D2A r2 đã đạt10 Python cases/
shell syntax và QEMU30,689s, actual Linux B→A→A, source598
SHA9a1723fb3e473a4ca80ac6902ae5e5df3916129fb33287d9dd20765ca04d6d1d.
Evidence local `build/evidence/ota-u3d2-boot-source/r2/verification.json`.

`run-ota-uboot-lab.py --uboot-json FILE --output NEW --mtd-modules-extra FILE`
bật load MTD; bỏ flag giữ bare guest cũ. Gói extra ARM64/kernel6.8.0-151-generic
version6.8.0-151.151 được pin trong dependencies.lock.json, lấy từ Ubuntu metadata
đã xác thực chữ ký. Prep snapshot regular/single-link/nofollow/exact bytes/SHA,
chỉ extract drivers/mtd/*.ko.zst (≤256 entries/64MiB tổng/8MiB mỗi entry), không
install/run module trên host. Package123054272 bytes, SHA
4abe76cb05a8c2ce72bb732bc4368c8fb0b9c734003072d14e470c6ecc2638ba.

Zstd host từ cache và GNU readelf chỉ giải nén/đọc metadata ELF AArch64, ghi hash
tool và mỗi module; kiểm vermagic đúng kernel và dependency closure không cycle/
missing/duplicate. Required modules trong config lock, không tăng port counts.
Tên dependency kernel cho phép dấu '-' và được normalize thành '_' như tên module;
duplicate kiểm lại sau normalize. R1 prep đã chặn trước VM vì dependency hợp lệ
hyperbus-core của module ngoài closure; parser đã sửa, hash/version không đổi.
Copy đúng closure vào hai rootfs LAB, guest root insmod theo dependency order.
Không dùng fallback fake MTD hoặc /dev/mem khi không có driver.

Guest phát inventory bounded≤16 MTD devices (bỏ readonly aliases): name/type/size/
erase size/index/major:minor. Host yêu cầu mỗi boot có inventory không rỗng đúng
slot, lưu cạnh actual root/counter/RAM/two NIC observations. Đây là test evidence,
chưa producer authority/native reader của updater; không xuất raw environment.
Raw CRC/BOOT_ORDER/tries/tail trên host giữ assertion U3D1 sau từng QEMU process.

Actual closure9 modules: cfi_util/cfi_cmdset_0001/gen_probe/chipreg/cfi_probe/mtd/
ofpart/map_funcs/physmap. Cả ba boot thấy MTD mtd0, name0.flash, type nor,
size134217728/erase262144, major:minor90:0. Linux gộp hai flash banks128MiB, trong
khi envstore host chỉ là bank1/64MiB: environment nằm offset64MiB của MTD này,
không được mặc định offset0 từ file image host. Không đổi -bios/topology/firmware.
Firmware SHA2225b16da3423464ee0a504614ddf8f1f70e35074aa0b315fe1bfa9b24fe4c29 reuse
đúng; read-only images/raw CRC/tries/tail vẫn đạt, RAM256MiB/hai NIC giữ nguyên.

Sau khi biết actual MTD name/geometry sẽ chốt protected policy và native reader
chỉ mở character device O_RDONLY, ioctl/readback; không suy offset từ dung lượng.
Linux MTD đang có không tự chứng minh installed verity/secure counter/boot health.
Reuse đúng firmware hash/config/patch U3D1; không C++ app build/full matrix trong
module discovery. Kernel/QEMU/guest và host metadata đều có evidence riêng.

## U3D2B native reader đã đạt checkpoint chỉ đọc

`boot_source.hpp` bổ sung NorBootPolicy/UBootVariables và opaque ObservedLinuxBoot.
Policy trusted caller xác định MTD name/geometry/offset/environment size/max tries
và các slot→sysfs root serial; chưa loader production hoặc protected bootstrap.
Backend này cần NOR/serial block root, không hỗ trợ tự động eMMC/file environment.
Parser bounded128..256KiB/power-of-two,1..8 slots,≤512 variables; CRC32 LE và
double-NUL/zero padding, duplicate keys/full order, counter hex theo U-Boot setexpr
được kiểm. Chỉ giữ BOOT_ORDER/tries, không giữ/export body hoặc biến khác.

Factory thực đọc proc cmdline, root st_dev/sysfs serial, MTD sysfs và MEMGETINFO,
chỉ mở character device O_RDONLY/NOFOLLOW/NONBLOCK. Device root-owned không có
group/world write, rdev/inode/path và exact NOR size/erase/writesize1 phải khớp.
Không mở /dev/mem, không fallback file model, không lệnh ghi/erase. Kernel proc/
sysfs filesystem magic được kiểm. Snapshot giữ original boot/namespaces/window/
stop và SHA environment nội bộ, FD pin; check đọc lại và latch invalid khi thay
đổi hoặc hết hạn≤500ms. Clock outlives view, một serial owner, không thread-safe;
kernel I/O không có hard realtime cancellation. View không là writer lock/reserve
hoặc chứng minh environment không thể đổi rồi phục hồi giữa hai lần capture.

Probe development nhận fixture profile file readonly/root-owned/≤16KiB, strict
duplicate/type/depth/field bounds; chưa production enrollment. Kiểm actual capture/
recheck, wrong geometry/root serial, original cancel, expiry và không revive.
`--boot-source-probe ELF --probe-sysroot ROOT` chỉ cùng --mtd-modules-extra; recipe
kiểm ELF AArch64/interpreter và copy bounded measured dependency closure (≤32 libs),
ghi hashes. Hai root images64MiB cho probe/libs, RAM256MiB/hai NIC giữ nguyên.
Host ghép native boot ID/root/tries với observations độc lập của guest/U-Boot và
raw NOR readback. B đã đạt9 units native,2 Python CTests/10 cases và QEMU32,890s;
[checkpoint B](ota-linux-boot-source-checkpoint.md) tách với baseline A. Không dùng
source/board khác để nhận cùng kết quả.

Native build nhóm `sbk-edge-boot-source-tests sbk-edge-boot-source-probe`, hai Python
CTest nhỏ và ARM build riêng probe; toàn app/matrix chưa chạy ở component này.
Không nối catalog hoặc cấp install_authority, không có effect grant/RAUC writer.

U3D3 đã thay API prototype: BootRootSlot chứa id canonical/bootname/serial,
BootAttempt.bootname và current_bootname giữ U-Boot name; current_slot giữ canonical
ID. Profile LAB v2 từ file qemu-nor-boot-source-v2.json, không tự đọc/migrate v1.
BOOT_ORDER nay unique known subset, có thể rỗng; vẫn bắt buộc đủ counters của mọi
configured slot, kể cả omitted. B checkpoint full-order phía trên là lịch sử;
[U3D3 technical/evidence](ota-rauc-target.md) kiểm source mới với11 units và actual
RAUC status. Identity map theo actual root serial/bootname, không vector position.
Profile LAB chưa là protected production bootstrap hoặc authority cấp install.
