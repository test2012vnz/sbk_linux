# Config owner — PL06.3B

Ngày 25/11/2026. Người dùng đã **duyệt source toàn B1–B3** theo [kế hoạch](pl06.3b-config-owner-plan.md). Manager library, metadata format 2 và apply model đã triển khai, **hoàn thành CP2 native** theo [báo cáo](../releases/pl06.3b-config-owner-native.md). Đây là hành vi source hiện tại; apply receipts dùng test adapters, chưa có daemon hoặc field applier đã nghiệm thu.

## Module và ownership

Target static `sbk::edge::config_owner` nằm trong `apps/manager`; public namespace `sbk::edge::manager`, headers [config_owner](../../apps/manager/include/sbk_edge/manager/config_owner.hpp), [config_authority](../../apps/manager/include/sbk_edge/manager/config_authority.hpp) và [config_apply](../../apps/manager/include/sbk_edge/manager/config_apply.hpp).

Constructor nhận unique FileConfigStore, immutable HardwareProfile, OwnerAuthority, shared OwnerResources và trusted binding ID. Caller chuyển độc quyền backend, không tiếp tục gọi storage từ thread khác. Một jthread sở hữu mọi open/reconcile/initialize/commit/confirm/GC. Không thêm dependency/pin mới: config/storage, Threads và OpenSSL Crypto đã có.

Một resource pool được composition giữ qua recreate owner, chỉ một owner attach hoạt động. Completion/view/envelope cũ còn sống vẫn chiếm credit. Callback authority phải thread-safe, local, bounded và không reenter/destroy owner; có thể được gọi từ submit/read threads và worker. Không I/O/callback bên ngoài dưới queue lock.

## Authority và identifiers

`AuthContext` chỉ là opaque in-memory session handle. JSON config không có field tự cấp role/source. Base OwnerAuthority deny mặc định; null authority bị constructor từ chối. Grant chứa actor/source và admission lease; kiểm trước enqueue, trên worker và trước durable work. Principal/source giữ nguyên trong request, lease giữ admission qua commit. Backend Web/login/policy coordinator thật chưa có trong B.

Action scopes tách read-view/take-apply/save/provision/upgrade/reconcile/query/session/receipt/confirm; scope participant/epoch ngăn peer dùng quyền slot khác. Confirm nhận proof đúng target/apply/session qua authority, không có healthy=true của caller. Compatibility grant là bằng chứng trusted cho toàn active/rollback/recovery readers; lab tests cấp grant tường minh.

OwnerId là 32 lowercase hex khác zero. Default identity source dùng RAND_bytes, injectable cho test. Không tạo ID zero/UTC/rand khi entropy lỗi. Store/epoch mới chỉ sinh lúc provision, owner instance đổi khi khởi tạo; apply ID sinh cho từng transaction. ID không cấp quyền hoặc thay attestation IPC.

## Bootstrap và lifecycle

`start()` bất đồng bộ, trả accepted; xem diagnostics/view để biết outcome bootstrap. Existing-only là mặc định. Store mới chỉ có owner.lock trả uninitialized; corruption/unknown metadata không tự initialize default. Bootstrap đọc đúng binding, kiểm group set/schema labels/version/payload và hardware digest bằng [validator A](site-config-validation.md). Không tự upgrade format 1.

Lifecycle one-shot created → starting → running → stopping → stopped, hoặc failed khi unexpected worker/dependency exception. Config-readiness độc lập: uninitialized/ready/metadata-upgrade-required/unsupported/profile-mismatch/reconcile-required/recovery-required/maintenance. Worker running không có nghĩa config có thể ghi hoặc điều khiển.

`request_stop()` đóng admission và request cancellation, không đợi I/O hoặc queue slot. Queued job chưa chạy hoàn tất cancelled; in-flight giữ outcome thật. Saved+journal fault không thành cancelled khi stop chồng nhau. Worker đợi reservation đang copy/authorize trả credit, drain queues, đóng backend rồi detach pool. `wait_stopped(deadline)` timeout không detach/kill. Destructor join; caller phải bảo đảm lời gọi method đang dùng owner hoàn tất trước khi hủy object. Handle/lease được phép sống lâu hơn owner.

Trước start/entropy failure có thể chưa có view với instance hợp lệ; acquire-view unavailable, diagnostics báo lifecycle/primary error. Diagnostics là counters quan sát, không phải config snapshot nhất quán. Trong primary_error, loaded là giá trị không có lỗi đã latch. Operational I/O fault giữ outcome/readiness; unexpected exception failed và vẫn complete request một lần.

## Request và kết quả

