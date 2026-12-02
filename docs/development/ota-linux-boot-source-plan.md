# U3D2: nguồn boot Linux và đường đến RAUC

Ngày02/12/2026, tự duyệt theo ủy quyền P0 active; U3D1 r5 đã terminal/unchanged.
[Boot checkpoint](ota-qemu-uboot-checkpoint.md) đạt bare Linux B→A→A nhưng updater
vẫn target unknown/install=false. Không dùng UART JSON để cấp quyền cài.

## Mục tiêu và nhóm triển khai

1. Nối readback boot-state từ chính Linux guest: actual root mount major:minor,
   slot marker/cmdline, sysfs topology và MTD environment được kernel nhận diện;
   CRC/tries/BOOT_ORDER phải cùng khớp U-Boot và host image readback. Ubuntu kernel
   hiện MTD/CFI là module, gói modules thường không chứa chúng. Chuẩn bị đúng
   linux-modules-extra6.8.0-151.151/ARM64 từ Ubuntu signed archive metadata, pin hash,
   chỉ extract dependency closure cần thiết. Không apt install hoặc sửa kernel host.
2. Bổ sung Linux adapter read-only có kiểu/limits/lifetime rõ: policy topology
   được provision riêng (không lấy từ candidate), chỉ mở MTD character device
   read-only/nofollow và đối chiếu sysfs/MEMGETINFO/size/erase geometry. Không gọi
   /dev/mem hoặc fallback regular file khi driver thiếu. Root mount/slot/birth/
   namespace/context đổi phải invalidate, không tự sửa boot state trong observer.
3. Chuẩn bị U-Boot fw tools/RAUC1.15.2 target theo source đã pin, libc/ABI đúng
   ARM64; giữ quyền cài/boot-state ở một privileged owner. Gate effect/grant phải
   bind job/op/boot/slot/release/config/data/deadline và readback. D-Bus timeout
   không tự đồng nghĩa remote effect đã hủy; cần lease/quiescence/reconcile.
   Chưa có authority này thì không expose install/Mark từ Web/IPC.
4. Nối signed inactive-slot install → real trial → health-confirm hoặc fallback
   trong QEMU profile riêng khi các bước trước có đủ proof. Config/data owner
   pairing và persisted journal đi cùng, không thay bảo mật bằng compatible string.
   Installed dm-verity/secure counter/redundancy/power-cut vẫn gate riêng; không
   nhận bundle format verity là installed rootfs đã bật dm-verity.

## File/component và tương thích

### U3D2B cụ thể trước source native

A r2 đã terminal/pass, actual0.flash NOR128MiB/erase256KiB/mtd0/90:0; env offset64MiB.
Tự duyệt Linux NOR read-only factory trong boot_source.hpp/.cpp, target riêng link
existing release_files để dùng ObservedLinuxSystem/Guard. Policy typed chứa MTD
name/size/erase/environment offset+bytes/max tries và vector slot→actual root serial,
không lấy từ candidate hoặc dùng số cổng. Slot1..8/token16, env128..256KiB/power-of-two,
tries đọc hex như U-Boot setexpr (max policy≤255); profile QEMU dùng A/B,16KiB/max3.

Parser chỉ trả BOOT_ORDER/BOOT_<slot>_LEFT: kiểm CRC32 LE/duplicate/terminator/padding/
limits và full slot set; không giữ/export environment variables khác. Factory đối
chiếu proc cmdline, root st_dev/sysfs serial, sysfs MTD name/dev/type/size/erase,
device char owner/mode và MEMGETINFO. O_RDONLY/NOFOLLOW/NONBLOCK, bounded pread đúng
region; không MEMERASE/write hoặc regular-file fallback. Snapshot opaque giữ FD/
original clock/cancel/boot+namespaces và env SHA nội bộ, age≤500ms; check re-observe,
thay đổi/expiry latch invalid, không renew. Kernel I/O không có hard realtime bound.

Native units parser/policy/missing MTD, lab probe actual capture/check/wrong geometry/
wrong serial/cancel/expiry. Probe chỉ development, fixture file policy riêng readonly;
chưa protected bootstrap/typed install authority. QEMU stage thêm probe+đúng ABI libs
khi ARM target đã build, root image tăng theo payload nếu cần nhưng RAM256MiB/hai
NIC giữ nguyên. Gom API/reader/probe/package/tests/technical rồi native group và
ARM/QEMU một checkpoint; no full app/sanitizer matrix. ASan parser/lifetime gom CP2.

