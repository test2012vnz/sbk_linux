# Physical reservation và import COW cấu hình

Đợt source này theo [batch plan](ota-config-cow-import-plan.md). Native CP1 đạt
**182/182** với phần reuse được ghi cuối tài liệu. Sau đó native
[Manager prepare/registry](config-branch-manager.md) đã nối và đạt CP1 riêng;
IPC/selection/reset qua mọi retained branch và actual reader rollout chưa nối.

## Owner và API

`FileConfigStore::prepare_branch(destination, plan, ChangeContext, FileOperation)`
chỉ dành cho trusted serial owner đang giữ maintenance và cả hai root/lock.
Internal capture dùng `inspect_inventory` và same open source, không đổi selected
binding của nguồn. Window operation bị clamp tối đa2phút; public inventory vẫn
500ms. Deadline/stop/admission được kiểm giữa scan/file/chunk/sync, callback chỉ
kiểm in-memory. Không mở source root lần hai hoặc giữ mutable pointer vào owner
khác. Syscall đang chạy không phải asynchronous cancellable I/O.

Kiểm full expected version, exact source inventory/store-format, tập binding
đầy đủ, per-generation hardware/content/revision và source/destination inode
identity trước ghi. Chỉ migration đăng ký `single-root-to-branches-v1` của
`manager.config` được chạy. Source pending reset chặn; store3/completed reset
trả unsupported tới khi có outer reset barrier, không downgrade thành store2.
Destination phải fresh (chỉ owner.lock), chưa initialized. Existing root hoặc
alias source bị từ chối; không nhận root path từ config/RPC qua API này.

## Reservation và dữ liệu

`DurableFiles::reserve_new_files` mặc định unsupported. Linux tạo exclusive file
đích mode0600 trên private directories, dùng `fallocate` để allocate extent thật
trước payload. Không có filler hoặc sparse truncate fallback. Có trần128file/
128MiB, kiểm path/duplicate/overflow, rồi kiểm recovery byte-floor **sau** allocate.
Directory inode/name được tạo trước reservation; ENOSPC tại create/allocate đều
không trả thành công. Group giữ duplicate root/owner-lock description và các FD,
phát hiện đổi root/lock/parent/name/inode, hardlink/mode/size sai trước/sau ghi.

Append giới hạn64KiB và đúng size đã reserve; short I/O/EINTR có budget, fsync và
checked close trước finish. Caller sync từng directory và root trước readback.
Sai/lỗi/cancel làm group không tiếp tục append. Destructor chỉ close, giữ staging
chưa selected để recovery; explicit discard kiểm lại inode/parent trước unlink,
không đụng file thay thế. Lỗi có thể trả partial group để cleanup có ownership.

Import giữ nguyên canonical JSON bytes/hardware/schema/business identity. Target
store/epoch/generation mới, revision1 cho mọi binding, metadata format2/audited
context của operation mới. Reuse codec control/binding/generation của backend;
new request digest pin branch-plan hash/binding/context. Không carry source
operation/control ledger; journal destination rỗng, confirmed null và pins rỗng.
Parent control/history/confirmed/pins/reset/ledger không sửa. Đây là layout
single-root→branch migration; outer registry/boot selection vẫn phải triển khai.

Document được đọc/parse/kiểm canonical và hash lần lượt tối đa1MiB, ghi chunk64KiB;
không giữ toàn bộ retained store để copy. Inventory/readback hiện dùng tối đa
một generation payload8MiB mỗi lần cộng current snapshot đã có; metadata bounded
theo catalog/binding/store limits. Chưa có số đo peak RAM hoặc guest cho code mới.

## Capacity và tương thích

Default legacy retention vẫn8; hard bound backend/projection16 cho explicit
destination limits. Import phải còn ít nhất một generation slot sau mọi active
binding; từ chối8unique active trên target default8 để tránh prepared read-only
dead end. Target opt-in16 cho8binding có thể commit generation9; quota128MiB,
document1MiB/generation8MiB và recovery floor16MiB không đổi. Không tự tăng
limits store hiện hành. Global capacity là tổng generation, không phải mỗi port.

Old reader/IPC catalog còn cap8 phải fail closed với inventory lớn hơn; source
IPC không được âm thầm nhận thêm. Khi nối branch registry/composition phải pin
actual reader capacity16/limits cùng branch format trước writer/selection. Không
coi metadata version2 có nghĩa reader cũ hỗ trợ mọi capacity mới. Scope này chưa
đổi wire hoặc cấp activation/compatibility gate.

## Readback và lỗi

