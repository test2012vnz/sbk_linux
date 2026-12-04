# File config store — PL06.2

Cập nhật 25/11/2026 trong scope **PL06.3B đã duyệt và hoàn thành CP2 native**: backend thêm audited metadata 2, explicit upgrade, retention cache và operation-info. Phần format 1/transaction gốc dưới đây được giữ; extension xem mục 10, [technical Config owner](config-owner.md) và [report B](../releases/pl06.3b-config-owner-native.md).

PL06.2 triển khai/kiểm native ngày24/11, bàn giao25/11/2026; [report lịch sử](../releases/pl06.2-file-config-native.md). Sau đó A thêm business schema, B thêm Config owner/model và PL06.4 thêm reset engine/floor3 theo [technical reset](factory-reset.md)/[report](../releases/pl06.4-factory-reset-native.md). Daemon Manager, config IPC, GPIO và real service purge vẫn chưa có.

## 1 Target và ownership

`sbk::edge::storage` cung cấp `FileConfigStore`, private-link JSON/OpenSSL đã pin. Interface `platform::DurableFiles` là OS-agnostic; `platform::linux::open_durable_files` và implementation chỉ thuộc `platform_linux`. Không thêm SQLite/dependency/pin hoặc thay compiler flags.

Store sở hữu adapter/lock và chỉ nhận một caller serial, không tự tạo worker/queue. Config owner B serialize, kiểm quyền/admission và gọi ngoài control loop. Root Runtime/IPC không link storage mới; probe chỉ được build khi BUILD_TESTING và không install. Production configure gate vẫn đóng.

## 2 Public API

Header: `include/sbk_edge/storage/file_config_store.hpp`, `include/sbk_edge/platform/durable_files.hpp` và Linux factory tại `include/sbk_edge/platform/linux/durable_files.hpp`.

| API | Hành vi đã có |
| --- | --- |
| `open_durable_files(root, io)` | Root canonical absolute đã tồn tại, UID/mode private; descriptor + exclusive flock; không tự tạo root hoặc format storage |
| `initialize(binding, store, epoch, candidate, operation_id, operation)` | Explicit create chỉ khi root mới có owner.lock; validate/space check trước metadata, không thay dữ liệu store lỗi |
| `open(binding)` / `reconcile()` | Xác minh metadata/generation/refs/journal, sync/reconcile rồi mới publish RAM snapshot |
| `commit(candidate, expected, operation_id, operation)` | CAS, normalize, generation immutable và binding atomic/durable |
| `current()` / `state()` | Getter RAM không I/O; phải xét state trước dùng snapshot làm authoritative desired |
| `operation_status(id)` | Kết quả trong journal window. ID chưa biết trả `not_initialized`. Khi reset có intent pending hoặc đang xác minh rename intent, trả `maintenance` với version và snapshot trống. |
| `mark_confirmed(expected[, operation])` | Cập nhật retention của active sau CAS. Caller kiểm apply receipts. Khi truyền `FileOperation`, storage kiểm điều kiện trước replace binding. |
| `pin(version)` / `unpin(version)` | Giữ/bỏ generation cho rollback, kiểm identity/version, không tự cấp quyền |
| `collect_garbage()` | Giữ active/confirmed/pins của mọi binding; xóa orphan/staging/temp được nhận diện trong root |

Candidate truyền theo value và snapshot giữ bytes/DTO immutable, không chỉ giữ filesystem path. Business validation phải do trusted composition cung cấp: backend chỉ kiểm bounded JSON/catalog/integrity; schema ID/version là label, không phải bằng chứng đã chạy business schema. Không dùng trực tiếp làm write API production.

ConfigVersion gồm store/binding/epoch/uint64 revision/generation; CAS so toàn bộ struct, revision JSON là chuỗi thập phân. Overflow trả revision_exhausted. Trusted bootstrap cung cấp store/epoch/binding; generation/temp ID dùng OpenSSL RAND_bytes, fail tường minh, retry collision tối đa 8.

## 3 Format 1 và limits

| Vị trí | Nội dung |
| --- | --- |
| `store.json` | sbk.config.store, format_version=1, store ID và config epoch |
| `bindings/<id>.json` | sbk.config.binding, identity, active Ref, confirmed Ref/null và pins trong cùng record |
| `generations/<id>/manifest.json` | sbk.config.generation, version, operation/request digest, hardware/content digest, file/schema/size/SHA-256 |
| `operations.json` | sbk.config.operations, bounded entries và entries_sha256; intent/saved/not_committed |
| `staging/<operation-id>/` | Candidate chưa active, không tự bootstrap chọn |

