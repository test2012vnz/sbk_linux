# Root slot readers và health-journal gate

Triển khai theo [C3C2A plan](ota-root-slot-reader-plan.md). Contract nền
[C3C1](ota-root-reader-gate.md) và [checkpoint C3C2A](ota-root-slot-readers-checkpoint.md)
đã đạt native39+ASan39,4 CTest groups và actual QEMU256MiB/two NIC A→B→fallbackA→coldA,
tám reader gate cùng raw audit. Gate này thuộc native NOR QEMU LAB health owner, chưa chặn install hoặc
activation writers và không thay candidate signed-bundle preflight C3C2B.

## Source thực và lifetime

Sau protected installed receipt2 và full raw A/B image SHA proof, NativeSource
mở hai ext4 slot qua fsopen/fsconfig(ro+noload)/fsmount. Mount detached, readonly/
nodev/nosuid/noexec; không attach vào namespace hoặc remount root hiện hành. Đóng
RAII descriptors giải phóng view; không fork/execute firmware để đọc capability.
File Root/helper được giữ bởi các fd, không pointer mutable qua service.

Linux API tham chiếu [fsmount](https://man7.org/linux/man-pages/man2/fsmount.2.html)
và [fsconfig](https://man7.org/linux/man-pages/man2/fsconfig.2.html). Ext4 có thể
replay journal dù readonly nếu thiếu noload; thiết lập cả hai trước create, theo
[kernel docs](https://docs.kernel.org/admin-guide/ext4.html). QEMU kernel6.8 là
baseline; syscall thiếu/error phải chặn, không fallback sang writable mount.

Metadata riêng /etc/sbk-root-reader.json version1 được đo từ staged helper trước
tạo image/ký. Không đổi four-application slot manifest1. openat2 relative anchor
chặn escape/symlink/magic link/mount crossing. Metadata/helper regular, single
link, Root UID/GID0, không group/world write hoặc set-id, metadata không executable,
helper executable≤32MiB. So actual size/SHA, raw note SHA, decoded declaration và
ARM64 machine. Running Root /proc/self/exe phải có cùng file identity với helper
trong actual current slot; readonly view vẫn đọc file có noexec mount.

C++ ELF ReadAt frontend dùng chung parser với byte-span, chỉ alloc bounded header/
note buffers, không load cả ELF. Whole-file hash stream64KiB. FileView giữ root/
metadata/helper fds và inode/mode/UID/GID/link/size/mtime/ctime; check mở lại fixed
paths và đối chiếu stamps. FileView giữ SHA-256 của metadata lúc đọc ban đầu.
Mỗi lần check đọc lại metadata từ descriptor của đường dẫn đã xác minh, tối đa
8 KiB, rồi đối chiếu SHA-256 và stat sau khi đọc. Thay đổi nội dung cùng kích
thước vẫn bị chặn khi mtime và ctime giữ nguyên trong cùng một nhịp của kernel.
Metadata tiếp tục dùng version 1. RO filesystem, owner lease và full image proof là các
phần của authority; FileView riêng trong unit fixture không cấp quyền Root/OTA.

Với COW activation, Root áp dụng thêm kiểm tra Manager trên hai slot đã đối
chiếu raw image digest của install record. Mở `bin/sbk-edge-manager-config-lab`
từ mỗi root detached, kiểm owner/mode/inode, ARM64 và exact note reader của
branch registry 1–2, selection 1 và install context 1. Giữ descriptor và kiểm
lại trước NOR grant. COW inspection sau reboot kiểm cả hai slot trước ghi
record recovery. COW cũng kiểm Manager reader trước khi bỏ activation draft
dở. Các chế độ legacy tiếp tục dùng các note Root hiện hành.

## Inventory và boundary ghi

Root inventory capture giữ cùng exclusive owner.lock và protected directory0700,
file0600 UID/GID0, single link; tối đa256 entries,128-byte filename,4KiB/file.
Snapshot bytes được decode và trả immutable value/facts exact sáu format IDs;
empty/unknown/malformed committed record không là absence. Existing record,
admission và signed-install codecs vẫn kiểm binding; GC schema/version được
nhận diện, GC owner kiểm transaction/pair/unlink semantics riêng trước apply.

GC staging không decode được là unknown và bị chặn, chưa có origin recovery qua
powercut. Partial outcome staging chỉ có thể nhận sau same-boot intent4, exact
native full-image/admission digest và unchanged raw preimage được Owner xác thực.
Không suy format chỉ từ filename; complete staging schema lạ bị chặn. No-effect
Journal vẫn kiểm toàn bộ scope trước unlink/reconstruction, không regrant.

Three roles là installed candidate B, current slot và opposite slot, được lấy từ
hai actual files; duplicate image role không có nghĩa bỏ required role. Actual
inventory và mọi prospective writer ranges đều phải đọc được. Root kiểm trước
outcome recovery/GC/pending/admission, trước tạo confirm intent, rồi kiểm lại trong
original grant callback sau fsync. Giữ original deadline; lỗi chặn/reject/pending
theo boundary hiện hữu, không tự gia hạn hoặc báo effect thành công.

Một public bounded uboot_root_reader_gate event bind boot/current slot, hai image/
helper/note digests và inventory digest trước versioned journal mutation. Không
log raw private health/context hoặc secret. owner.lock bootstrap không được nhận
là persisted format migration; không ghi thêm record để tự chứng nhận compatible.

## Kiểm thử và phần còn mở

Grouped native FileView/inventory/stream parser tests, Root host-contract và ARM
build/strip trước actual same-reader no-effect/fallback/cold QEMU256MiB/two NIC.
Unknown GC stage, corrupt/incomplete data, changed fd/path, permissions/symlink,
missing metadata và unsupported format cần fail closed. Mock/unit không mount
host block device; actual mount factory kiểm LAB marker/QEMU trước device open.

Legacy missing metadata/note không auto-backfill. C3C2B actual signed candidate
gate trước inactive write và install/activation writers vẫn bắt buộc; C3C3 cần
actual legacy/unsupported-reader denial và reciprocal-update/data rollback.
Cross-boot unresolved sector, GC partial origin/powercut/redundant NOR và production
policies vẫn mở; không nhận health gate sau install là install admission.
