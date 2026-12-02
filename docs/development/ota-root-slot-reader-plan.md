# C3C2A — actual readonly slot reader và Root journal gate

Ngày02/12/2026, tiếp tục scope tự triển khai đã duyệt và
[C3C](ota-root-reader-gate-plan.md). C3C1 contract đã đạt, chưa cấp admission.
Kế hoạch này ghi trước source. Không commit/push hoặc thao tác board thật.

## Mục tiêu và phạm vi

Root health owner phải đọc metadata và ELF note từ actual A/B ext4 slots đã được
full-image hash đối chiếu protected installed receipt. File metadata/helper phải
cùng readonly filesystem, Root-owned, single link, không group/world write; mở
relative với openat2 chống symlink/escape/mount crossing. Bind note/file SHA với
metadata và running Root /proc/self/exe identity. Không dùng caller support flag
hoặc execute candidate. Packaging ghi metadata từ actual staged helper trước khi
tạo image/ký bundle, không đổi existing four-app image manifest1.

Adapter dùng Linux fsopen/fsconfig/fsmount detached mount, ro+noload trước create,
readonly/nodev/nosuid/noexec, giữ mount/root/file descriptors bằng RAII. Không
attach mount hoặc đổi namespace của Supervisor/Runtime/Main. Device A/B là hai
LAB devices đã kiểm full image trước đó; không chạy adapter/block operations trên
host. Kernel QEMU6.8 là baseline đang thử, thiếu syscall fail closed.

C++ ELF parser thêm bounded ReadAt frontend dùng chung logic với byte parser;
không đọc toàn helper vào RAM. Hash stream64KiB, note tổng64KiB, helper≤32MiB.
Root pair giữ fd/stamp/file metadata và recapture inventory dưới cùng owner lease.
Gate ba roles dùng actual installed candidate B, current slot và opposite slot;
các roles có thể cùng image nhưng không bỏ role hoặc default unknown.

Gate trước outcome recovery/GC/admission/pending reconciliation, trước tạo confirm
intent và trong original grant callback sau durable intent. Lock bootstrap không
là versioned data; không ghi thêm journal record để tự nhận reader tương thích.
Inventory phải là exact six-format set, bounded/protected files, không coi parse
failure là absence. Complete records dùng existing decoders; GC partial unknown
fail closed. Partial outcome staging chỉ được nhận nếu original intent4 có same
boot/native-image/admission context được Owner recovery_scope xác thực readonly;
không suy format từ filename đơn độc. Existing no-effect same-boot recovery phải
được giữ, không regrant hoặc fake confirmation để làm test đạt.

## Thay đổi dự kiến và thứ tự

1. tests/lab/rauc_journal_readers.hpp streaming frontend; rauc_reader_source.hpp
   file/metadata/readonly mount/immutable pair; rauc_reader_inventory.hpp bounded
   lease inventory. Unit fixtures không có quyền mount/device.
2. rauc_health_native.hpp/rauc_health_owner_lab.cpp capture/bind và gọi gate đúng
   các boundary; packaging runner và ota_root_readers.py tạo measured metadata.
   Event riêng ghi binding/gate trước mutation, không log secret/raw health data.
3. Focused unit/file/process và native incremental; ASan subset parser/inventory,
   ARM owner build/strip/package; actual no-effect/fallback/cold QEMU256MiB/two NIC
   với same-reader images, strict host event verifier và independent raw audit.
   Reuse evidence component không đổi, không full matrix mỗi chỉnh sửa.

Technical/SESSION/checkpoint đi cùng source. Không đổi wire/records4/outcome1/GC1–2
hoặc migrate shared data trong nhóm này. Metadata riêng version1 là required cho
Root path mới; legacy thiếu metadata/note bị từ chối, không tự backfill hoặc sửa
fallback slot. Giữ legacy executable trong evidence cho negative rollout proof.

## Phần tiếp theo vẫn bắt buộc

C3C2B còn phải lấy candidate từ actual signed artifact và gate trước inactive write,
gồm install/activation writers; gate health sau install không thay install preflight.
C3C3 gồm actual legacy/unsupported-reader denial, reciprocal-update/data rollback.
GC partial origin qua powercut, cross-boot unresolved sector, redundant NOR và
production service/storage-pressure policy còn mở. Không coi native mocks hoặc
readonly file measurement là actual QEMU/hardware proof.

API đối chiếu [fsmount](https://man7.org/linux/man-pages/man2/fsmount.2.html),
[fsconfig](https://man7.org/linux/man-pages/man2/fsconfig.2.html) và
[ext4 mount options](https://docs.kernel.org/admin-guide/ext4.html).
