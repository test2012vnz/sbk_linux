# U3D2C — kiểm công cụ Linux ghi NOR trước RAUC grant

Ngày02/12/2026, tự duyệt theo quyền P0 active, U3D2B job75505 đã terminal/pass và
source603 freeze nhả. [Checkpoint chỉ đọc](ota-linux-boot-source-checkpoint.md)
chưa chứng minh Linux có thể ghi environment, không cấp Mark/install authority.

## Mục tiêu, scope và file dự kiến

Build target-side fw_printenv/fw_setenv từ cùng U-Boot source/config đã pin; thử
một transaction marker LAB trên actual NOR của guest rồi đọc lại/boot lại. Không
ghi BOOT_ORDER/tries trong spike này, không giả marker là health confirmation.
Host không thực thi fw_setenv/không mở MTD/block device; chỉ build/copy ảnh thường.

Files: tools/ota/build-qemu-uboot-env.py; packaging helper tools/qemu/ota_probe_package.py
và ota_uboot_lab.py/run-ota-uboot-lab.py; guest init/test/evidence/technical/SESSION.
Dependency versions giữ nguyên; output fw tools đo ELF/hash/source/sysroot/config.
Firmware SHA phải giữ nguyên sau make envtools, không rebuild toàn firmware/app.
fw_setenv là symlink tới cùng fw_printenv; fixed -c profile LAB dùng MTD0/offset64MiB,
size16KiB/sector256KiB theo actual geometry, không caller arbitrary device pathname.

## Thứ tự gom trước checkpoint

1. Builder kiểm metadata/source lock/config/binary/distro+local patch provenance,
   đọc build root existing hợp lệ dưới /var/tmp; make đúng envtools target bằng
   compiler/sysroot ARM64 arguments. Ghi output vào fresh LAB directory, không
   apt install hoặc thay nguồn firmware. Snapshot hashes những source/input liên quan.
2. Tách ELF closure staging dùng chung giữa probe và fw tools, collision chỉ chấp
   nhận cùng hash. CLI opt-in fw tools chỉ khi có native probe+MTD; profile/lock
   volatile ở /run guest tmpfs, không ghi heartbeat lên persistent storage.
3. Trên B đầu tiên, native observer phải đạt trước khi writer LAB chạy. fw_setenv
   ghi duy nhất SBK_LAB_MARKER=boot UUID trong một flush; đọc lại đúng marker,
   native reader kiểm lại CRC/context. A và cold restart chỉ đọc marker trước;
   BOOT_ORDER/counters vẫn B→A→A và raw host CRC/tail/readonly disks phải khớp.
4. Một checkpoint Python format/package + cross-build envtools nhỏ + QEMU256MiB/
   hai NIC. C++ reader/probe không đổi thì reuse9 native units và exact ARM binary;
   không app Debug/Release/ASan/TSan matrix. Nếu CFI Linux write lỗi, giữ failure,
   không bypass CRC/skip write hoặc claim persistence từ cache; chọn fix emulator/
   driver có provenance sau chẩn đoán thật.

## Ràng buộc trước production RAUC integration

R2 [checkpoint](ota-uboot-env-tools-checkpoint.md) đã đạt: source604
SHA1a914df4077aa4eb0cec8127ea97e8e13e0f91d8d01b09ca05682de1c2275311,12 Python cases,
reuse9 C++ units/probe/firmware đúng hash, QEMU35,006s một marker write và persistence
qua B→A→A. R1 packaging fail trước VM và regression red giữ riêng. Không Mark/grant/
actual install; tiếp tục các ràng buộc dưới trước production integration.

Source RAUC1.15.2 src/bootloaders/uboot.c dùng các lần fw_setenv riêng; mark bad có
thể xóa bootname khỏi BOOT_ORDER trước khi đổi LEFT, không atomic nhiều key. Nó
không nhận job/op/deadline sbk-edge. Source U-Boot fw_env có MEMERASE/flush và default
environment khi CRC hỏng; native CRC proof phải chặn trước writer, không tin output
default. Spike primitives không chứng minh privileged effect grant/receipt.

U3D2B parser hiện yêu cầu full configured order, hợp fixture boot-only; trước khi
adopt RAUC mark-bad phải mở rõ semantics order subset/disabled slot, giữ full
configured counter catalog và canonical-slot↔bootname mapping có version. Không
renumber slot cũ hoặc bỏ validation để nhận partial state. Gate production cần
one owner/batch atomic update, original lease kiểm sát effect, journal/readback/
lost ACK/quiescence và redundant/power-cut environment. Ngoại lệ CRC/default hoặc
call-before-timeout không thay được các gate này. Catalog install=false giữ nguyên.

Không commit/push, board/tunnel hoặc host block IO. Technical/checkpoint/session
phân biệt marker write/boot state và real signed install/health/rollback/data pair.