`OwnerRequest` mượn expected/docs/session/receipt trong submit. Preflight kiểm grammar/bounds rồi reserve slot/byte/completion; authorize/copy ngoài lock; enqueue kiểm lại stop/state. Accepted request sở hữu payload. Deadline admission tối đa 5 s từ đầu submit, bao gồm authorization/copy/queue wait; apply tối đa 30 s. Không reset deadline ở worker.

Rejected submission có outcome và không giữ handle. Accepted trả OperationHandle; wait_until hữu hạn và result() trả borrowed immutable pointer sau complete, cần giữ handle khi đọc. Result có action/outcome/store-outcome/file-error/version/store-state/readiness, không giữ payload snapshot. Query chỉ trả ChangeContext cho actor/source gốc hoặc audit administrator. Unknown operation khác uninitialized; recovery-required không trả cache như disk đã verify.

Save/provision yêu cầu `site.json` và `network.json`. Có thể kèm `storage.json` tùy chọn theo [OP01.1](op01-history-storage.md). Save mới phải giữ file này khi generation active đã có. Provision chỉ explicit authority source provisioner +reader-floor admission, root uninitialized và defaults site_id=null. Save chỉ cho association null→site ID, đổi/xóa non-null trả conflict. Reset association qua [factory_reset PL06.4](factory-reset.md) riêng. CAS toàn ConfigVersion kiểm lại trước commit, backend là CAS cuối.

Known operation qua backend digest check trước fresh transition/CAS. Historical saved result mang version cũ nhưng owner current vẫn mới, không republish/reapply body cũ. Audited provision retry cũng kiểm body/context và giữ current. Không replay legacy thành attribution mới; dedup vẫn 64 record, không exactly-once vô hạn.

`query_operation` vẫn đọc được journal trong lúc quiesce trước intent. Khi reset fence bật do intent hoặc rename bất định, kết quả là `unavailable` với version và context trống. Trong thời gian này caller dùng `query_reset` cho record đã xác minh và được cấp quyền. Sau reset, journal mới ghi operation theo epoch mới.

Capacity chỉ cho một GC/retry nếu backend còn ready, operation chưa có journal và deadline còn. GC giữ active/confirmed/pins, không chọn orphan/latest. Indeterminate/recovery chặn mutation tới reconcile. Saved với terminal-journal error vẫn saved nhưng view không authoritative/apply-ready tới reconcile. No-change không tăng revision/ghi heartbeat.

## Views và ngân sách

| Resource | Trần |
| --- | --- |
| Mutation | 1 in-flight +4 pending kể cả reservation |
| Candidate bytes | 512 KiB pending +in-flight; từng bundle giữ 4/64/68 KiB của A |
| Control/query/receipt | 8 credit kể cả active control; typed metadata bounded |
| Completion objects | 16; result metadata không giữ config payload |
| External view lease | 8, move-only |
| Apply envelope | Một credit/participant kể cả queued/taken/retired holder; pool 4 slot, hai schema đầu dùng site/network |
| Direct take-apply authorization | Tối đa 8 call đồng thời, payload vẫn cần envelope credit |

View payload/nested pointers private, accessor const borrow. OwnerView không copy để giữ payload ngoài pool. Private atomic publish snapshot +typed bundle +retention +fixed status cùng revision/timestamp. Status view cùng generation share bytes. Lease sống qua stop/destruction/GC, không pin disk. Pool hết thì busy, không ép free dữ liệu vì deadline.

Authoritative cần typed bundle/raw snapshot/retention; consumer còn kiểm lifecycle/readiness trước apply. Đây không là health GOOD/control-ready. Metadata-format trả 0 khi không có retention cache hợp lệ. Stopped view có thể giữ lịch sử, không giữ backend lock hoặc chứng minh disk hiện tại.

Preallocate normal/stopping/terminal view shells và storage result/cache trước publication; sau durable chỉ move/shared-pointer/scalar. Status identity instance +uint64 revision không wrap; exhaustion fail closed/restart. Ledger không là hard RSS: DTO/parser/allocator và caller copies tính riêng.

## Apply model

Required slots hiện tại `Participant::site`/`network` tương ứng manager.site/net_agent.network. Không real participant hoặc default success. Trusted register/revoke qua control queue, peer auth scope bind participant/epoch. Stale revoke không xóa session mới. Composition/authority chịu trách nhiệm chỉ đăng ký epoch hiện hành; không suy thứ tự từ random ID.

Start-apply cần current version, readiness `ready`, đủ session còn hiệu lực và apply slot rảnh. Thiếu session trả `unavailable`, old holder còn giữ credit trả `busy`. Ngay trước khi công bố envelope, worker kiểm lại lifecycle, reset admission, deadline và hiệu lực session. Save/reconcile/upgrade/provision/confirm có I/O phải chờ apply đang chạy kết thúc. Timer xử lý expiry cả khi không traffic, với tối đa bốn control liên tiếp trước mutation đang chờ.

