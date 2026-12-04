# Host harness độc lập cho cohort QEMU dài

Đã triển khai helper/executor theo [scope](qemu-frozen-harness-plan.md), đạt
checkpoint Python; chưa native/QEMU result của executor mới. Không đổi code
guest, app/helper ARM64, native reader/health/deadline hoặc default runner.

## Snapshot và seal

`ota_frozen_harness.snapshot(output, repository, files)` nhận exact resolved
roots và các source regular không alias. Giới hạn2048file,6MiB/file,32MiB
expanded,16MiB ZIP,640KiB manifest. Manifest có SHA256 + relative ASCII path,
tên tối đa240ký tự; chặn absolute/dot/backslash/drive/reserved/duplicate và
file-directory collision. ZIP chỉ regular/no-encryption/store-or-deflate,
kiểm exact member set, size/CRC/hash, không dùng extractall.

Archive/manifest không overwrite. `source-tree` được reserve bằng mkdir
exclusive, file write/fsync rồi fsync directories, ready marker publish cuối.
Partial tree không có ready marker không được chạy; lỗi trong hàm chỉ cleanup
tree do chính call tạo và đúng inode/parent, với rmtree chống symlink. Manifest/
ZIP đã tạo có thể còn khi lỗi; inspect rồi tạo fresh output, không reuse tree.
Existing tree hoặc symlink không bị thay. Đây là host test snapshot, không OTA
data store, boot authorization hoặc cơ chế chống kẻ có quyền root trên host.

`.ready.json` format `sbk.edge.qemu.frozen-harness` v1 pin manifest, archive
và exact inputs.json. Verify chặn duplicate/type sai, source thiếu/thừa/tamper,
symlink/hardlink và input/ZIP bị đổi. Source file được read-only, tree private;
manifest verification là guard byte-integrity. Không dùng permission bit để
khẳng định root không thể thay dữ liệu.

## Prepared executor

`run-ota-prepared-fallback.py --output /var/tmp/sbk-edge-...` phải được gọi từ
chính output/source-tree bằng Python isolated/-B. Nó verify tree trước import
host driver và trước mỗi boot; local imports chỉ từ frozen tool directory,
không đưa original worktree vào sys.path. Source-tree cần chứa đầy đủ host
module/lazy import closure. Interpreter/version ghi trong execution record.

Chỉ hỗ trợ fresh prepared post-confirm cohort: đúng5disk role/order, file
regular/no alias/link/option separator trong output và fixed size của fixture,
NOR64MiB private; không nhận block device host. Mọi initial disk phải đúng hash.
QEMU nằm trong private host runtime; firmware hash đúng prepared metadata.
Giữ SHA QEMU/firmware và kiểm lại mỗi boot. Shared libraries trong private host
runtime vẫn phải được bảo toàn trong lúc chạy, không dùng thư mục này làm cache
build cho công việc khác.

Environment chỉ tái tạo LD_LIBRARY_PATH từ hai thư mục host/usr/lib và host/lib
x86_64 đã dùng trong prepare; full inherited environment không ghi vào artifact.
Prepared metadata thiếu môi trường không làm fallback sang library máy khác.
Run marker tạo exclusive trước boot; report/boot cũ hoặc marker có sẵn chặn
retry/resume cohort. Existing exercise/finish_sequence vẫn kiểm11boot,
RAM256MiB/hai WAN-LAN NIC, actual images/journal/NOR/proof/receipt/good.

Code viết tiếp trong worktree không được gắn nhãn là đã test bởi cohort frozen.
Giữ nguyên actual images/runtime/dependency/firmware mà cohort còn dùng.
Default generation/preconfirm path giữ cách chạy cũ; helper này chỉ opt-in.
Không board/HIL, tunnel, compact VHDX hoặc build app mới trong scope.

## CP1 đã đạt

WSL Ubuntu24.04:8unit isolation/manifest/ZIP/seal/no-replace/tamper và private
disk topology đạt. Generation35/legacy17/preconfirm9 giữ; default gateway
startup process đạt. CTest **5/5group**,15,69s; reconfigure chỉ target help,
không compile C++ hoặc ARM/app. Evidence `build/evidence/qemu-frozen-harness/cp1/`.
Unit in VALUE42 từ snapshot sau khi worktree/PYTHONPATH đổi chỉ chứng minh
source isolation, không native guest pass.

CP2 [R9](ota-post-confirm-fallback-r9-qemu-checkpoint.md) đã đạt11boot/3install/
7native proof, exit0. Collector kiểm391frozen source và actual artifact thay
vì live worktree có model COW mới; freeze455artifact/13diskhash. Guest pass
thuộc đúng Owner/package đã seal, không thuộc code viết thêm sau seal.
