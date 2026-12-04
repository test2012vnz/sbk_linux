# Reservation thật cho record tương lai của Root

Theo bước A của [Root job plan](ota-root-job-reservation-plan.md). CP1 ngày04/12/2026
đạt48/48 native,48/48 ASan/UBSan và48/48 UID65534. Đây là primitive về disk capacity, chưa
là whole-job owner, install lease hoặc quyền activation. Root B/C còn mở.

## Ownership và định dạng trong bộ nhớ

DurableFiles::reserve_records nhận FileAllocation có capacity, tối đa128 file,
mỗi file1..64KiB (tổng tối đa8MiB). Native Linux tạo exclusive file mode0600,
fallocate extent thật, kiểm recovery floor, fsync owner lock và từng file, sync
mọi thư mục chứa trong root từ dưới lên rồi kiểm floor/admission lại. Root và
ancestors bên ngoài root phải được provision/durable từ trước theo contract
opener; không tạo hoặc format thiết bị. Unsupported filesystem/capability fail
closed, không dùng space() hoặc ballast làm reservation.

ReservedRecords giữ duplicate root/owner flock cùng descriptor từng file. Một
serial caller, không thread/mutex mới, không callback dưới state lock. Inventory
immutable giữ actual root/lock/parent/file device+inode, path và capacity ban đầu.
Chỉ dùng inventory sau result.ok; lỗi vẫn có thể trả handle giữ partial files,
không cấp write permission. Destructor chỉ đóng; không unlink/truncate cleanup.

Inventory là DTO về resource, không authority. Root job owner sau này phải bind
nó vào actual installed job/generation/reset/reader set và persist consumption.
Không suy zero-filled file thành no-grant; journal dispatch protocol2 có witness
riêng. Không export DTO hoặc caller boolean để mint ConfigBranchActivationLease.
Device/inode IDs không là anti-reuse token sau unlink/GC/reset. Root job ledger
phải giữ namespace có reference, không tái dùng tên job/record và kiểm reset/
consumption trước resume; quota số job/retained resource thuộc bước B, không
suy giới hạn128 record/group thành global job quota đã triển khai.

## Ghi và phục hồi

write_record nhận một payload nonempty không quá capacity/64KiB, ghi trên chính
inode đã cấp phát, truncate xuống chiều dài thực, fsync, checked close và sync
parent. Không publish/rename, không ghi đè main record. Invalid size/path trước
mutation cho phép sửa input; I/O/cancel/inode change latch failure toàn group.
Mỗi record success chỉ được dùng một lần trong lifetime handle. Inventory vẫn
giữ capacity gốc; Root owner phải đánh dấu consumption riêng trước tái sử dụng.

resume_unused_records không tạo file/lock. Chỉ exact root/lock/parent/file ID,
mode0600/nlink1/size bằng capacity và toàn bytes bằng0 mới được mở lại. Zero
scan streaming64KiB, deadline/cancel và EINTR bounded; không load whole job.
Nó re-establish allocation/file+directory sync/floor nhưng không ghi payload
hoặc truncate trong resume. Partial/nonzero/sealed payload phải đi explicit
owner reconciliation; không auto overwrite hay loại bỏ nó để tạo record mới.
Zero bytes là guard against overwriting bytes, không chứng minh chưa attempt.

FileWork kiểm xuyên allocate/scan/sync/write/truncate; I/O retries tối đa32
interrupt liên tiếp như adapter cũ. Error có thể đã ghi prefix/truncate/sync
hoặc close, phải giữ evidence. ext4/process-death test không là power-cut/HIL.

## Tương thích và checkpoint

Strict path bổ sung cùng [fixed-slot store](root-job-record-store.md):
verify_unused_records đọc exact root/lock/parent/file/zero/size và Linux FIEMAP
coverage, không sync/allocate/truncate/write; open_unused_records giữ handle
và sync existing resources nhưng không repair allocation. Unknown/shared/
delalloc/encoded mappings hoặc hole bị từ chối, không chỉ đếm st_blocks vì
extra extents ngoài EOF có thể che hole trong requested range. Bounded128map
entries/32EINTR retries, không FIEMAP_FLAG_SYNC; unsupported FS fail closed.
LinuxFileIo::verify_allocation là seam cho check failure, không là effect proof.
Old resume_unused_records vẫn re-establish allocation và giữ behavior đã có.
Native3/ASan2 tại root-job-records/ kiểm54platform +31consumer, cùng85UID;
source mới không dùng48case lịch sử bên dưới thay checkpoint hiện tại.

ReservedFiles exact-size/confirm_existing_files giữ behavior cũ; confirmation
không nhận quyền append. Methods mới của DurableFiles mặc định unsupported,
append ở cuối interface; C++ release cần rebuild cùng codebase, không cam kết
plugin binary ABI. Không đổi schema/wire/config; adapters/wrappers chưa nâng
capability không tự fallback. LinuxFileIo có truncate seam để fault injection.

CP1 incremental sbk-edge-durable-files-tests gồm32 legacy +16 record tests; cùng
48 cases kiểm ASan/UBSan và UID65534, không cộng thành144 distinct. Kiểm inode/extents/sync ancestors,
seal size khác capacity, strict reopen/process death, wrong identities/aliases/
payload/missing/limits, short I/O/EINTR/truncate/sync/close/cancel. Regression
revoke sau truncate chứng minh không đi tiếp file fsync; revoke trong reserve
sync không chạm payload. Process death sau durable capacity mở lại exact inode,
không là boot/power-cut.

Final native build9,826s/test0,319s; ASan build13,983s/test0,384s; UID65534
test0,243s, skipped0. Source9 SHA không đổi; cache/ELF/XML/log/commands/nonroot
lưu tại `build/evidence/root-record-reservations/attempt3/` và`asan2/`. Các lần
44/45cases giữ evidence riêng trước guard cuối, không dùng làm test source mới.
Actual sanitizer ELF NEEDED libasan.so.8/libubsan.so.1 và hai compile commands
có -fsanitize=address,undefined; instrumentation.json đối chiếu artifact SHA.
Native ELF f98db7625a65796971a09d11ff0297f5b1cd2cfe1c9c5e0bd1a9e23c920a80f0;
ASan ELF 0b7364a7ca200380faa98923318a3e22bef5b0aeeb27eb00658627dbd0e02dfd.
Native cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a,
ASan cache9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9.

Disk floor3,75GiB/growth64MiB từng run không dừng; C cuối native4.296.077.312B,
ASan4.288.278.528B. Không thêm binary/service lớn hoặc full matrix/TSan (không
thêm concurrency). Chưa Root job ledger/publisher consumption/privileged COW
foreground, ARM/QEMU/board/newCI/Git. Giữ RAM256MiB/haiWAN-LAN và image gate6GiB;
tunnel sau. RL09/P0 chưa chốt.

[B1 metadata jobs](root-metadata-jobs.md) sau đó nối consumption thật vào Root
publisher và thêm read-only verify_reserved_record cho original inode ở stage/
main. Evidence51 platform +33 publisher riêng, không suy checkpoint48 cũ đã
kiểm parser/ledger mới. Global native journal/whole-job owner vẫn bước B2.
