# Contract COW cho cấu hình file — quyết định trước CP0

Thiết kế đã chọn để triển khai theo [kế hoạch](../development/ota-config-cow-plan.md),
model/plan codec đã có CP0 **13/13** theo
[technical](../development/config-branch-codec.md). Physical reservation/import
native đạt CP1 **182/182** theo [component](../development/config-branch-import.md);
Manager prepare/registry và prepared-job reset đạt
[native CP1](../development/config-branch-manager.md). [IPC worker](../development/config-branch-ipc.md)
và [directory factory](../development/config-branch-directory-factory.md) đã đạt
native checkpoint riêng. [Selection store/startup resolver](../development/config-branch-startup.md)
đã đạt61/61 native, gồm actual B save/restart và fallback A. [Native issuer](../development/config-branch-native-boot.md)
đã viết với Root context capture/negative-gate checkpoint. [Root metadata publisher](../development/config-branch-root-publication.md)
đạt71/71 native cùng startup regression. [Activation coordinator](../development/config-branch-activation.md)
đã nối actual Manager query +Root callback/deadline, native44/44 và host refusal1/1;
actual maintenance/readers/reservation lease provider và Root COW CLI factory,
privileged startup/positive NOR grant, reset mọi retained branch và QEMU COW chưa nối. Config
tiếp tục là file JSON. Baseline/readers theo
[quyết định OTA](../development/ota-supported-baseline-decision.md).

## Danh tính và phiên bản

BranchId là ID riêng do Manager mint và ghi bền vững dưới owner lease; inventory
fingerprint, store ID và OTA generation không được dùng thay BranchId. Legacy
store được đăng ký bằng composition key cố định, không có path từ RPC. Registry/
branch metadata ở root riêng ngoài namespace FileConfigStore cũ, không thêm file
vào root mà reader hiện tại kiểm closed-set.

Fork tạo physical store mới với **store_id, config_epoch, generation_id mới**;
revision ban đầu1 cho từng binding. Giữ binding ID, hardware/profile digest,
semantic document/point ID và bytes nghiệp vụ đã validate. ParentVersion giữ
nguyên đầy đủ phiên bản source cùng source inventory SHA để truy vết, không
đổi ý nghĩa hoặc renumber ConfigVersion của source. NewStore không chấp nhận
CAS/control lease mang phiên bản source vì namespace store/epoch khác.

Migration đầu tiên là single-root→branch registry với actual selection/recovery,
không bump store format3 (đã dành cho reset) hoặc copy no-op rồi gọi migration.
Inner store format phải dùng đúng codec hiện có; outer branch/registry contract
được version hóa riêng và có actual reader floor. Số ELF note/extension type
chưa chọn; không coi declaration trong manifest là bằng chứng parser đã có.

## Nội dung phải giữ và trạng thái apply

Chuẩn bị active snapshot của **mọi binding** đã được owner kiểm, tối đa8 theo
inventory hiện tại. Snapshot source gồm cả confirmed/pins/history/operation
ledger được giữ nguyên trong parent branch để rollback/forensics. Không copy
operation ledger/control queue thành các thao tác có thể chạy ở new store.
New binding không tự được mark_confirmed vì source từng applied: slot mới phải
validate/apply/readback theo owner/Runtime rồi mới có apply receipt của nó.

Nếu cần converter nghiệp vụ cho một schema, converter phải đăng ký trong code,
có input/output range/golden vector và kiểm capability; không chạy script từ
bundle hoặc serialize secret vào receipt. Polling/time/credential/archive owner
chưa fork trong mốc đầu: chỉ tiếp tục dùng shared data khi assessment của từng
owner chứng minh compatible; owner khác needs_migration phải chặn install.

Branch prepared receipt pin owner, job/release/migration ID, source BranchId/
ConfigVersion/inventory SHA, target BranchId/store identity, binding versions,
actual destination inventory và reservation identity. Receipt chỉ là evidence;
updater phải revalidate actual branch/owner/reader set trước activate.

## Lease, copy, reservation và RAM

Source owner chạy prepare trên worker serial dưới maintenance, chặn mutation
và reset cạnh tranh, giữ root/lock và expected version xuyên toàn thao tác.
`inspect_storage` public hiện có window500ms không được giả kéo dài cho copy
lớn. Cần một source lease nội bộ có deadline/cancel riêng; sau copy kiểm lại
version/root/inventory phù hợp. Caller không tự cấp source lease bằng metadata.

