# Config owner B — metadata, lifecycle và apply model

Ngày 25/11/2026. Addendum đã được trình và người dùng **duyệt source trọn B1–B3** theo [plan](../development/pl06.3b-config-owner-plan.md); **đã hoàn thành CP2 native**. Tài liệu cụ thể hóa [contract PL06.3](config-owner-contract.md); API/hành vi thực ở [technical owner](../development/config-owner.md)/[storage](../development/file-config-store.md), kết quả theo [report B](../releases/pl06.3b-config-owner-native.md). Field applier, config IPC, reset và production vẫn chưa có.

## 1 Phạm vi và ranh giới

B là thư viện Config owner trong Manager, dùng FileConfigStore thật và hai schema đã có. Một worker serialize bootstrap/save/reconcile/retention; consumer chỉ đọc view immutable. Apply ở B là model và mailbox/receipt với test participant khai báo; không có daemon HTTP, config IPC hoặc net-agent/Runtime apply thật.

Không thêm SQLite làm nguồn config. Không sửa hardware schema/loader, Runtime read IPC, northbound/control, SDK/BSP hoặc production gate. Factory reset vẫn một hàm ở PL06.4; nút giữ 10 giây và OTA backend nằm ngoài B. Actor metadata dưới đây là attribution tối thiểu của desired change, chưa thay full security audit/history service.

## 2 Durable change context

`storage::ChangeContext` gồm đúng ba field, không free-text:

| Field | Giá trị và nguồn tin cậy |
| --- | --- |
| `actor_id` | 32 hex thường, khác zero; opaque principal ID của policy đã xác thực, không username/email/token |
| `source` | Closed enum `local_cli`, `web`, `cloud`, `provisioner`, `service`; API ingress/backend quyết định, không lấy từ JSON config |
| `trace_id` | 32 hex thường, khác zero; correlation ổn định của operation, tái dùng khi retry |

Không lưu password, token, key, raw auth header, session credential hoặc arbitrary reason/message. Unknown enum bị reject, không fallback thành service. Audit context không cấp quyền. `actor_id` không phải board/store/site ID và không được tự tạo lại từ payload mỗi lần retry.

Authority cấp actor/source; request mang operation ID và trace ID đã kiểm. Cùng operation phải giữ nguyên actor/source/trace, expected token và normalized body. Session xác thực có thể đổi nhưng actor/source và correlation của operation gốc phải giữ. Retry với context/body khác là conflict; không sửa context của operation đã lưu. Read operation result cũng cần quyền: own actor/source hoặc capability đọc audit của administrator. ID khó đoán không thay authorization.

UTC chưa được thêm vào metadata ở B: thứ tự dựa config epoch/revision, không tạo timestamp có vẻ đáng tin khi time service chưa có. Context/hash/ACL không chống full root hoặc thay chữ ký release.

## 3 Format 2 và nâng cấp tường minh

### 3.1 Record format

| Record | Format 1 hỗ trợ legacy | Format 2 đã triển khai |
| --- | --- | --- |
| `store.json` | `format`, `format_version=1`, `store_id`, `config_epoch` | Cùng field, version 2, thêm required `format_context: ChangeContext` |
| Generation manifest | Format generation 1, operation/request digest, payload/schema/hash | Version 2, cùng field cũ và required `change_context: ChangeContext` |
| `operations.json` | Format operations 1, entries checksum, bounded entries | Version 2, cùng envelope; mỗi entry thêm `change_context` |
| Binding record | Version 1, active/confirmed/pins | **Giữ format 1**; không cần đổi config token hoặc cấu trúc ref |

Mọi version có exact key set riêng. Reader mới kiểm version trước dispatch parser; version tương lai trả unsupported, không strip field. Manifest 1 chỉ được đọc với provenance `legacy_unattributed`, không bịa actor/service. Manifest 2 bắt buộc context hợp lệ. Snapshot public của storage thêm metadata-format/provenance và optional context; không lộ nó trong projection chung cho consumer chưa có quyền.