Metadata có exact-key/type/version checks. Format không hỗ trợ trả `unsupported`, hỏng hoặc trộn generation trả `recovery_required`. Manifest digest nằm trong Ref. Mỗi document được so trực tiếp với canonical bytes sau khi kiểm size, hash, thứ tự và catalog. Metadata, journal, reset record và config document có NUL thô bị từ chối trước parse. Journal checksum kiểm integrity của dữ liệu lưu.

SHA-256 của mỗi document được tái sử dụng cho content digest sau khi cùng byte đã khớp manifest và canonical form. Khi tạo generation, manifest lấy SHA-256 đã tính trên byte canonical của candidate. Trong một lần kiểm binding, `open`, upgrade, reset preflight và GC chỉ mở một lần đối với các Ref trùng hoàn toàn về revision, generation ID và manifest SHA-256. Một Ref có cùng generation nhưng khác hash vẫn được kiểm riêng.

Catalog: site/devices/network/vpn/schedules/time/storage/access `.json`, tối đa tám document object; không tự tạo nhóm absent hoặc default nghiệp vụ. Normalization dùng JSON dump 2-space/LF, không tuyên bố RFC 8785 hay equivalence số học mọi biểu diễn số. JSON duplicate key/depth/string/event được kiểm.

Limits mặc định: file 1 MiB, generation 8 MiB, manifest 64 KiB, control/binding record 16 KiB, journal 128 KiB/64 record, tối đa 8 retained generation kể cả staging, quota 128 MiB, free floor 16 MiB cộng estimate operation. JSON depth 32/string 4096 byte/events 131072. Có hard ceilings; Manager queue/RSS không thuộc implementation serial này.

Usage chỉ duyệt layout biết trước, tối đa chín file mỗi generation. Mọi I/O kiểm ENOSPC/EIO sau free-space check. `reset-state.json` với intent pending chặn open/write bằng maintenance. Completed reset được mở qua kiểm tra linkage của store format 3. [Technical reset](factory-reset.md).

## 4 Commit, outcome và recovery

1. Kiểm ID/deadline/root, normalize và digest; verify metadata, dedup/CAS. Nội dung/schema/dependency không đổi trả no_change, không rewrite config/revision.
2. Check count/quota/space; exclusive staging, write/sync document/manifest; publish directory NOREPLACE, sync cả parent nguồn/đích. Không fallback copy khi primitive thiếu.
3. Chuẩn bị snapshot/result trước commit point, check lại metadata/cancellation, ghi/sync operation intent.
4. Write/sync binding temp; đánh dấu publish có thể xảy ra trước replace; replace binding và sync bindings directory. Exception sau rename cũng phải giữ outcome indeterminate.
5. Sau durability mới publish RAM snapshot; hoàn tất terminal journal trước mutation/GC tiếp theo.

| Outcome/state | Ý nghĩa |
| --- | --- |
| saved + ready | Config durable, chưa applied/confirmed |
| saved + reconcile_required | Binding durable nhưng bookkeeping lỗi; vẫn saved, không báo rollback; chặn ghi tiếp |
| commit_indeterminate | Publish đã có thể xảy ra; reconcile trước retry mutation |
| not_committed/capacity/cancelled trước publish | Binding không đổi, có thể còn orphan/staging |
| recovery_required/maintenance/unsupported | Không dùng default hoặc tự reset/format để che lỗi |

Outcome quyết định effect; `file_error` là chẩn đoán phụ, không biến saved thành chưa lưu. Khi indeterminate, current có thể còn bản RAM cuối đã biết, không coi là disk active vừa xác nhận khi state không ready. Retry saved có thể trả version lịch sử trong `version`; `snapshot` vẫn là current RAM, không bị relabel.

Reset và confirm có thể truyền `FileOperation` cùng guard admission đồng bộ. Guard mượn context của caller trong phạm vi lời gọi và chỉ kiểm trạng thái in-memory. Khi guard, deadline hoặc stop chặn trước rename, storage dọn temp và giữ kết quả theo trạng thái đã đạt. Reset có intent bền vẫn trả pending để tiếp tục recovery. Khi replace đã bắt đầu, storage giữ quy tắc indeterminate/durable. Với retention, lỗi `unsafe` khi kiểm root hoặc lock chuyển store sang recovery-required và chặn cache `retention_view()`.

Reconcile đối chiếu intent với binding. Nếu active=new, store kiểm generation và đối chiếu operation/request digest từ cùng manifest trước khi sync và trả `saved`. Nếu active=old, store xác minh snapshot cũ và trả `not_committed`. Sau khi ghi terminal journal, `open()` đọc lại selected binding. Nó dùng lại snapshot vừa xác minh trong lần mở đó nếu store ID, epoch, binding ID và full active Ref khớp. Selected binding đổi Ref trong cửa sổ reconcile trả `recovery_required`. Confirmed/pin vẫn được xác minh, rồi `open()` sync metadata directories trước khi publish view ready.