Sau sync, đọc đối chiếu exact bytes của mọi metadata đã tạo rồi `load_snapshot`
và `inspect_inventory` với operation deadline/stop. Không gọi `open()` hoặc
reconcile journal trong readback. Parser kiểm mọi binding/generation/hash/empty
ledger/unconfirmed state. Source được scan lại dưới cùng owner lease;
expected version, raw inventory fingerprint và hai root identity phải còn khớp.
Result `saved` chỉ là **private physical destination prepared**: có actual owned
inventory, plan SHA, root identities và tổng bytes reserved. Không phải source
saved/applied, durable prepared receipt, install/boot authority hoặc source lease
còn hiệu lực sau return. Result inventory có operation window, không được export
như public500ms observation; public owner query phải capture mới.
Device/inode IDs chỉ pin root trong operation; không coi số device Linux là
identity ổn định qua reboot. Registry/startup phải xác minh lại qua composition,
branch ID và actual bytes/filesystem identity thích hợp.

Lỗi sau destination mutation đặt target recovery_required, bỏ current/retention
để không trả ready; source chỉ bị latch recovery_required nếu chính scan/read
nguồn phát hiện lỗi. Bytes destination có thể đã durable nhưng result vẫn thiếu
proof: không selectable nếu chưa có registry/receipt/selection. Chưa resume
partial root, GC orphan hay factory reset xuyên branch trong batch này.

## Checkpoint

Incremental nhóm `sbk-edge-durable-files-tests`, `sbk-edge-file-store-tests`,
`sbk-edge-config-branch-tests` trên Debug rồi chạy trực tiếp binary GTest, giữ source
hash/cache/log. Kiểm extents thực; inode/allocate ENOSPC seam; short I/O/EINTR,
replacement/hardlink/lease/floor; actual8binding/chunk/next commit/reopen; parent
bytes/history unchanged, stale CAS, reset/cancel/tamper và fault trước/sau các
ranh giới. Không gọi syscall seam là physical power-cut hoặc QEMU coverage.
Không rebuild full matrix/ARM cho mỗi API; QEMU256MiB/hai NIC dành CP2 khi nối
registry/worker/selection/actual reader. R9 trước đó chỉ chứng minh artifact cũ.

## Kết quả CP1 ngày03/12/2026

Incremental Debug một nhóm3target đạt lần đầu,58,132s. Platform **23/23**,
storage/reset/inventory/import ban đầu142/142 và model13/13 đạt. Sau rà coverage,
thêm hai ca distinct source generation giữa bindings và legacy format1→new
audited store2; chỉ incremental file-store14,969s và storage **144/144** đạt
12,983s. Dùng lại platform23/model13 có source/dependency liên quan không đổi.
Mốc đó **180/180**, gồm11 import case,10 reservation case và regression hiện có.

Đã kiểm actual inode/extent, allocate/inode ENOSPC syscall seam, unsupported,
short I/O/EINTR/fsync/close, floor, existing file/parent replacement/hardlink,
root lease lifetime, cancel/partial evidence; fault trước/sau mkdir/reserve/
append/finish/sync/read, source tamper, pending/completed reset reject. Import8
binding với document vượt64KiB đạt, max chunk64KiB, source bytes/history giữ,
target opt-in16 commit generation9; target default8 từ chối trước mutation.
Distinct bindings lấy đúng generation1/2, source selected binding không đổi;
stale CAS bị reject trên kho mới và target commit/reopen revision2 đạt.

Rà boundary sau đó thấy `open()` readback có recovery và thiếu operation cancel.
Đã thay bằng parser chỉ đọc có deadline; thêm ca stop ngay sau file đầu, không
đọc tiếp hoặc reconcile. Metadata readback còn phải đúng bytes đã dựng: chỉ
parse-valid/content đúng không đủ khi operation ID và manifest/binding hash bị
đổi nhất quán. Regression sửa operation ID rồi cập nhật manifest hash ở binding
vẫn bị từ chối trước prepared, source giữ nguyên.

Storage full **145/145** đạt sau cooperative readback; build12,283s/test11,576s.
Sau bổ sung exact metadata, chỉ build target13,514s và **13/13 import** đạt3,100s;
reuse133 legacy storage có function/fixture không đổi, platform23/model13.
Kết quả cuối **182/182** theo phạm vi reuse này, không nhận là full suite mới.
Logs/XML/source SHA/cache ở `build/evidence/config-branch/import-cp1/`:
`checkpoint.json` nhóm đầu, `followup.json` hai coverage case,
`readback.json` storage145, `metadata.json` final source và13 import + reuse.
Không có compile/test failure trong batch này. Không full matrix, ASan/TSan/ARM
hoặc guest mới: code này chưa được nối Manager/OTA/boot, không nhận R9 cũ là
QEMU pass cho reservation/import mới. Durable prepared receipt/registry/reset
barrier/selection/actual reader rollout/GC còn mở. Chưa commit/push/CI mới.