Journal 2 được phép giữ entry format-1 cũ với context null **chỉ ở phase terminal** `saved`/`not_committed`. Entry mới hoặc intent mới trong audited mode luôn có context. Legacy request digest giữ nguyên; không relabel/re-hash thành request hiện đại. Checksum journal bao gồm context. Reconcile saved đối chiếu operation ID, request digest và context giữa journal/manifest trước terminal hóa.

Request digest 2 là SHA-256 của normalized JSON có `request_format=2`, operation ID, initial flag, binding ID, full expected token (hoặc null khi initialize), content digest và ChangeContext. Content digest của hai file **không chứa actor/trace**, nên save nội dung không đổi vẫn no-change, không tạo revision chỉ vì actor khác. No-change không hứa có durable journal record. Legacy digest không được chấp nhận như audited retry.

### 3.2 Read/write matrix

| Reader/API | Store 1 | Store 2 |
| --- | --- | --- |
| Backend mới, read/open | Đọc được generation/journal 1 | Đọc được legacy generation 1 và generation 2; journal 1 terminal hoặc journal 2 |
| Legacy desired initialize/commit không context | Giữ hành vi format 1 để bảo toàn client/test hiện tại | Chặn ghi, không tạo record unaudited |
| API audited mới | Chặn ghi, owner báo `metadata_upgrade_required` | Tạo generation/journal 2 có context |
| Binary PL06.2 cũ | Hành vi cũ | Fail closed ở store format/shape; không thể trở thành writer mới |

### 3.3 Upgrade protocol

`upgrade_metadata_v2(expected_version, context, operation)` là thao tác maintenance riêng, không là save desired. Owner yêu cầu capability upgrade, backend ready, journal không pending, đúng CAS và compatibility admission. Không tự upgrade trong open hoặc save. `initialize_audited` tạo mới trực tiếp format 2 với context provisioner, chỉ khi root thật sự chưa initialize; corruption không là first boot.

Upgrade verify root/control/current binding/retained refs → chuẩn bị record store 2 và outcome/view trước publish → atomic write/rename/sync directory của `store.json`. Giữ nguyên store ID, config epoch, ConfigVersion, payload và generation cũ. `format_context` ghi principal thực hiện đổi format; không gán principal này cho config lịch sử. Lần gọi sau khi đã ở format 2 là no-change, giữ context ban đầu.

Không rewrite tất cả manifest/generation/journal trong upgrade. Store 2 có journal 1 terminal là trạng thái hợp lệ sau upgrade; lần mutation audited kế tiếp mới publish journal 2, giữ legacy entries terminal/null. Store 2 với journal 1 có intent là trạng thái không sinh ra từ protocol upgrade hợp lệ, chặn recovery thay vì đoán.

Error trước publish: old record còn authoritative. Khi replace/sync bất định: báo commit-indeterminate cho **metadata operation**, state reconcile-required và chặn ghi; không đổi ngược store 1 theo suy đoán. Reconcile đọc đúng old/new control, kiểm dependency và sync trước quyết định. Upgrade không tăng config revision; result phải có operation kind để caller phân biệt metadata saved và desired saved.

`verify_current` của backend mới đối chiếu cả cached store format/context/identity và binding, phát hiện thay đổi control trong lúc writer sống. Không downgrade format 2 về 1 bằng cách mở file rồi xóa context.

### 3.4 Gate OTA/rollback

Store format là floor chung toàn root, gồm mọi binding. Chỉ nâng cấp khi trusted compatibility admission chứng minh active, rollback và recovery readers cần dùng đều hỗ trợ metadata format 2. Giữ old generation không làm binary format-1 đọc được store 2. Nếu rollback reader còn là PL06.2 thì **không được upgrade**.

B chỉ có interface admission và lab adapter tường minh; không tạo bằng chứng A/B thật hoặc tự nhận flag từ client để vượt gate. Production admission mặc định unavailable tới khi UpdateBackend/provisioning nối bằng chứng tương ứng. Payload schema không migration trong B; kiểm software/data/hardware pair vẫn cần gate riêng.

## 4 Extension đọc metadata của storage

Đề xuất `retention_view()` trả `shared_ptr<const StoreRetentionView>` chứa store format/context, active ConfigVersion, optional confirmed và pins của selected binding. Chỉ caller serial của backend dùng API này; không có I/O trong getter. Khi backend không ready, trả null thay vì trình cache thành disk truth.

