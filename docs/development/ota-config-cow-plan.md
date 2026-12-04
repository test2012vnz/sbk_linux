# RL09 — copy-on-write cho cấu hình file của Manager

Quyết định trước CP0 tại [contract](../architecture/config-branch-contract.md):
BranchId riêng, target store/epoch/generation mới và revision1, bảo toàn parent
history/all bindings; reset barrier/reader floor và physical reservation bắt buộc.
Model/plan codec đạt CP0 [13/13](config-branch-codec.md). Native synchronous
reservation/import đạt CP1 [182/182](config-branch-import.md); native
[Manager prepare/registry](config-branch-manager.md) đã đạt tiếp. Native IPC và
[selection/startup](config-branch-startup.md) đã nối; actual boot authority issuer,
reset mọi retained branch/actual reader rollout chưa nối. Không nhận
component pass là OTA migration end-to-end pass.
Stage1 [branch IPC](config-branch-ipc.md) wire/transport đạt104/104 native và
schema1/1. Stage2 native worker bridge đã đạt143/143 trực tiếp; capability vẫn
mặc định disabled, actual provider/retained reader floor/protected selection chưa nối.
Native [directory factory](config-branch-directory-factory.md) đã thay fixture
ghép path trong luồng IPC: descriptor-relative child roots, closed namespace,
quota và sync4điểm. Selection/startup đạt61/61 native, strict existing branch và
actual Owner save/restart/fallback; Root issuer/writer floor tiếp tục là gate riêng.
Native [complete-target recovery](config-branch-recovery.md) đã có CP1 đầu
301/301; strict existing-lock regression đạt43/43 riêng sau đó. Partial copy không
được tự replay; các gate tích hợp vẫn giữ mở.

Trạng thái: physical storage component đã đạt; xem
[reservation và import](ota-config-cow-import-plan.md). Các gate tích hợp tiếp
theo vẫn theo plan bên dưới. Thực hiện sau gate health/cold boot và
[post-confirm fallback](ota-post-confirm-fallback-plan.md). Config tiếp tục
lưu bằng file JSON theo yêu cầu người dùng.

## Nền hiện có

`ConfigOwner` serialize mutation qua worker, quyền và maintenance; chỉ owner
được commit qua `FileConfigStore`/`DurableFiles`. `inspect_storage` kiểm mọi
binding/generation trên disk và fingerprint bytes thực; fingerprint không
phải branch identity hoặc migration receipt. Store format 3 đã tồn tại cho
factory-reset protocol, không sử dụng lại version đó cho ngữ nghĩa mới.

`ConfigVersion.store_id/config_epoch/generation_id/revision` là định danh
cấu hình hiện hành, không tự coi là OTA install generation hoặc branch.
`assess_release` chỉ trả `needs_migration`; `assess_storage_readers` giữ
`branch_proof_required` khi COW chưa có bằng chứng physical branch.

## Phạm vi và ownership

Chọn `manager.config` làm owner đầu tiên để nối một migration thật. Các owner
khác vẫn phải qua assessment shared-compatible riêng; không tuyên bố toàn bộ
dữ liệu đã COW chỉ vì Manager đã chuẩn bị một branch.

- Manager chuẩn bị/kiểm branch cấu hình và thực thi converter được khai báo
  trong code. Update-agent điều phối job, reservation, maintenance và lựa chọn
  branch theo actual boot/release; không tự sửa document của Manager.
- Branch mới nằm dưới root được cấp qua update-platform/startup contract;
  caller không truyền path tùy ý qua RPC. Mỗi physical store có một owner/lease.
  Config/hardware/profile riêng của board và credential/identity không bị
  thay bởi default trong bundle hoặc copy thành nguồn dữ liệu cạnh tranh.
- Receipt chuẩn bị pin job/release/migration ID, source owner/version và raw
  inventory fingerprint, branch identity và format sau migration. Receipt
  không tự cấp install; cần revalidate source, owner và branch trước mutation.
- Quota bytes/inodes được giữ trước copy; stream qua buffer có giới hạn cho
  RAM 256 MiB. Không đọc toàn bộ store/archive vào RAM. Timeout/cancel/fault
  trước commit không publish branch làm active.

## Các bước triển khai dự kiến

1. Chốt branch/prepare/selection contract trong `libs/storage`, `libs/update`
   và interface Manager. Đọc lại codec store/reset/binding hiện có trước khi
   chọn format mới. Không bump version hoặc dùng no-op copy chỉ để có test
   migration; trường branch lineage/receipt phải phục vụ selection/recovery
   thực, với reader cũ từ chối rõ ràng format mà nó không hỗ trợ.
2. Nối thao tác owner prepare vào `FileConfigStore`/`ConfigOwner` và adapter
   `DurableFiles`. Capture source dưới maintenance/CAS/lease, tạo staging
   branch, chuyển đổi metadata/document thực cần thiết, validate toàn bộ,
   fsync và publish no-replace. Source branch giữ nguyên bytes và quyền.
3. Nối receipt vào release/source catalog và updater admission. New slot chỉ
   khởi động owner đúng branch đã chuẩn bị; rollback/fallback lấy branch cũ
   theo actual slot/release và policy. Không dùng một global symlink mutable
   làm authority cho cả hai phiên bản. Boot/selection chưa rõ thì fail closed.
4. Confirm và GC tách riêng. Giữ branch đang chạy, retained slot, trial hoặc
   recovery còn tham chiếu. Chỉ thu gom khi có complete reference set và mọi
   reader cần thiết đã được triển khai trước writer. Factory reset phối hợp
   branch selection, không bỏ reset pending hoặc xóa branch phục hồi ngầm.