Không dùng `space()` như reservation. Tạo/preallocate chính các destination
file/inode sẽ được ghi trong staging và budget metadata cần cho publish/receipt;
copy qua buffer có giới hạn. Reserve xong phải còn recovery floor; lỗi/ENOSPC/
inode/cancel trước publish không đổi active branch. Source Root giữ nguyên byte.
Không load toàn bộ retained store/archive để copy; bộ đệm và transient memory
phải đo theo RAM256MiB, kể cả parse/validate từng document tối đa1MiB.

FileConfigStore đã có owner-only `prepare_branch`: reservation thật và import
đa binding vào fresh destination, copy từng document/chunk, native CP1 đạt.
Manager worker/registry và explicit complete-target recovery đã nối native;
selection/actual reader gate chưa nối, mỗi physical store vẫn một owner.
Không chuyển active source binding để đọc dữ liệu hoặc
tự viết codec private của store từ updater. Schema validation không diễn ra
trong state lock; consumer tiếp tục dùng view immutable với lifetime rõ ràng.

## Trình tự install và boot

1. Chọn actual source/job/release/reader evidence; metadata incompatible hoặc
   source reset/operation chưa giải quyết chặn prepare.
2. Install target khi nó vẫn disabled. Khi còn old/partial target reader, không
   publish format mới cần all_retained_slots_read. Full target readback phải
   chứng minh reader mới trước writer capability activation.
3. Manager reserve/copy/convert/validate/fsync rồi publish prepared branch.
   Source tiếp tục dùng branch cũ, không trả target là saved/applied hiện hành.
4. Root updater kiểm prepared receipt/actual bytes/reader floor, ghi selection
   pin actual target slot/release/job/BranchId, rồi mới cho trial boot.
5. Startup chọn branch từ actual boot/release và protected selection; thiếu/
   conflict/pending reset phải fail closed hoặc đi recovery. Không dùng symlink
   active toàn cục hoặc nhận root path do client gửi.
6. Slot mới apply config/health rồi confirm. Fallback chọn parent branch tương
   thích; target branch và thay đổi đã lưu trên nó vẫn được giữ để phục hồi,
   không âm thầm ghi ngược schema mới lên source branch. Lệnh control cũ không
   được replay. Install tiếp phải lấy state của branch đang chạy tại thời điểm
   prepare, không dùng parent snapshot cũ chỉ vì cùng job/slot label.

## Factory reset và GC

Global reset barrier được persist **trước purge** và pin reset ID/epoch cùng
tập branch/participant cần xử lý. Nó chặn prepare/selection/write mang epoch
cũ. Mỗi retained/prepared branch site data phải được purge/rebind hoặc đánh
dấu vĩnh viễn không được chọn trước khi reset hoàn tất. Factory identity/trust
giữ riêng; không copy thành các nguồn cạnh tranh trong branch.

Source store3 đang reset pending không được fork. Reset đã hoàn tất phải được
chuyển bằng explicit parent reset evidence và registry barrier; không hạ reset
semantics chỉ vì destination có store/epoch mới. Old reader không hiểu barrier
không được còn bootable khi ghi contract mới. Factory_reset(context) vẫn là
entrypoint; GPIO giữ10s kiểm trên board sau, không cần Web để phục hồi.

GC lấy complete reference set: running/retained/trial/selection/prepare/reset
đang dùng data phải giữ. Parent inventory digest cho audit không tự là quyền
xóa hoặc một active pointer. Phân biệt reference cần bytes để boot/recovery với
lineage evidence đã compact an toàn; chưa implement GC trước khi chốt điều này.

## Mốc triển khai

CP0 model: codec fork-plan bounded cho identity/lineage/target version; đã đạt
13/13, chưa là stale CAS tại physical owner. Prepared receipt phải tạo từ actual
destination inventory sau import, không mint receipt từ model. Sau đó
platform reservation/stream/import theo [batch plan](../development/ota-config-cow-import-plan.md),
Manager worker/registry, updater selection/reader gate/reset barrier được gom
thành luồng rồi build/test một đợt. Component/process fault injection trước/
sau reserve/copy/fsync/publish/selection; actual old-baseline reader và QEMU
256MiB/hai WAN-LAN NIC phải chứng minh confirm/cold/fallback/install tiếp.
Không đóng RL09 từ codec/model, current recovery cohort hoặc build thành công.