Cache mới được chuẩn bị trước từng publication durable ở open/commit/upgrade/confirm/pin/unpin; cùng snapshot/ref đã verify. Không allocation sau commit rồi trả false rollback chỉ vì không dựng được view. Snapshot/pin metadata là lịch sử đã biết, không đảm bảo file ngoài process vừa bị root sửa; mutation vẫn verify_current.

`operation_info(id)` trả metadata detached bounded của journal: phase, target version, optional context/provenance; không I/O, không tự cấp quyền. Owner dùng để phân biệt known retry với operation mới, rồi gọi đường commit có kiểm digest, không chỉ tin phase saved. Unknown operation map thành `operation_unknown`, không `not_initialized` của bootstrap.

## 5 Owner API, authority và lifecycle

Public module `sbk::edge::manager`, target `sbk::edge::config_owner`. API dự kiến: start/stop/wait-stopped, submit save/provision/metadata-upgrade/reconcile/operation-query, acquire-view và apply/session/receipt/confirm controls. Không nhận root path, board model hoặc trusted role từ JSON. Root/binding/profile/dependencies do composition cấp, ownership FileConfigStore được chuyển độc quyền vào worker.

Authority interface là local/in-memory, không network/filesystem hoặc callback reentrant vào owner. Không có implementation allow-all mặc định. Nó cấp action/actor/source và admission lease; owner kiểm trước queue, kiểm lại trên worker và ngay trước bước durable. HardwareProfile cố định trong lifetime owner; thay topology cần stop/maintenance/recreate. Admission lease phối hợp việc cấm reset/OTA/profile change qua commit; production coordinator thật chưa được tạo bởi interface này.

Save thường cho null → site ID nhưng chặn đổi/xóa association non-null; không thêm hàm reset site/mạng khác. Provision required site_id=null và bộ defaults hợp schema/profile từ trusted authority, chỉ khi backend xác nhận root mới. Store/epoch IDs mới và owner/apply nonce dùng injected CSPRNG source có fail outcome; không UTC/rand/default identity khi entropy lỗi.

Lifecycle one-shot:

| Sự kiện | Kết quả |
| --- | --- |
| start đầu tiên | created → starting → running khi worker/bootstrap outcome đã được xác định |
| Store thiếu/hỏng/unsupported/maintenance | Worker có thể running nhưng config-readiness blocked, không publish typed desired hoặc cho ghi trái gate |
| Stop trước start | created → stopping → stopped; không tạo worker hoặc cho start lại |
| Stop khi starting/running | stopping, cấm submit mới, hủy queued chưa chạy, request cancellation cho in-flight |
| Unexpected worker/dependency exception | failed, giữ primary reason, drain completion; worker-exited là flag riêng |
| Genuine operation I/O failure chồng stop | Giữ outcome/error của operation; stop không sửa thành cancelled/success |

`request_stop()` không chờ I/O và không đi qua queue. `wait_stopped(deadline)` timeout giữ stopping/failed đúng thực tế. Destructor join, không detach/kill worker hoặc giả vờ ngắt fsync. Không destroy owner trên worker. Lease/completion đã trả ra ngoài giữ shared budget state độc lập, không callback tới owner đã chết.

Readiness tách lifecycle: ready/uninitialized/metadata-upgrade-required/unsupported/profile-mismatch/reconcile-required/recovery-required/maintenance. Open cần kiểm storage ready, group set, schema labels/payload version và hardware digest bằng validator A. Root lỗi không tự ghi defaults. Reconcile chỉ re-publish typed desired sau tất cả check; applied trở lại unknown khi cần bootstrap lại.

## 6 Ngân sách và publication

| Tài nguyên | Trần baseline B |
| --- | --- |
| Mutation | 1 in-flight +4 pending; pending reservation/copy cũng chiếm slot |
| Serialized candidate ledger | 512 KiB cho pending +in-flight; từng bundle giữ 4/64/68 KiB của A |
| Control/query/receipt mailbox | 8 mục, mỗi mục tối đa 1 KiB; budget tách khỏi candidate ledger |
| Completion objects | 16 object, result không chứa config payload, encoded metadata tối đa 1 KiB/object |
| External view leases | 8 lease move-only; copies không được cấp thêm retention ngoài pool |
| Apply | 1 transaction/binding, tối đa 4 required slots; một outbound envelope/participant |
| Operation admission deadline | Tối đa 5 s tính từ submit; queue wait không reset deadline |
| Apply deadline | Tối đa 30 s, monotonic; accepted/duplicate không gia hạn |