Probe packaging chốt theo actual sysroot ARM64 hiện có, measured ELF closure≤32,
root disk64MiB mỗi slot để chứa libs; RAM/NIC không tăng. Hai Python unit suites
thêm CTest nhỏ để CI giữ regression format/closure, không chạy VM trong CI thường.
Root-owned profile fixture strict JSON/≤16KiB, không giả là production trust store.

Kernel LAB dependency pin trong dependencies.lock.json, tools/ota package prep và
tools/qemu/ota_uboot_lab.py/run-ota-uboot-lab.py; guest init/probe cùng focused tests.
Linux observer dự kiến platform/linux/include/sbk_edge/platform/linux/boot_source.hpp
và src/boot_source.cpp, CMake và test/lab tương ứng. Update-platform/protected
bootstrap chỉ mở rộng sau khi actual MTD topology đã quan sát được; cấu hình số
cổng business logic, hardware schema và control semantics giữ nguyên. Board thật
có profile/backend riêng, không hard-code QEMU paths trong domain.

Đây là thứ tự triển khai, chưa là tất cả các interface đã viết. Phần target RAUC/
effect gate ghi chi tiết argv/ownership/schema trước source sau khảo sát pin hiện
có, giữ chung mục tiêu U3D. Không tự commit/push hoặc thao tác board/tunnel. Host
chỉ tạo fresh regular images trong /var/tmp/repo build; block/MTD I/O chỉ ở guest
ảo đã định danh và chỉ backend được duyệt mới có writer.

## Checkpoint

B đã đạt [native/ARM/QEMU checkpoint](ota-linux-boot-source-checkpoint.md), source603
SHA82de9c011abb9f07ba7624c810a9948a96ce3b6b3b78bebbd5336268526e3a1a,9 C++/10 Python
cases, QEMU32,890s/ba boot. Chỉ read-only observations với profile LAB, chưa publisher/
production bootstrap hoặc RAUC effect authority; tiếp tục bước3/4, không chốt U3D.

U3D2A gom pin/closure module, optional --mtd-modules-extra, guest load/inventory và
focused tests trước khi viết native factory: tên/geometry MTD phải được quan sát
trên actual kernel, không đoán offset từ dung lượng hoặc hard-code path trong core.
QEMU virt8.2.2 tạo pflash0 kể cả -bios, load firmware vào MMIO region; giữ topology
đã pass U3D1, không tự đổi boot layout trước khi có evidence cần thiết. Gói extra
pin123054272 bytes/SHA4abe76cb05a8c2ce72bb732bc4368c8fb0b9c734003072d14e470c6ecc2638ba
đã đối chiếu Ubuntu signed metadata, download/extract91 MTD modules đạt. Chỉ copy
closure cần thiết vào rootfs16MiB; không cài module vào host hoặc rootfs toàn gói.

Native observer ở bước2 và target RAUC/effect gate bước3 chưa được viết. A kiểm
availability/inventory trước, không công bố raw environment authority hoặc upgrade
catalog target. Sau actual geometry mới chốt policy/profile/bounded native reader.

Gom module packaging/readback/observer/tests/technical rồi một nhóm native Debug
trực tiếp + ARM64/QEMU256MiB/hai NIC, reuse firmware U3D1 khi binary/config/patch
không đổi. Missing driver/wrong geometry/CRC/duplicate slot/changed root/expired
window phải fail closed. Không chạy app full matrix sau mỗi helper; CP2 gom full
Debug/Release và sanitizer boundary sau khi luồng privileged install đã nối.
Lưu SESSION/evidence/provenance từng checkpoint, phân biệt actual guest với model.

## Tài liệu nền

[RAUC1.15.2 integration](https://rauc.readthedocs.io/en/v1.15.2/integration.html)
phân biệt target tools/kernel/bootloader và cách map slot ổn định; gói/phiên bản
module phải theo đúng kernel đang boot, không chọn HWE cùng tên nhưng ABI khác.