## Tương thích và kiểm thử

### Đối chiếu source để phân rã implementation (03/12/2026)

Đây là kết quả đọc source trong lúc cohort fallback chạy, chưa là thay đổi
storage hoặc quyết định version đã phát hành:

- `FileConfigStore` hiện có closed root namespace, metadata tối đa 3,
  `ConfigVersion` gồm store/binding/epoch/revision/generation. Thêm file branch
  thẳng vào store hiện hữu sẽ bị inventory/recovery từ chối; không được né bằng
  cách bỏ kiểm namespace. Metadata 3 còn pin reset protocol/last-reset, nên
  converter phải giữ hoặc xử lý đúng reset state, không gán lại nghĩa version.
- `inspect_storage` fingerprint mọi binding/generation và kiểm lại raw bytes;
  source capture phải chạy trên worker đang giữ store lease. Không mở source
  root lần hai để copy, không dùng fingerprint thay CAS/version hoặc branch ID.
- `DurableFiles` chỉ có bounded whole-file read/write, publish directory và
  byte-space query. Chưa có cross-root streaming copy, inode facts hoặc physical
  reservation. Cần adapter contract riêng/bổ sung trước prepare; không gọi
  `space()` rồi coi đó là đã giữ chỗ. Destination root phải được composition
  cấp sẵn và giữ lease, không nhận filesystem path từ request.
- Config owner hiện dùng bounded queue/view pool và maintenance authority;
  branch prepare phải vào đúng worker, có deadline/cancellation, không làm I/O
  dưới state lock. Snapshot/query chỉ publish sau fsync/receipt hoàn tất.
- Shared-reader assessment hiện cố ý trả `branch_proof_required` cho COW và
  không so range như cùng một physical store. Giữ gate này tới khi có receipt
  và selection thật cho cả candidate/current/fallback; không đổi enum thành
  compatible chỉ dựa trên manifest khai báo COW.

### Hai điều kiện cần chốt trước converter

1. **Identity/CAS sau fork:** copy nguyên store giữ nguyên mọi ConfigVersion,
   nên một expected version hoặc apply/control lease từ source có thể trùng
   candidate. Không coi branch ID chỉ nằm trong receipt là đã chống được việc
   này. Hai hướng cần review là physical store_id mới và converter rewrite
   mọi metadata/reference liên quan, hoặc branch identity được kiểm xuyên suốt
   mutation/admission contract. Hướng đầu không thể chỉ sửa `store.json`: binding,
   generation và operation journal đều pin store_id/epoch trong codec hiện có.
   Chưa chọn format/API hoặc thay semantics ConfigVersion ở tài liệu này.
2. **Factory reset qua retained branches:** `last_reset_id/reset_protocol` hiện
   thuộc từng physical store. Reset branch hiện hành rồi fallback vào branch
   cũ có thể đưa policy/config trước reset trở lại. Cần authority reset/selection
   chung mà mọi retained boot reader hiểu, hoặc quá trình reset phải làm các
   branch cũ không thể được chọn để chạy bình thường tới khi recovery hoàn tất.
   Không xóa branch phục hồi hoặc giả định rootfs rollback tự giải quyết. Reset
   pending chặn prepare/selection mới; reset hoàn tất phải được kiểm lại khi
   boot bất kỳ slot nào. Cụ thể hóa ownership/barrier và old-reader rollout
   trước implementation, không thêm global mutable symlink làm authority.

Negative scenario bắt buộc: fork rồi gửi expected ConfigVersion/lease cũ;
factory reset trong candidate trước/sau confirm, cold boot và fallback source;
mất điện giữa reset-barrier/receipt/selection; old reader không hiểu barrier.
Kết quả phải là branch/config đúng hoặc recovery có giải thích, không chạy lại
config đã bị reset hoặc replay control. Đây là yêu cầu thiết kế, chưa có code
hoặc evidence test cho branch/barrier.

Trước CP0 source phải chốt riêng lineage/branch format và cách chống dùng lại
ConfigVersion/control lease sau fork; epoch/revision không được thay ngầm.
Tiếp đó mới triển khai platform reservation/copy, converter/store, Manager
prepare, updater binding và boot selection theo thứ tự. Mỗi bước có negative
test và technical tương ứng, gom build/test theo checkpoint. Source cohort
fallback đang chạy không đổi vì các ghi chú thiết kế này.

Giữ field/ý nghĩa ConfigVersion đã phát hành; bổ sung branch identity riêng.
Phải chốt việc giữ hoặc đổi config epoch/revision trong migration và hành vi
apply/query sau rollback trước code. Không replay lệnh control/old operation.
Startup, storage reader declaration và wire capability thay đổi phải được
version hóa; source binary cũ được pin từ artifact đã lưu để kiểm reader thật.

Gom converter/journal/owner adapter rồi kiểm checkpoint component và process
boundary. Fault injection trước/sau copy, validate, file/dir fsync, publish,
selection, confirm và GC; thêm ENOSPC/inode, byte bị đổi, lease/CAS conflict và
reboot. Metadata-compatible nhưng thiếu branch receipt vẫn phải bị chặn.

QEMU ARM64 256 MiB/hai WAN-LAN NIC kiểm old source → new COW slot → confirm,
cold boot, rollback/fallback và install tiếp. So config revision/content,
hardware/profile và identity cục bộ; evidence không ghi secret. Kiểm source
branch bằng actual old reader, không chỉ mock manifest. Số đo host không thay
QEMU/board; SDK/BSP/HIL, tunnel và physical power-cut để gate riêng.