Reserve slot/bytes dưới queue lock rồi copy/allocate/authorize ngoài lock; khi enqueue kiểm lại state và reservation. Failure trả credit. Queue full/completion bị giữ hết/view pool hết trả busy; không tạo một future hoặc cached config mới không có giới hạn cho mỗi request bị từ chối. Completion result chỉ có outcome/version/reason, không giữ cả snapshot. Caller có thể giữ handle hoàn thành, nhưng pool 16 giới hạn số object do owner cấp; stop không cần slot.

`acquire_view` cần read authority, trả lease giữ immutable OwnerView. View có private payload và getter borrowed const reference, không public nested shared_ptr để copy bỏ qua pool. Audit context không xuất qua view thông thường; đọc attribution qua operation query có quyền riêng. Lease sống qua owner stop/destruction, trả credit vào shared pool state. Không cưỡng bức free view vì TTL khi caller còn dùng. View sở hữu bytes nên disk GC không làm pointer dangling; lease không tự pin disk generation.

Resource pool do composition giữ suốt lifetime Manager process và tái dùng khi recreate owner, giới hạn cả handle/lease cũ còn sống. Không tạo pool mới mỗi restart để né backpressure. Mỗi pool chỉ attach một owner đang hoạt động; sau detach, credit của retained objects vẫn bị tính tới khi chúng được nhả. Constructor/start hết resource trả busy, stop vẫn chạy được. Admission/private state không giữ raw owner pointer trong destructor của lease.

Một private atomic shared_ptr publish **cùng một OwnerView** gồm desired typed/storage snapshot, retention view, status version, lifecycle/readiness và fixed apply summary. Các view status cùng generation share payload. Owner-current/prepared/apply và tối đa 8 external leases có số holder hữu hạn; parser/storage transient buffers và allocator overhead tính riêng, 512 KiB không phải RSS bound.

View có published-steady timestamp; receipt summary giữ thời điểm/target/session đã biết. Configuration immutable không tự hết hạn như telemetry, nhưng applied receipt không được diễn giải thành health GOOD hiện tại chỉ vì config revision chưa đổi.

Trước commit chuẩn bị view/completion shell và mọi allocation cần cho publication; sau outcome chỉ assign/move owned result/shared_ptr/scalar. Reserve stopping/terminal view shells trước start để failure/stop không phụ thuộc allocation mới. Nếu storage saved+journal error, giữ saved và recovery gate, không đổi thành false rollback do publication/diagnostic allocation. Status identity là owner-instance +uint64 status revision; exhaustion chặn tiếp publication/mutation theo maintenance/restart, không wrap.

Worker kiểm deadline/stop giữa tasks; tối đa 4 control tasks liên tiếp rồi cho một mutation pending cơ hội chạy. Apply deadline có wait-until riêng trong cùng loop dù mailbox im lặng. Không filesystem operation/GC trong lúc apply đang chờ receipts. Syscall kernel đang chạy có thể vượt deadline; đây là deadline admission/cancel trước publish, không hard I/O timeout.

## 7 Save, retry, GC và recovery

1. Trusted authorize +reserve bounded request; worker validate bằng A và bind đúng profile/context.
2. Kiểm store readiness và operation_info. Known operation đi qua **commit audited có kiểm digest** trước transition/CAS mới có thể phủ nhận retry đã saved. Context/query access được kiểm trước khi lộ result.
3. Unknown operation: recheck authority/association/CAS/admission, prepared view; rồi commit. Backend là CAS cuối, không tin CAS ở lúc submit.
4. Saved publish desired mới và pending; no-change không revision/write. Historical saved trả version operation cũ nhưng dùng current snapshot; không re-publish/re-apply body cũ. Cùng ID khác body/context là conflict.
5. Indeterminate/recovery: chặn mutation cho tới reconcile; saved với terminal-journal fault vẫn saved. Operation query có confidence/state rõ, không dùng stale current() như authoritative disk.

