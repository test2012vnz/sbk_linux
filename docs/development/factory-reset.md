# Factory reset — triển khai PL06.4

Mở rộng ngày 30/11/2026 tích hợp owner file polling vào cùng coordinator và thêm maintenance proof của supervisor development. [Technical startup/polling reset](startup-polling-reset.md) mô tả secondary journal, quiesce/purge/verify, bootstrap fence và scope dữ liệu. Nội dung PL06.4 dưới đây giữ evidence checkpoint trước; reset toàn sản phẩm/GPIO vẫn chưa nghiệm thu.

Ngày 25/11/2026. Người dùng đã **duyệt source trọn C1–C3 mục 2–6** của [plan](pl06.4-factory-reset-plan.md), **hoàn thành CP2 native library +lab participant model** theo [report](../releases/pl06.4-factory-reset-native.md). [Contract](../architecture/factory-reset-contract.md) chốt thiết kế; API/hành vi thực và checkpoint/reuse mô tả dưới đây. Chưa real service purge hoặc production.

## C1 storage hiện có

Public reset DTO ở `sbk_edge/storage/config_reset.hpp`; FileConfigStore có prepare_reset/advance_reset/reset_state trên cùng serial owner/lock. Codec private có exact key/version/checksum, duplicate/depth/event/string/record limits; envelope pending+completed tối đa16KiB. Record versions độc lập: store1/2/3, manifest1/2, binding1, journal1/2.

Prepare xác minh full CAS, toàn inventory binding, defaults/hardware/space, stage factory generation new_epoch revision1 trước intent. Sau intent, current/retention không export epoch cũ. Advance thực hiện fence store3, durable participant receipts, all-binding factory publication, cleanup và completed summary. Không dùng initialize/normal GC để vượt pins. Owner.lock giữ inode; mọi xóa qua descriptor backend/tên whitelist.

Reset record được giữ sau complete; normal audited commit vẫn manifest2/journal2 và giữ store3 linkage. Completed target lịch sử có thể bị GC, ordinary open vẫn kiểm active hiện tại; retry giữ current, không purge commissioning mới. Missing reset record ở store3 hoặc corrupt/unknown marker giữ gate. Reset temp không được promote; sync/cleanup đúng target rồi mới ordinary open. Phase lag sau action đã bền được replay theo exact old/new anchors.

Trước khi ghi marker `cleaning` hoặc `completed`, storage đồng bộ `staging/`, `generations/` và `bindings/` kể cả khi lần quét không còn entry cần dọn. Một unlink hoặc rmdir có thể đã hiện ra sau lỗi sync ở lượt trước. Nếu bất kỳ parent sync tiếp tục lỗi, reset giữ phase để recovery thử lại. Atomic writer ghi trực tiếp byte canonical do reset codec tạo, vẫn kiểm cap và guard trước rename rồi sync config root.

CP1 đầu: incremental Debug storage **66/66**, 3,856s (57 legacy +9 reset), không failure/disabled. Logs/JUnit tại `build/evidence/pl06.4-factory-reset/`. Chưa process kill/sanitizer/owner integration mới. Một regression future-version đổi từ3 sang4 vì3 được hỗ trợ; malformed marker nay recovery-required thay maintenance, vẫn chặn mở và không purge.

## C2 owner/coordinator hiện có

`ConfigOwner::factory_reset(FactoryResetContext)` là business entry duy nhất; generic submit từ chối action factory_reset. `OwnerOptions::reset_environment` absent thì unsupported, không fallback lab. Context chỉ có AuthContext/operation/trace/full expected/deadline; authority action factory_reset/query_reset tách với save. Query reset chỉ actor/source gốc hoặc audit administrator.

ResetEnvironment trusted cấp maintenance lease/readers-support-reset-v1 và immutable ResetCatalog; catalog tối đa8 participants/8 bindings/32 logical namespaces. Classification unknown, namespace prefix overlap, missing owner/runtime_safety/config_store, wrong defaults/profile hoặc null site association không đúng thì chặn trước intent. Config_store là internal persistence participant; các backend khác chỉ local nonblocking step, không gọi field transport trong queue lock.