Take-apply trả `ApplyLease` có projection đúng slot. Envelope mang instance/apply ID/full version/session/deadline và giữ lease vòng đời của mọi participant bắt buộc trong cùng transaction. Khi giao envelope, Owner kiểm dưới khóa outbound rằng worker còn chạy, reset chưa chặn, deadline còn và các lease vẫn hợp lệ. Khi IPC vô hiệu lease network, cả envelope site đang chờ lẫn envelope network đều bị chặn, kể cả khi worker chưa dọn outbound. Adapter serialize/xử lý trong lease rồi nhả. Envelope đã giao giữ payload và credit tới khi caller nhả.

Receipt đúng instance/apply/version/participant/session, sequence nonzero tăng trong transaction. Duplicate/wrong identity/same-sequence-different-result/late/terminal-slot không tiến state hoặc refresh deadline. Accepted khác applied; partial failure giữ per-slot evidence, không undo desired. Sequence không wrap thành fresh receipt.

Confirm cần toàn required receipt `applied` còn trong deadline, session còn hiệu lực và trusted grant cho target/proofs. Owner giữ grant qua `mark_confirmed` và kiểm lại deadline, stop, reset fence, grant và session ngay trước khi storage thay binding. Nếu guard từ chối và file tạm được dọn thành công, kết quả `cancelled` giữ nguyên confirmed trên đĩa. Nếu replace đã được thử, kết quả bất định cần reconcile. Lỗi root/lock `unsafe` làm readiness thành `recovery_required` và view mất authoritative. `register_session` có thể mang lease lifecycle nội bộ của network adapter IPC. Listener có thể vô hiệu lease trực tiếp khi hàng đợi Owner hết credit. Các target C++ dùng `OwnerRequest` và `ApplyEnvelope` cần build cùng header hiện hành. Sau restart/reconcile applied là `unknown` dù confirmed đã lưu. Control intent vẫn qua Runtime arbitration.

## Format 2 và tương thích

Upgrade explicit/CAS giữ identity/payload/generation và đổi reader floor. Reader PL06.2 cũ bị chặn khi gặp format 2. Khi store trả lỗi format tương lai, Owner báo readiness `unsupported` và provision bị chặn. Legacy initialize/commit ghi store 1, còn auxiliary retention dùng cả hai dưới caller authority. [File config store](file-config-store.md) · [Contract B](../architecture/config-owner-v2-contract.md).

PL06.4 thêm factory reset trên cùng worker, gồm API `factory_reset` và `query_reset`, ResetEnvironment, admission và recovery. Owner mở store format 3 khi reset linkage hợp lệ. PL06.5 nối network participant model qua IPC. Signed OTA admission, HTTP/login và real appliers thuộc bước tích hợp production. [Factory reset](factory-reset.md) · [Manager config IPC](manager-config-ipc.md).

### Payload network v2 của VP02.2

Định dạng manifest và schema `site.json` giữ version hiện hành. `OwnerOptions::allow_network_v2_lab` cấp đường mở/save/provision network schema 2 cho composition lab. Mọi lần ghi v2 cần `Authorization::network_v2_compatible` cùng lease admission còn hiệu lực đến ranh giới ghi. V1 mở v2 báo unsupported, v2 đọc lại kiểm label của manifest khớp payload và công bố projection từ snapshot validated, áp runtime trở về unknown sau restart.

Sau khi v2 active, save thường từ chối hạ v1 và thu hẹp các prefix protected. Mỗi prefix cũ phải được bao phủ bởi một prefix mới. Chuyển tiếp sang nhiều prefix con và reset cấu hình v2 cần đường maintenance/recovery riêng. `start_apply` giữ hai slot hiện có, kiểm capability trong lifetime network trước khi tạo dispatch. V2 chỉ có evidence thử cùng fake participant ở VP02.2. [Kế hoạch VP02](vp02-ipsec-integration-plan.md).

## Kiểm thử

Targets sbk-edge-config-owner-tests/probe, label config_owner; C++ cases có concurrency label qua include script sau GoogleTest discovery. Storage giữ targets/scenario legacy. CP0 incremental/focused, CP1 component/process; CP2 full Debug **544/544**, Release/ASan **35 owner +57 storage**, TSan **35 owner** và nonroot/process đạt. Chi tiết command/reuse/hash/giới hạn ở [report native](../releases/pl06.3b-config-owner-native.md). Không full matrix sau mỗi sửa nhỏ.

## Phục hồi cấu hình mạng v2 ở VP02.4