Nếu commit trả capacity nhưng backend vẫn ready và operation chưa có journal entry, owner được GC an toàn và thử lại tối đa một lần trong deadline. GC verify binding/confirmed/pins; không xóa rollback target hoặc tự chọn orphan/latest. Không retry sau indeterminate/reconcile. Không rewrite mỗi heartbeat; GC theo nhu cầu, không tạo vòng retry vô hạn hoặc bù ghi config cũ.

Dedup vẫn giới hạn theo journal 64 operation của storage; hết cửa sổ là operation-unknown, không hứa exactly-once vô hạn. Caller đọc current/CAS và tạo operation ID mới khi cần; không tìm orphan/latest để đoán hoặc replay config/control lịch sử.

## 8 Apply model và confirmation

Trusted required catalog cho hai nhóm đầu có slot `manager.site` và `net_agent.network`, map site/network tương ứng; có thể bổ sung tối đa 4 khi schema/owner được đăng ký. Không cho requester bỏ required slot để đủ quorum. Missing dispatcher/session làm apply unavailable/pending. B cung cấp bounded mailbox và test adapters, **không có real participant mặc định**.

`start_apply` yêu cầu full current ConfigVersion, authority, đủ session và deadline. Một target/binding; save/provision/upgrade/GC xung đột trả busy khi applying. Outbound envelope có manager-instance nonce, apply ID, full token, participant ID/session epoch, projection/schema/digest và deadline. Dispatcher local try-dispatch nonblocking, một envelope/slot; không gọi transport/OS dưới worker lock. Busy/fault phải terminal hóa transaction phù hợp, không chờ vô hạn.

Envelope payload cũng private/borrowed qua move-only ApplyLease: một credit/participant bao gồm cả queued và envelope đã được consumer lấy nhưng chưa nhả. Accepted/applied receipt không tự giải phóng một lease còn sống. Session replacement/recreate owner dùng lại pool, không cấp credit mới để bỏ qua retired-session holders; thiếu credit trả busy/unavailable. Payload không được trả thành bare shared_ptr, deadline không cưỡng bức free dữ liệu còn được dùng. Test adapter phải nhả lease sau xử lý; IPC adapter sau này serialize trong lease rồi nhả.

Receipt đi qua trusted participant channel/interface, không phải JSON field source tự nhận. Nó bind manager instance, apply ID, full token, participant/session epoch, sequence nonzero và fixed outcome/reason. Sequence phải tăng; duplicate/same-sequence-different-result/old session/wrong target/late receipt không nâng status hoặc refresh deadline. Accepted chỉ là accepted, applied là receipt của consumer cho transaction; partial failure có per-slot reason, không tự undo desired.

Register/revoke session là control của trusted composition. Đổi epoch làm evidence của session cũ không dùng được; sau owner restart applied unknown, persisted confirmed chỉ là lịch sử. Applied ở B không chứng minh live device health hoặc ready-for-control; control intent vẫn phải qua Runtime arbitration.

Confirm cần đủ fresh required receipts đúng target/session và **confirmation admission riêng** từ trusted health/compatibility policy. Default unavailable; lab tests dùng adapter khai báo, không nhận `healthy=true` từ caller. Mark-confirmed chỉ sau gate; storage-indeterminate giữ confirmation pending/unknown tới reconcile. Health sample là điều kiện tại quyết định, không lời hứa sức khỏe vĩnh viễn. B chưa có network probation/rollback thật, health backend hoặc field evidence.

## 9 Trạng thái và nghiệm thu

B1 storage/B2 owner/B3 apply model đã triển khai và đạt [CP2 native](../releases/pl06.3b-config-owner-native.md): full Debug 544/544, Release/ASan 35 owner +57 storage, TSan 35 owner cùng process/nonroot. Auxiliary retention dùng cả store 1/2 dưới caller authority; bảng legacy chỉ chặn desired initialize/commit unaudited trên store 2. Quyền reader-floor/confirmation trong tests là lab adapter, chưa là signed OTA/health backend hoặc field apply. Không mở production gate.