Initialization bị ngắt trước binding đầu có thể cần explicit factory/recovery, không tự activate staging như first boot. Không chọn generation theo ID/mtime. Open chỉ publish snapshot sau khi active/confirmed/pins của binding được kiểm xong; confirmed hỏng không trả snapshot nửa hợp lệ.

GC xác minh current binding trước và tập hợp đủ refs mọi binding trước khi xóa. Mất binding, file binding lạ hoặc dependency hỏng thì fail closed; không xóa pin để lấy chỗ. Historical operation metadata giữ trong journal window dù generation dữ liệu đã GC. Không tự GC mỗi commit; caller serial quyết thời điểm khi state ready.

Retry cùng operation ID sau lỗi trước intent có thể thu hồi đúng `staging/<operation-id>` rồi ghi lại. Store kiểm lịch sử và admission trước khi dọn. Nó kiểm toàn bộ entry của thư mục theo allowlist rồi mới unlink, sync thư mục và sync parent sau khi xóa. Nếu cleanup gặp EIO, retry trả lỗi và giữ active/confirmed/pins. Các generation đã publish và intent chưa reconcile đi qua quy trình recovery/GC tương ứng.

## 5 Linux file policy

Descriptor walk no-follow mọi component, root identity/lock inode được kiểm lại. Ancestor group/world-writable bị từ chối trừ trusted sticky directory; final root 0700 đúng euid. Regular file 0600/euid/one link; store directory 0700. FIFO/device/symlink bị loại trước readable open. Read dùng O_PATH pin rồi mở descriptor đã xác minh; directory sync không dùng O_PATH.