Reset dùng mutation/completion/view pool cũ, với reserve 128 KiB trong ledger 512 KiB. Mỗi request đã enqueue giữ một admission barrier tới kết quả cuối. Nhiều request chồng nhau giữ barrier đến khi request cuối kết thúc. Reset bị từ chối trước provision nhả barrier để provision tiếp tục. Intent bền hoặc kết quả rename bất định giữ một fence riêng cho đến khi reconcile xác minh được trạng thái. Trong khi fenced, owner chặn mutation/apply mới và chặn cấp payload authoritative cũ. Lease lịch sử đã giữ vẫn có lifetime/credit như cũ. Timer 20 ms tiến từng bước, attempt tối đa 30 s, recovery backoff 1–30 s và request admission tối đa 5 s từ submit.

Participant receipt bind reset/store/old+new epoch/participant/session/step/sequence và manager instance + nonce attempt mới. Sau checkpoint `purged`, mỗi participant ngoài storage phải trả receipt `verify` riêng trong attempt và session hiện hành. Verify chờ giữ maintenance, verify lỗi trả `reset_pending` và cho trusted recovery thử lại. Session replacement bỏ quiesce/verify proof cũ. Recovery re-admit, tạo attempt mới và đọc defaults từ recorded factory target đã xác minh.

Owner giữ authorization grant trong mỗi bước reset. Ngay trước purge hoặc thay metadata có guard kiểm deadline, stop, maintenance lease và proof session cần thiết. Storage kiểm guard sau khi sync temp và trước khi đánh dấu đã thử rename. Trước intent, guard bị từ chối thì giữ epoch cũ và nhả quiesce khi xác định thao tác chưa bắt đầu. Sau intent, guard bị từ chối thì giữ maintenance với cùng operation để trusted recovery tiếp tục.

Owner lưu một tập có giới hạn các participant đang chờ kết quả cuối của reset. Trong cùng tiến trình, reconcile xác minh intent chưa được ghi và exact old version còn active thì thông báo `aborted_before_intent` trước khi mở lại view cũ. Nếu marker kết thúc cùng operation đã được xác minh, nó gửi `completed` trước khi mở view factory. Nếu storage còn bất định, participant tiếp tục giữ quiesce.

`query_reset` và exact retry dùng record đã qua xác minh linkage với `store.json`. Marker đọc được nhưng chưa xác minh đủ chỉ được dùng để giữ fence. Overlay tiến độ live dùng khi đúng operation và persisted phase. Record pending hợp lệ vẫn truy vấn được trong maintenance. Exact retry của reset đã hoàn tất trả version/epoch của lần đó, kể cả khi operation mới đang pending. Reconcile qua timer và qua request trực tiếp cập nhật cùng reset phase trước khi công bố view. Nếu xác minh intent chưa được ghi, view phục hồi phase `idle` khi root chưa có reset hoàn tất, hoặc `completed` theo record hoàn tất trước đó.

CP1 owner đầu đạt **48/48** trong 10,226 s, gồm 35 regression và 13 reset/receipt. C3 sau đó kiểm storage fault/golden, owner extended và process kill/cohort với binary B đã lưu checksum. [Báo cáo C3](../releases/pl06.4-factory-reset-native.md).

Host dùng file backend thật +lab adapters; chưa GPIO, Web/IPC reset endpoint, real account/secret/history/outbox/network purge, boot A/B hoặc board/HIL. Không suy native model pass thành reset production.

## Interface, ownership và lỗi

Public headers: [factory_reset.hpp](../../apps/manager/include/sbk_edge/manager/factory_reset.hpp), [config_reset.hpp](../../libs/storage/include/sbk_edge/storage/config_reset.hpp), API [owner](../../apps/manager/include/sbk_edge/manager/config_owner.hpp) và [store](../../libs/storage/include/sbk_edge/storage/file_config_store.hpp). Namespace vẫn sbk::edge::manager/storage; targets sbk::edge::config_owner/storage. Không thêm dependency/OS primitive, không sửa hardware/site/network schema, Runtime/IPC hoặc production gate.