`OwnerAction::recover_network` là thao tác nội bộ dành cho lab. Caller truyền đúng `expected` (phiên bản active) và `recovery_source` (phiên bản confirmed). Owner chỉ nhận khi cấp quyền `network_recovery_allowed` riêng cùng điều kiện tương thích network v2. Thao tác đi qua hàng đợi ghi hiện có và bị chặn khi đang apply hoặc factory reset. Quyền, deadline và reset fence được kiểm lại trước ranh giới ghi.

File store chỉ đọc generation trùng con trỏ confirmed của binding hiện tại, với giới hạn đọc và xác minh control, manifest và hash tệp như lúc mở store. Owner ghép `network.json` v2 từ generation đó với `site.json` và `storage.json` nếu có ở generation active. Owner kiểm cùng hardware profile, validate lại bundle và kiểm phạm vi protected của bản phục hồi bao phủ bản active. Thao tác bị chặn nếu hai phiên bản đã đổi, thiếu confirmed, khác profile/schema hoặc làm yếu vùng protected. Khi generation confirmed hỏng, Owner rút trạng thái authoritative và yêu cầu recovery storage.

Một lần lưu thành công đi qua commit audited có CAS và tạo revision `pending`. Con trỏ confirmed giữ ở generation cũ cho tới khi revision mới có apply receipt và confirm. Nếu nội dung đã giống active, store trả `no_change`. Khi kết quả ghi chưa rõ hoặc caller gửi stale CAS, caller có thể dùng `query_operation` với operation ID ban đầu để đối chiếu. Mốc này dùng API in-process, giữ wire và định dạng file hiện có.

## Sao lưu và phục hồi cấu hình OP03 trên VMware

`ConfigBackupRestore` là adapter trong tiến trình Manager. Composition cung cấp
`ConfigOwner`, cùng authority, hardware profile và ID board đã provision. Fixture
VMware cấp ID riêng cho từng board ảo. Lượt này chưa nối nguồn định danh
production hay endpoint HTTPS. Caller phải xác thực quản trị trước khi dùng
adapter. Adapter kiểm quyền `save` và quyền đọc cùng binding qua ConfigOwner.

`export_confirmed` ghim snapshot khi active và confirmed trùng generation. Gói
[backup v1](../../schemas/config-backup-v1.schema.json) chứa phiên bản nguồn, board,
profile và tối đa ba tài liệu `site.json`, `network.json`, `storage.json`. Giới
hạn byte ngoài bao gồm overhead JSON escape. Giới hạn riêng từng tài liệu vẫn áp
dụng trước khi validate bằng `SiteConfigLoader`. SHA-256 đối chiếu byte tài liệu.
Quyền quản trị và danh tính đích đến từ composition. Export chỉ đọc ba tài liệu
cấu hình. Firmware, kho dữ liệu, credential và registry COW nằm ngoài gói.

`preview` kiểm board, profile, store, binding, epoch, schema và hash. Kết quả cho
biết version đích và nhóm thay đổi. Thiếu storage đang có, đổi site association
hoặc khác cấu hình mạng sau normalize thì chặn toàn bộ. Preview không gọi writer.
Ticket giữ payload bất biến, operation/trace ID và version đích. Ticket gắn với
phiên quản trị và instance Manager, hết hạn sau hai phút. Caller phải giới hạn
số ticket giữ đồng thời. Sau restart, tra kết quả theo operation ID qua
`query_operation`. Nếu không có commit, preview lại và tạo operation ID mới.

`restore` đi qua `save` audited với CAS đầy đủ. Worker kiểm byte và metadata
`network.json` trùng snapshot đang ghi. V2 tiếp tục yêu cầu reader compatibility
và lease COW của ConfigOwner. Nếu kho hoặc admission đổi trước ranh giới ghi,
ConfigOwner xử lý theo contract hiện hành. `saved` là đã lưu generation mới,
confirmed giữ bản cũ và việc apply vẫn dùng các gate hiện có. Đổi policy storage
có thể cần restart consumer theo cấu hình triển khai. Thao tác không di chuyển
database giữa các volume. Payload trùng toàn bộ trả `no_change`.

Test `op03-config-backup-process` chạy probe dùng worker ConfigOwner và
FileConfigStore thật. Dùng `TMPDIR` trên ext4 của Ubuntu VMware. Các mốc SIGKILL
gồm ghi document, công bố generation, thay binding, đồng bộ binding và ghi
journal terminal. Test kiểm query sau restart, retry cùng ticket, sai board/schema,
payload quá giới hạn, thiếu quyền, CAS stale, mạng không khớp và lỗi ENOSPC tại
ranh giới ghi. Các log của lượt nghiệm thu nằm trong `build/evidence/op03-vmware/`.