Sửa04/12/2026 tại [Manager branch IPC CP1](config-branch-ipc.md#cp1-stage2--04122026):
process umask0177 cần cho socket có thể làm mkdir0700 thành0600. Sau successful
exclusive mkdir, Linux mở directory no-follow, kiểm owner/type/private bits,
fchmod0700 trên descriptor khi mode chưa đúng rồi revalidate parent/name/inode.
Không đổi umask toàn process, không chmod path đã tồn tại; existing unsafe
directory vẫn bị từ chối. fsync durability vẫn do transaction/caller thực hiện;
lỗi giữa tạo/pin/chmod/recheck không trả success. Regression nested directories
dưới umask0177 và non-root UID65534 đã đạt; không suy ra power-cut/eMMC pass.

`DurableFiles::open_root` mở child single-leaf tương đối từ pinned parent FD.
Create exclusive directory+owner.lock, sync child lock/directory và container
lock/directory, recheck binding trước success. Existing không tạo/repair/chmod
hoặc sync dữ liệu; mỗi root giữ flock riêng. Default unsupported cho adapter
chưa hỗ trợ, không fallback ra absolute path. [Factory/ownership/checkpoint](config-branch-directory-factory.md)
mô tả container namespace/quota và caller lifetime; đây chưa là boot selection.

Short read/write và EINTR có retry hữu hạn 32 liên tiếp; zero write/unexpected EOF/oversize/sync/close error đều được kiểm. Close chỉ một lần, không retry FD Linux đã giải phóng. RAII giữ FD/DIR/lock; lock file không unlink. LinuxFileIo là seam cho fault tests, close override phải consume FD như Linux.

Không sửa hardware loader cũ vốn cho phép symlink. Không hứa hard deadline cho fsync trong kernel; cancellation sau publish không biến saved thành chưa lưu. API không tự áp quyền IPC lab sang production UID/group policy.

## 6 Build/test và phần còn thiếu

```sh
cmake --build build/linux-debug --target sbk-edge-file-store-tests sbk-edge-durable-files-tests sbk-edge-file-store-probe -j2
ctest --test-dir build/linux-debug -L file_storage --output-on-failure --no-tests=error
```

Các lệnh/target trên đã có. Report ghi riêng Debug full CP2 và Release/ASan component; không nhận full sanitizer matrix. Test chỉ dùng private temp directory Linux; process harness kill đúng child tại phase đã báo và luôn reap. SIGKILL khi kernel còn sống không phải power-cut eMMC.

Tại nghiệm thu PL06.2 chưa có Manager worker/schema/admission/apply. PL06.3A và B đã bổ sung các phần tương ứng theo technical riêng; secret store, tạo/chọn binding qua RAUC, factory reset/nút 10 giây, history/outbox SQLite, Web/IPC write, real network/time/field I/O hoặc QEMU/board/HIL vẫn ngoài phạm vi. Storage pass không là production, boot A/B, eMMC endurance hoặc power-cut pass.

## 10 Extension metadata format 2 — PL06.3B

`ChangeContext` có actor_id/trace_id 32 lowercase hex khác zero và closed ChangeSource (local_cli/web/cloud/provisioner/service); valid_change_context kiểm trước ghi, unknown enum không fallback. Không username/email/token/free-text hoặc timestamp không có time quality.

API mới: initialize_audited, commit_audited, upgrade_metadata_v2, retention_view và operation_info. Caller vẫn serial. Legacy initialize/commit giữ format 1 trên store 1; chúng không ghi desired lên store 2. Auxiliary confirm/pin/unpin/GC dùng cả hai dưới authority của caller, không tự chứng minh physical apply.

| Record | Format 2 |
| --- | --- |
| store.json | Version 2, thêm required format_context; giữ store_id/config_epoch |
| Generation manifest | Version 2, thêm required change_context; payload/file schema/hash protocol giữ nguyên |
| operations.json | Version 2; mỗi entry có change_context; inherited legacy terminal có thể null |
| Binding | Giữ version 1, active/confirmed/pins chung atomic record |

Parser dispatch version trước exact key set; unknown version unsupported. Store 2 đọc generation 1 legacy-unattributed và generation 2; không bịa context cho dữ liệu cũ. Snapshot.metadata_format là **version generation**, không phải floor store; sau upgrade root có thể format 2 trong khi active generation vẫn format 1.

Request digest audited thêm request_format=2, operation ID và context, expected null cho initialize. Content digest không tính actor/trace nên body không đổi vẫn no-change. Init audited retry chỉ khi known initial operation trong same ready root/IDs, kiểm digest rồi trả version lịch sử/current snapshot, không initialize lại. Unknown operation không được dùng để reset revision 1 trên root đã có dữ liệu.

Journal checksum bao gồm context. Parser dựng local vector, chỉ publish sau khi toàn journal hợp lệ; không xuất một phần metadata khi row sau lỗi. Context/operation/digest phải khớp manifest của retained target, nhất là khi reconcile intent. Store 2 không chấp nhận legacy null-context intent, nhưng journal 1 terminal là hợp lệ ngay sau explicit upgrade.

Upgrade kiểm ready/CAS/terminal journal/current+retained refs, chuẩn bị record/view/result rồi atomic replace+sync store.json. Giữ nguyên ConfigVersion, payload/generation và journal cũ; write audited kế tiếp mới publish journal 2. Repeated upgrade với current CAS là no-change, giữ format_context gốc. Lỗi publish/sync bất định chặn mutation tới reconcile, không tự downgrade.

Backend chỉ kiểm integrity/CAS; [Config owner](config-owner.md) cấp maintenance/reader-floor admission. Chỉ nâng khi active/rollback/recovery readers đều hiểu metadata 2; binary PL06.2 cũ fail closed trên control mới. Giữ generation cũ không làm rootfs rollback về reader 1 hoạt động. Đây là metadata upgrade một chiều, không migration site/network payload hoặc OTA A/B đã nghiệm thu.

Retention getter trả immutable cached `StoreRetentionView` gồm floor/context/active/confirmed/pins khi state `ready`. Getter đọc cache trong RAM. `OperationInfo` là journal metadata tách khỏi snapshot và caller vẫn kiểm backend state. Trong thời gian reset intent chặn, `operation_info()` trả rỗng. Owner chặn `query_operation` trong khoảng này và khi store `recovery_required`.

B đã đạt legacy/audited/context/golden/upgrade/dedup/retention/fault/process boundary: storage **57/57** trên Release/ASan và full Debug **544/544** có cả storage. Kết quả/reuse/hash theo [report B](../releases/pl06.3b-config-owner-native.md). SIGKILL/host fsync không thay power-cut eMMC; rollback-reader admission test không thay boot A/B.

## Đọc generation confirmed cho recovery mạng

`load_confirmed(active, confirmed, operation)` kiểm cặp `ConfigVersion` của binding hiện tại dưới cùng owner lock, xác minh lại control record và đọc generation đã giữ theo giới hạn store. `ConfirmedConfigRead` mang snapshot lịch sử riêng. Store giữ nguyên active, confirmed và journal khi đọc thành công. Deadline hoặc mất quyền trả `cancelled`. Xác minh integrity thất bại đưa store vào `recovery_required`.

ConfigOwner chịu trách nhiệm validate profile, schema và policy trước khi đưa nội dung phục hồi vào commit có audit/CAS. [Recovery mạng v2](config-owner.md#phục-hồi-cấu-hình-mạng-v2-ở-vp024).

## 11 Reset extension PL06.4