Composition giữ ResetEnvironment và shared ResetCatalog immutable suốt callback/copy; backend callbacks thread-safe theo lifecycle composition, local/bounded/non-reentrant. `admit()` phải thật sự loại trừ OTA install/trial/migration, pin reader floor và tài nguyên maintenance. Một boolean readers_support_reset_v1 chỉ là claim của trusted backend, không tự chứng minh signed manifest hoặc production compatibility. Các backend participant phải giữ fence qua restart và tới fresh service/config admission; `finish_attempt(pending/completed)` không cho tự mở control lại. Tuyệt đối không reenter/destroy ConfigOwner trong callback.

Request expected được mượn trong factory_reset rồi deep copy vào job. Submission accepted có bounded OperationHandle của B; wait timeout không hủy intent. Kết quả reset_completed khác saved/applied; reset_pending/indeterminate/recovery_required giữ maintenance. Before intent có thể cancelled/denied/conflict/invalid/capacity/unsupported/unavailable; không có authority hoặc valid defaults thì không xóa. After intent không có cancel về epoch cũ. Query action query_reset giữ actor/source scope, trả target lịch sử cùng reset status; normal desired journal không giữ kết quả reset sau purge.

Bootstrap inspect reset trước old payload. Pending recovery dùng trusted `admit(recovery record)` mới, verify catalog/bindings/hardware digest và lấy recorded target qua `load_reset_defaults()`; đây là serial owner-only API, không export public raw payload qua IPC. Không gọi initialize để chữa corrupt store. Completed bootstrap đọc config hiện tại và không purge lại. Metadata 3 không ép immutable generation lịch sử tồn tại vĩnh viễn; confirmed/pins/current vẫn theo retention thông thường.

Phiên bản: store3 thêm reset_protocol1/last_reset_id; manifest1/2, binding1, journal1/2 giữ range riêng. `upgrade_metadata_v2()` trên root3 valid/current CAS trả no_change, không downgrade. Format_context gốc giữ nguyên; factory manifest change_context là actor/source/trace reset. Old binary B bị chặn bởi completed marker và store3 floor; bỏ marker trên root3 khiến reader mới recovery-required. Chưa có supported downgrade hoặc backup import vượt epoch.

## C3 fault/process checkpoint

Fault matrix đầu 89/90 bắt recovery bị kẹt khi binding rename chưa xảy ra và còn temp: verify_factory_bindings nay bỏ qua chỉ đúng grammar atomic orphan, xác minh đủ binding thật trước cleanup. Regression trực tiếp1/1 đạt; storage mở rộng90/90 đạt. Owner55/55 và process5/5 đạt trước một chỉnh status quiescing lần reset thứ hai; focused status2/2 đạt tại CP1; sau đó CP2/sanitizer hoàn tất theo đoạn cuối và report. Giữ cả log đỏ và log sửa; không gán lượt trước thành full source cuối.

Process5 nhóm gồm reset/retry/commissioning, reset lần hai, exclusive owner lock, SIGKILL tại intent/fence/binding/cleanup/complete (5 subcase), và exact binary B reader kiểm marker/floor3. Probe tạo config root private dưới temp parent, sentinel factory/site riêng; purge lab chỉ xóa site sentinel qua test adapter. CTest thường chạy4 nhóm đầu; cohort binary cũ được truyền thêm khi chạy trực tiếp. SIGKILL không là power-cut, sentinel purge không là SQLite/account/secret/network purge.

CP2 cuối: full Debug599/599 trước publication fix; source cuối Debug owner56/56 +2 process group, dùng lại541 case không đổi. Release/ASan owner56 +storage90, TSan56, ba process group và nonroot UID/GID65534 đạt. ASan từng bắt handle completed trước publish view; đã sửa publish trước complete, giữ log đỏ55/56 và final56/56. Snapshot183 input, source/archive/manifest cùng reuse/giới hạn chi tiết theo [report](../releases/pl06.4-factory-reset-native.md); không còn test đang chạy dở, chưa commit/push.
