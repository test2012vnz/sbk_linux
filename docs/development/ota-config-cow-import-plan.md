# RL09 — batch physical reservation và import kho cấu hình

Thực hiện trong ủy quyền tự lập/tự duyệt/triển khai đang active. Model CP0 đã
đạt [13/13](config-branch-codec.md); batch physical storage đã đạt native CP1
[182/182](config-branch-import.md). Phần dưới lưu scope/trình tự triển khai;
Manager/registry/selection/reset/reader rollout vẫn mở. Không thay mục tiêu
thành chỉ copy file hoặc chỉ thêm metadata receipt.

## Mục tiêu và phạm vi

Manager giữ source store/owner lease suốt prepare và tạo physical destination
store có mọi active binding, store/epoch/generation mới, revision1. Parent giữ
nguyên control/binding/history/operation/reset bytes. Chuẩn bị xong vẫn chưa
cho updater activate: registry/selection/actual reader/reset barrier là gate
tích hợp tiếp theo, không được bypass bởi một kết quả import thành công.

Component dự kiến sửa cùng một đợt:

- `platform/include/sbk_edge/platform/durable_files.hpp`, Linux durable adapter
  header/source và fixture syscall: reservation group trên file đích thực cùng
  owner/root lease, append bounded, finish/fsync/checked close, kiểm inode/name.
- `libs/storage/.../file_config_store.hpp`, `file_config_store.cpp`, branch
  header/source: owner-only prepare/import, reuse codec generation/binding/
  control hiện có; không có private writer trong updater. Nếu cần tách helper,
  đặt private storage implementation, không phát hành thêm codec cạnh tranh.
- `tests/unit/platform`, `tests/unit/storage`, fault durable support và CMake
  target hiện hữu/liên quan. Technical component/contract và SESSION cùng đợt.

## API và trình tự triển khai

1. Bổ sung bounded allocation descriptor cho tập file root-relative do storage
   tạo từ manifest đã xác minh. Reservation group được adapter trả về chỉ khi
   đã tạo inode và allocate extent của **chính từng file sẽ nhận bytes**. Group
   giữ root/lock/FD identity; không dùng free-space query hoặc file filler làm
   reservation. Adapter không hỗ trợ phải trả unsupported, không fallback.
   Giới hạn số file/directory/byte phải suy từ store limits và catalog bounded,
   kiểm overflow trước I/O. Allocate toàn tập rồi kiểm recovery floor còn lại.
2. Source prepare chạy trong một synchronous owner operation/worker, dưới
   maintenance và expected full ConfigVersion. Internal capture dùng cùng root
   đang mở và `inspect_inventory`; deadline/cancel do operation giới hạn,
   **không nới `config_inventory_max_window` public500ms**. Không publish một
   inventory dài hạn giả làm source lease; lease không serialize cho caller.
3. Kiểm exact inventory SHA, store format/reset anchor, đầy đủ binding thực và
   từng source revision/generation/hardware/content với plan. Pending reset,
   unresolved intent/staging hoặc source mismatch chặn mọi destination write.
   Source/target root phải khác identity; không chỉ so store ID hoặc pathname.
4. Dựng destination bytes dùng codec storage hiện có: source file body vẫn là
   canonical JSON đã validate; new generation/store/epoch và lineage tại outer
   branch contract. Generation manifest/request identity được mint cho import,
   không copy operation/control ledger source. Binding confirmed null, pins
   rỗng. Operations ledger destination rỗng. Không đổi active binding source
   để đọc các binding khác hoặc load toàn bộ retained store vào RAM.
5. Create private unselected staging directories rồi reserve đúng file-size và
   metadata cần publish; metadata/generation filenames xác định trước copy.
   Data copy/write dùng chunk tối đa64KiB; validation có thể dùng tối đa1MiB
   document theo contract hiện hành. Kiểm stop/deadline/admission giữa chunks,
   complete write/file sync/checked close trước directory sync. Lưu danh sách
   reservation/inode để không truncate hoặc unlink file có sẵn/đã bị thay thế.
6. Readback destination bằng parser thực, verify mọi binding/generation/hash,
   source version/inventory không đổi và fsync closure. Kết quả import pin actual
   destination inventory cùng plan hash; không báo saved/applied ở source,
   không cấp updater install/activation hoặc mark_confirmed.
7. Failure trước publish để source nguyên vẹn và destination không selectable.
   Giữ lỗi/uncertain state đúng ranh giới; cleanup chỉ đụng inode đã tạo dưới
   staging riêng. Destruction/timeout không tự xóa source hoặc xóa evidence.
   Crash recovery trước có outer registry chỉ được discard/reprepare destination
   chưa selected; không gọi orphan staging là migration resume thành công.

## Tương thích và reset

Default implementation của adapter mới trả unsupported để không thay hành vi
cũ hoặc giả reservation ở mock. ConfigVersion/legacy store formats giữ nguyên.
Reservation API không phải on-disk reader contract hoặc IPC cấp quyền.

Source format3 chỉ được thực hiện khi global reset barrier/parent-anchor của
registry đã được nối và kiểm actual retained readers; trước đó phải trả
unsupported/maintenance, **không tạo store2 rồi hạ reset semantics**. Model
chấp nhận anchor đúng shape không thay gate này. Source format1/2 cũng chưa
được select/import result cho boot khi registry/reader floor chưa có.

## Checkpoint của cả batch

Rà source trong implementation thấy store mặc định chỉ giữ8 generation toàn
root: fork8 binding thành8 active generation sẽ không còn chỗ commit đầu tiên.
Bổ sung trong batch: hard bound backend/inventory16 nhưng giữ default8 của
legacy store; destination COW phải opt-in16 khi cần và còn ít nhất một generation
slot trống trước khi prepare thành công. Không nhận branch at-capacity là kho
đích dùng được. Quota128MiB và floor16MiB giữ nguyên. Actual branch reader/
composition sau này phải pin cả capacity16, không chỉ format number; reader cũ
và IPC catalog cũ chưa có capacity đó không được nhận branch mới. Đây chưa là
rollout thay giới hạn của store đang chạy. Thêm regression8binding rồi commit
thật tại destination, default8/full-capacity reject và hard-bound17 reject.

Viết source/adapter/import/regression/docs thành luồng trước build. CP1 chạy
incremental nhóm platform+storage và test trực tiếp: actual extent allocation,
short I/O/EINTR/ENOSPC/inode, name replacement/hardlink/alias-root, cancellation,
8 binding nhiều document, exact source bytes/history unchanged, destination
identity mới/ledger trống/unconfirmed, stale CAS tại store mới và crash/fault
trước-sau reserve/write/sync/readback. Không chạy full matrix/ARM cho mỗi API
con. Cần scope sanitizer khi có memory/lifetime defect thực, ghi rõ lý do.

Sau đó mới nối Manager worker/registry/updater actual selection/reset barrier
và reader rollout theo contract; CP2 kiểm process fault và QEMU ARM64 256MiB,
hai Ethernet WAN/LAN. Không dùng import-only pass đóng RL09, không test tunnel,
không ghi block device host hoặc nạp board thật.
