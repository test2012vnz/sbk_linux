# PL06 — Config owner file JSON và factory reset

PL06.1 thiết kế và PL06.2–5 đã hoàn thành các checkpoint native theo phạm vi triển khai. [Báo cáo PL06.5](../releases/pl06.5-manager-config-native.md) ghi lượt kiểm chốt D4. Các vấn đề phát hiện sau checkpoint và phạm vi sửa đề xuất nằm ở mục 9. PL06 đang ở worktree local.

Đọc cùng [contract file config](../architecture/file-config-contract.md), [đề xuất storage/reset](../proposals/functional-gap-review-2026-11-24.md), [kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md), [checkpoint](testing-checkpoints.md) và [SESSION](../../SESSION.md).

## 1 Mục tiêu

Manager sở hữu config persistent bằng file JSON dễ quản lý, validate trước commit, CAS/revision rõ ràng, recovery sau gián đoạn và một hàm `factory_reset()`. Saved khác applied/confirmed; không dùng SQLite làm nguồn config hoặc ghi cấu hình cùng một lúc ở nhiều service. Lưu trữ không chặn Runtime/control loop.

Baseline Git là `131ea02d7546d32d0fdf374064aca954233784d4`, source nghiệm thu G0.3 là a725eb3; [CI](../releases/g0.3-github.md) đã đạt. Thay đổi UI đang có ngoài scope giữ nguyên. Production vẫn bị chặn bởi real backend/provisioning; không mở gate vì có file store.

## 2 Thứ tự và điều kiện chuyển bước

| Scope | Đầu ra | Điều kiện hoàn thành |
| --- | --- | --- |
| **PL06.1 — hoàn thành** | Contract ownership/layout/CAS/commit/recovery/apply/reset/OTA, danh sách source/test và checkpoints | CP0 tài liệu, giữ evidence thiết kế |
| **PL06.2 — hoàn thành CP2 native** | File store + Linux durable file adapter, manifest/generation/binding, commit/reconcile và fault tests | Debug 441/441; Release/ASan component 55/55; chưa Config owner/Web/apply |
| PL06.3 — hoàn thành CP2 native | A: schema/typed validator site + network; B: Config owner library/admission/bounded writer/saved-apply model | A Debug 494/494; B Debug 544/544, Release/ASan 35 owner +57 storage, TSan 35 owner; process/nonroot đạt |
| PL06.4 — hoàn thành CP2 native | Một factory_reset API, floor3/intent/epoch, trusted catalog và participant recovery | [Technical](factory-reset.md)/[report](../releases/pl06.4-factory-reset-native.md): Debug coverage599, final owner56, Release/ASan storage90, TSan56; lab process/nonroot đạt, chưa production purge |
| PL06.5 — chốt D4 native | Family Manager config riêng với projection, role, session, delivery, receipt và consumer freshness | [Báo cáo D4](../releases/pl06.5-manager-config-native.md) ghi 14/14 Debug nhóm Manager và bằng chứng sanitizer theo kịch bản |

Host đi trước SDK/BSP. QEMU/board được bổ sung theo gate tương ứng, không ghép toàn bộ history/outbox/network/OTA vào một scope source khổng lồ. Time service giữ contract cấu hình/authority đã chọn; backend chrony/RTC và policy TOU cần scope trước G2, không bị nhận là đã triển khai bởi `time.json`.

## 3 PL06.1 — quyết định thiết kế

- JSON UTF-8 là source of truth của config; hardware/site/device-profile/update-platform giữ owner/vòng đời riêng.
- Catalog site chia nhóm chức năng, có manifest; generation immutable, binding record active/confirmed publish nguyên tử bằng file. Chưa tạo schema nhóm chưa có nghiệp vụ.
- Config identity gồm store/binding/config epoch/revision/generation; revision JSON là chuỗi uint64, CAS không chỉ so số revision.
- Commit sync file/directory, phân biệt saved/not-committed/indeterminate; reconcile trước khi cho ghi tiếp. Không hứa hard timeout cho fsync trong kernel.
- Bootstrap không chọn staging hoặc generation có tên mới nhất; store lỗi không tự initialize default. Bản confirmed không thay fresh apply receipt sau restart.
- Factory reset chỉ một hàm nội bộ, giữ board identity/profile/firmware, xóa site state qua owner; intent/epoch ngăn phục hồi site cũ qua rollback. Nút 10 giây gắn sau ở adapter.
- Giữ wire/schema/pin G0.3, hardware CLI semantics và production gate; file backend mới không đổi helper đọc file vốn cho phép symlink.

## 4 PL06.2 — kế hoạch đã duyệt, triển khai/kiểm xong

### 4.1 Mục tiêu và phạm vi

Xây thư viện file store hoạt động trên thư mục thử của Linux host: generation immutable, manifest/hash/size, binding pointer atomic, exclusive owner, I/O error và reconcile. Đây là nền persistence có contract kiểm thử được, chưa có daemon Manager hoặc config apply thật.

| File/component dự kiến | Thay đổi |
| --- | --- |
| `platform/include/sbk_edge/platform/durable_files.hpp` | Interface OS-agnostic cho root/descriptor ownership, bounded file operations, sync/publish và error outcomes; đơn vị byte/deadline tường minh |
| `platform/linux/include/sbk_edge/platform/linux/durable_files.hpp` | Linux adapter construction/options; không lộ syscall vào domain |
| `platform/linux/src/durable_files.cpp` | RAII, descriptor walk, no-follow/regular-file/mode/UID/lock, write/sync/rename/cleanup trong root |
| `platform/linux/CMakeLists.txt` | Thêm implementation vào target Linux; không đẩy Linux source sang target platform chung |
| `libs/storage/include/sbk_edge/storage/file_config_store.hpp` | DTO/version/outcome, manifest/binding policy và API serial commit/open/reconcile; không lộ nlohmann |
| `libs/storage/src/file_config_store.cpp` và private helper khi cần | Protocol file store; preallocate trước publish, verify digest, no-change, pin/retention/budget |
| `libs/storage/CMakeLists.txt`, root `CMakeLists.txt` | Target `sbk::edge::storage`; private JSON/OpenSSL đã pin, platform contract; không thêm SQLite hoặc dependency mới |
| `tests/unit/storage/file_config_store_test.cpp` | State/manifest/binding/phase fault outcomes, indeterminate, quota/GC/pins |
| `tests/unit/platform/durable_files_test.cpp` | File/descriptor/lock/ownership/symlink/FIFO/error/cleanup trên Linux |
| `tests/integration/file_config_store_test.py`, test helper nếu cần | Process kill/reopen, hai owner và fault boundary trên temp directory cách ly |
| `tests/CMakeLists.txt` | Register target/tests/labels/timeout; không đổi workflow/preset để mở rộng CI vô cớ |
| `docs/development/file-config-store.md`, README platform/storage, SESSION | Technical hành vi đã triển khai + evidence thực tế, phân biệt thiết kế này |

Tên private helper có thể tách trong cùng component; không mượn public `ProfileHasher` có ngữ nghĩa hardware cho một API persistence khác. Dùng OpenSSL EVP hiện có qua private dependency hoặc generic digest interface nội bộ; không tự viết crypto. Không sửa Runtime/IPC/G0.3 source hay hardware loader để phục vụ backend mới.

### 4.2 Cách triển khai

1. Chốt value/error/result types và injected file-operation contract; store có một caller owner, chưa tự thêm worker thread. Bản test double mô phỏng short write/EINTR/sync/rename fault theo phase, khai báo là test backend.
2. Linux adapter pin root và lock file an toàn, tạo/read file theo whitelist và hạn mức; root private thật trên filesystem test. Xử lý close/EINTR theo semantics Linux, không retry close làm đóng nhầm descriptor.
3. File store stage/verify/sync generation, atomic binding update và outcomes theo contract mục 6/7. Kiểm manifest canonical paths/digest/limits, không chọn orphan. Nội dung business document vẫn phải được validator của owner cấp; backend không tự tuyên bố JSON tùy ý hợp lệ nghiệp vụ.
4. Recover/reconcile khi outcome chưa chắc, gate write tới khi xác định; initial create chỉ khi được yêu cầu trên root mới, không tự thay dữ liệu lỗi. Kiểm no-change và conflict ở protocol layer.
5. Retention theo root refs/pins và dedup budget; cleanup an toàn, không xóa active/confirmed/rollback target, không rewrite metadata mỗi heartbeat.
6. Chạy focused/CP1 và process integration phù hợp, ghi technical docs/evidence. Chỉ khi các ca này đạt mới xét source scope owner kế tiếp.

### 4.3 Tương thích và migration

Chưa có persistent Config owner/data production nên không migrate config DB và không nhận file lab là cấu hình sản phẩm. File-store format 1 là contract mới, độc lập hardware schema v1 và IPC Runtime read. Reopen format/schema không hỗ trợ trả lỗi/read-only theo contract, không tạo file mới đè store cũ.

Không thay dependency pin/compiler flags/preset hoặc golden descriptor G0.3. Production gate không đổi; test backend không ghi block device và không lấy đường dẫn data thật làm default. Root/binding chọn từ composition trusted; không dùng SDK/board model trong business code.

### 4.4 Kiểm thử và checkpoint

- **CP0:** incremental build target adapter/store và test trực tiếp cho mỗi nhóm thao tác; không chạy 386-case matrix sau từng edit.
- **CP1:** toàn component storage/platform mới, gồm F01/F04–F09; ASan/UBSan subset vì có descriptor/buffer/lifetime/parser boundary. Không thêm TSan matrix khi bước này chưa có concurrency thread mới; two-process lock test là kiểm ownership riêng.
- **Boundary/process:** commit/reopen, kill ở các phase, byte/space ceiling và lock contention; chứng minh old/new hoàn chỉnh hoặc recovery_required, không nửa generation. Process kill không thay power-cut eMMC.
- **CP2:** chỉ khi nối Config owner/IPC hoặc đổi common build boundary có ảnh hưởng cần kiểm tích hợp; full Debug một lần và Release smoke theo policy. CP3 khi chốt milestone, dùng lại evidence tương đương, không full matrix sau Markdown.

Các lệnh test dùng target/name thực sau khi đã tạo và discover; không ghi một command chưa tồn tại như thể đã chạy. Evidence bỏ trong `build/evidence/pl06.2-file-config-store/`, không đưa binary/cache/private config vào Git.

**Điều kiện nghiệm thu PL06.2:** không còn failure biết trong scope; case indeterminate và restart có regression; API/outcome/docs khớp; không sửa ngoài phạm vi và không báo Manager/apply/reset hoàn chỉnh. Scope chưa được duyệt tại checkpoint PL06.1, sau đó đã được người dùng “duyệt” và hoàn thành theo báo cáo CP2; không cần xin lại từng file trong mục này.

## 5 PL06.3 — schema/validator A và owner B đã hoàn thành native

[Contract chi tiết](../architecture/config-owner-contract.md) và [plan PL06.3](pl06.3-config-owner-plan.md) ngày 25/11/2026 đã cụ thể hóa field/group, budgets, diagnostics và compatibility. **PL06.3A mục 2–5 đã được duyệt/triển khai** hai schema `site.json`/`network.json`, typed validator trong `libs/config`, bind Ethernet theo HardwareProfile, golden/negative/multi-board tests và [technical docs](site-config-validation.md). [Report native](../releases/pl06.3a-site-config-native.md) ghi kết quả thực tế, không suy validator thành Manager đã có.

**PL06.3B** đã duyệt toàn [B1–B3](pl06.3b-config-owner-plan.md), triển khai context/metadata 2 +explicit upgrade/reader floor, retention/operation-info cache, bounded worker/authority/views và apply model. [Technical owner](config-owner.md)/[report native](../releases/pl06.3b-config-owner-native.md) ghi API/kết quả thực tế. Historical retry giữ current snapshot; receipt dùng test adapter, chưa consumer thật. Không nhận toàn catalog JSON tùy ý hoặc mở reset/IPC cùng B.

## 6 PL06.4 — factory reset hoàn thành native model

[Contract reset PL06.4](../architecture/factory-reset-contract.md)/[source plan C1–C3](pl06.4-factory-reset-plan.md) đã được duyệt và triển khai: một factory_reset(context) trên worker Manager, classification/owner, pending+completed journal, floor3/epoch fence, all-binding purge và recovery. [Technical](factory-reset.md)/[report](../releases/pl06.4-factory-reset-native.md) là hành vi/evidence thực tế, không thay test participant bằng real owner claim.

Classification identity/credential và required participant inventory đã có contract: factory identity/trust giữ, site credentials/accounts/history/outbox/config/command state reset qua owner. Source host dự kiến config backend thật và safety/purge adapters test khai báo; real account/secret/history/outbox/network/UpdateBackend chưa có thì chưa production purge. Catalog thiếu/không phân loại phải chặn, không bỏ owner hoặc tự xóa DB của service khác.

Test intent/phase recovery, epoch cũ/mới, duplicate request, OTA busy, missing participant, defaults sai profile và cancel sau irreversible phase. Trên board sau này thêm nút giữ 10 giây/nhả sớm/debounce/rearm sau reboot, chứng cứ riêng với host logic.

## 7 PL06.5 — giao tiếp và tích hợp native

[Contract Manager config v0.1](../architecture/manager-config-ipc-contract.md) và [source plan D1–D4](pl06.5-manager-config-ipc-plan.md) được duyệt ngày 26/11/2026. [Technical Manager config IPC](manager-config-ipc.md) ghi triển khai native cho family riêng, auth broker/context/ledger dùng chung, role projection và participant retry/receipt/freshness. Runtime read-v1 giữ descriptor và golden hiện hành.

Config source root không được cấp thẳng qua IPC cho consumer, secret reference không tự cấp quyền đọc key. Apply receipt/version/epoch, reconnect/resync/deadline/partial state và fail-safe gate phải được đặc tả trước viết transport. Control intent/arbitration là contract riêng, phụ thuộc DEC02.

## 8 Ngoài phạm vi và handoff

PL06.1–5 có bằng chứng native. Các mốc tiếp theo gồm Manager daemon, Web/API, purge state của service thật, network/time appliers, GPIO giữ 10 giây, QEMU/board/HIL, boot A/B và OTA installer.

Ba lượt rà soát sau D4 nằm ở mục 9–11. PL06 đã chốt phạm vi native/lab. [Báo cáo GitHub](../releases/pl06-github.md) ghi bản sửa ASan/UBSan và kết quả bốn job CI. [SESSION.md](../../SESSION.md) theo dõi bước tích hợp net-agent.

## 9 Rà soát sau D4 và kế hoạch sửa đề xuất

Ngày 26/11/2026. Rà soát tĩnh từ contract PL06.1 qua backend file Linux, schema/site-network, owner/worker, reset và Manager IPC. Đối chiếu các test storage fault, owner/apply, reset recovery và IPC lifetime/pressure đã có. Các lỗi dưới đây có đường thực thi xác định khi đọc mã. Ca kiểm thử hồi quy đề xuất sẽ được bổ sung và chạy sau khi phạm vi source được duyệt.

| ID và ưu tiên | Phát hiện | Cách sửa và tiêu chí kiểm thử |
| --- | --- | --- |
| **R1 · P1** | Khi enqueue reset, `ConfigOwner` đặt `reset_barrier` ngay. Nếu store chưa provision, reset kết thúc `unavailable` nhưng nhánh nhả barrier chỉ chạy khi store `ready`. Provision tiếp theo trả `busy` tới khi restart. Cùng cờ này cũng không biểu diễn được nhiều reset đang xếp hàng, nên kết thúc request trước có thể mở barrier của request sau. [ConfigOwner](../../apps/manager/config_owner.cpp) | Tách barrier do request đã enqueue/đang chạy khỏi fence do intent chưa rõ hoặc đã bền trên đĩa. Gắn release với đúng request, giữ fence trong đường indeterminate và reconcile. Test reset trước provision rồi provision thành công, hai reset chồng nhau, stale CAS, hủy trước intent và tái mở khi intent vẫn pending. |
| **R2 · P1** | `pump_reset()` gán `verified=true` ngay khi store trả `pending` sau receipt `purge`. Vòng tiếp theo bỏ qua bước `verify` riêng dù contract yêu cầu có bằng chứng verify trước khi hoàn tất. [Worker reset](../../apps/manager/config_owner.cpp) · [Contract](../architecture/factory-reset-contract.md#53-phases-và-điểm-không-quay-lại) | Chỉ ghi proof live sau receipt `verify` hợp lệ cùng attempt và session hiện tại. Giữ checkpoint `purged` bền hiện có. Test purge báo thành công nhưng verify còn pending hoặc failed, rồi tiếp tục với verify hợp lệ. Kiểm thay session giữ quy tắc quiesce/verify mới và recovery tiếp tục đúng epoch. |
| **R3 · P2** | `query_reset` chọn record theo operation và kiểm actor trên record đó, rồi trả `status.reset` toàn cục. Khi reset B đang chạy, query reset A có thể trả outcome A kèm ID, epoch và tiến độ B. Nhánh retry lịch sử cũng dùng status toàn cục. [ConfigOwner](../../apps/manager/config_owner.cpp) | Dựng `FactoryResetStatus` từ đúng record đã kiểm quyền. Dùng tiến độ live khi operation khớp. Test query bởi actor A có quyền đọc A trong khi B đang chạy dưới actor khác, sau đó kiểm exact retry lịch sử, persisted phase, epoch và version. |
| **R4 · P2** | `start_apply` kiểm deadline trước các callback/chuẩn bị. `take_apply` chỉ kiểm reset và session trước khi giao envelope. Site adapter local có thể nhận envelope đã quá hạn hoặc sau `request_stop()` khi worker chưa thu hồi outbound. [ConfigOwner](../../apps/manager/config_owner.cpp) | Kiểm lại deadline/lifecycle tại thời điểm publish apply, rồi kiểm dưới khóa outbound khi chuyển quyền sở hữu lease. Test expiry khi authority trả về muộn, stop ở giữa admission/claim và thời điểm ngay trước/sau deadline. Giữ nguyên lỗi apply thật và lịch sử lease đã giao. |
| **R5 · P2** | Ba đường parse truyền byte range vào nlohmann. Lexer của bản đã pin coi byte NUL thô là EOF. Dữ liệu sau document hợp lệ có thể bị bỏ qua. Site loader cam kết một JSON hoàn chỉnh, còn metadata store/reset cần reject dữ liệu thừa. Ngoài ra `ConfigOwner::refresh` ánh xạ store format tương lai từ `unsupported` thành readiness `recovery_required`, làm mất chẩn đoán tương thích. [Site loader](../../libs/config/src/site_config_loader.cpp) · [Store](../../libs/storage/src/file_config_store.cpp) · [Reset codec](../../libs/storage/src/config_reset_codec.cpp) | Chặn NUL thô trước parse bounded, giữ cách kiểm escaped text của từng schema và giữ semantic hashing. Ánh xạ `unsupported` khi mở metadata tương lai. Test ranh giới JSON ở cả ba đường, snapshot fail closed và thông báo đúng cho format tương lai. |
| **R6 · P2** | `Adapter::closed()` thử enqueue revoke một lần rồi bỏ slot. Khi ConfigOwner hết credit, revoke bị từ chối và owner có thể giữ phiên hoặc evidence apply cũ tới lần đăng ký tiếp theo. Trong lúc chạy, slot `closing` cũng có thể thử revoke liên tục hoặc giữ chỗ lâu nếu quyền peer đã mất. [IPC adapter](../../apps/manager/config_ipc_adapter.cpp) | Gắn phiên network qua IPC với lease vòng đời nội bộ, vô hiệu ngay khi đóng/hết hạn và kiểm tại `start_apply`, receipt, confirm. Cleanup theo exact epoch có backoff hữu hạn; lỗi enqueue vẫn phải làm evidence mất hiệu lực. Test ngưng IPC khi pool đầy, quyền thay đổi, peer mới đăng ký và cleanup của epoch cũ. |
| **R7 · P3** | Lỗi ghi trước intent có thể để `staging/<operation>` tồn tại. Retry cùng ID khi chưa có journal entry chạm `exists`, còn auto-GC của Owner chỉ chạy khi outcome `capacity`. [File store](../../libs/storage/src/file_config_store.cpp) | Cho phép dọn staging đã nhận diện thuộc đúng thao tác pre-intent, trong phạm vi store/allowlist và vẫn giữ các orphan cần reconcile. Test lỗi ghi rồi retry cùng ID, lỗi cleanup, không động vào active/confirmed/pin hoặc intent bất định. |
| **R8 · P3** | `ConfigConsumer::view()` lấy clock sample trước khi khóa state. Poll worker có thể cập nhật `observed_at` mới hơn trước khi getter lấy khóa, dẫn đến một kết quả `desynced` dù liveness còn hợp lệ. [Consumer](../../libs/ipc/manager_config/consumer.cpp) | Đánh giá clock và view trên cùng snapshot hoặc retry hữu hạn khi phát hiện sample đến trước publication. Giữ deadline/fail-closed khi clock thực sự lỗi. Test điều khiển thứ tự sample và cập nhật rồi kiểm thêm disconnect, owner replacement và credit. |

### Tối ưu có thể đo

1. **O1 · Storage.** Bỏ bản sao đầy đủ `c.files` trong `load_snapshot()` bằng cách so canonical bytes theo từng file rồi mới chuyển ownership. Dùng lại manifest đã parse và xác minh để kiểm operation/request trong journal recovery và factory snapshot. Đếm số lần đọc manifest, theo dõi lượng byte cấp phát. Giữ kiểm digest, CAS, thứ tự file và ranh giới fsync. [File store](../../libs/storage/src/file_config_store.cpp)
2. **O2 · IPC.** Chuẩn bị wire envelope và tính digest projection một lần cho mỗi lần encode, lấy kích thước rồi mới mượn credit trước khi cấp buffer. Client dùng chung kết quả chuẩn bị để giữ đúng mã lỗi. So golden và đo số lần hash/copy với projection 64 cổng. Giữ cap, credit reserve và footprint tại bài tải D4. [Codec Manager](../../libs/ipc/manager_config/codec.cpp) · [Frame](../../libs/ipc/manager_config/transport_support.hpp)
3. **O3 · Site/network loader.** Chỉ dùng một thứ tự sort cho projection typed và JSON đầu ra, giảm bản sao ID/chuỗi khi validate. So canonical bytes trước/sau và đo trên inventory 64 cổng. Tối ưu này thực hiện sau R1–R8 và giữ lại khi phép đo cho thấy có ích. [Site loader](../../libs/config/src/site_config_loader.cpp)

### Phạm vi trình duyệt và kiểm thử

- **Đợt 1: R1–R6.** `apps/manager/config_owner.cpp`, `config_ipc_adapter.cpp` và phần C++ nội bộ của lifecycle lease, parser ở `libs/config`/`libs/storage`, test hiện có dưới `tests/unit/{config,storage,manager,ipc}`. Sửa reset fence và verify trước, rồi local apply, parser và IPC lifecycle. Test D4 thêm trường hợp revoke khi owner hết credit.
- **Đợt 2: R7–R8 và O1–O3.** Tập trung staging cleanup/validation storage, `site_config_loader.cpp` và `libs/ipc/manager_config`. Ghi CPU/alloc/I/O theo input xác định. Chỉ giữ tối ưu đạt kiểm tương thích, giới hạn và số đo.
- Source đề xuất giữ schema JSON, metadata 1/2/3, wire IPC, dependency pins và hành vi với dữ liệu hợp lệ đã lưu. File có raw NUL bị từ chối. Các thay đổi revoke/fence làm chặt admission. Giữ public signature hiện hành khi có thể và ghi rõ bất kỳ capability C++ nội bộ bổ sung nào. Cập nhật technical file store, site validation, ConfigOwner, reset, Manager IPC và SESSION cùng đợt.
- CP0 chạy regression trực tiếp. CP1 kiểm các nhóm `file_storage`, `site_config`, `config_owner` và `manager_config` bị ảnh hưởng, ASan/UBSan cho parser/lifetime và TSan cho admission/stop/lease. CP2 tích hợp chạy một lượt full Debug khi ổn định và kiểm các biến thể sát boundary. Dùng lại các kết quả có input, toolchain và flags khớp. Giữ descriptor/golden Runtime và Manager.

Người dùng đã **duyệt** scope R1–R8/O1–O3 ngày 26/11/2026. R1–R8 đã triển khai, với 15 bài mới và một hồi quy journal sẵn có được bổ sung bộ đếm manifest. Technical theo từng component ghi chi tiết hành vi, gồm [store](file-config-store.md), [validator](site-config-validation.md), [owner](config-owner.md), [reset](factory-reset.md) và [Manager IPC](manager-config-ipc.md).

### Đo tối ưu native

Chạy trên Ubuntu 24.04 WSL2 x86_64 bằng artifact Debug trước/sau rà soát. Mỗi giá trị CPU là median của ba lượt đo xen kẽ. Byte cấp phát là tổng số byte yêu cầu qua `operator new` cho mỗi thao tác, không dùng làm số đo peak RSS.

| Mục | Workload | Kết quả trước → sau |
| --- | --- | --- |
| O1 | Mở store với hai document khoảng 362 kB mỗi file, 30 lần/lượt | 4,398 → 3,674 MB cấp phát và CPU 74,29 → 70,06 ms/lần. Hồi quy recovery kiểm 2 lần đọc manifest đích thay cho 3, vẫn kiểm operation/request digest. |
| O2 | Encode desired projection 64 cổng, 5.999 byte/frame, 1.200 lần/lượt | CPU 4,44 → 2,23 ms/frame, 429.465 → 217.732 byte cấp phát. Đường đo mô phỏng pipeline encode hai lượt cũ và encode một lượt mới. Hai frame trùng byte. |
| O3 | Validate và chuẩn hóa 64 cổng static, bốn DNS/cổng và ID dài, 240 lần/lượt | CPU 15,96 → 15,00 ms/bundle, 22.829 → 22.703 lần cấp phát. Tổng byte tăng khoảng 7,7 kB/bundle, tương đương 0,44%. Giữ tối ưu vì CPU giảm trong ba lượt đo và JSON đầu ra trùng byte. |

Log đo và script tái lập nằm tại `build/evidence/pl06-review/`. Số liệu IPC đo encode trong process, không gồm copy hoặc queue của libzmq. Bài tích hợp hai kênh riêng đo frame 128/256 KiB thực, peak charge 786.432 byte trên ledger 2 MiB và FD trở về 6 sau khi đóng.

### Checkpoint hoàn tất

| Cấu hình native | Kết quả | Phạm vi |
| --- | ---: | --- |
| Debug CP0 | 16/16 | Hồi quy trực tiếp R1–R8 và đếm manifest O1. |
| Debug CP2 | 628/628 trong 126,34 s | Một lượt toàn bộ suite `ctest -j 2`. Các nhóm CP1 được kiểm trong lượt này. |
| Release | 23/23 | Hồi quy trực tiếp, process owner/store/reset/IPC, descriptor Manager và áp lực hai kênh. |
| ASan/UBSan | 27/27 | Parser/codec, inventory, reset và staging faults, apply deadline, IPC lifetime/pressure. |
| TSan | 24/24 | 16 ca owner/reset/apply và 8 ca IPC concurrency/freshness/lifetime/pressure. |

Golden descriptor của Runtime và Manager khớp SHA-256 fixture. Schema/wire/file format tương thích với dữ liệu hợp lệ đã lưu, nên cập nhật này không cần migration. Các target C++ liên kết Owner cần rebuild cùng bộ header của checkpoint. Log, JUnit và source SHA-256 ở `build/evidence/pl06-review/`.

Kết quả của mục này là checkpoint native sau lượt rà soát thứ nhất. QEMU, board/HIL, GPIO giữ 10 giây, real service purge và áp dụng NIC/route/firewall/IPsec cần nghiệm thu theo phần tích hợp thực tế.

## 10 Rà soát lần hai sau checkpoint native

Ngày 26/11/2026. Đối chiếu storage Linux, file store, validator, ConfigOwner, reset và Manager IPC với contract và fixture hiện có. 207 input source khớp SHA-256 của checkpoint mục 9. Các phát hiện dưới đây có đường thực thi xác định qua đọc mã. Các ca hồi quy cụ thể thuộc phạm vi xin duyệt, nên lượt khảo sát dùng lại evidence native của mục 9.

### Lỗi và phương án sửa

| Mục | Hành vi hiện tại và tác động | Cách sửa và hồi quy |
| --- | --- | --- |
| **R9 · P1** | `pump_reset()` kiểm maintenance lease trước khi gọi authority và trước khi storage stage/sync factory generation. Grant của user bị rút gọn thành `.has_value()` ngay trong biểu thức. Khi lease có thể hết hạn giữa lúc kiểm và replace `reset-state.json`, storage chỉ kiểm deadline và stop token. Intent vẫn có thể được ghi sau khi maintenance đã mất hiệu lực. | Giữ grant của attempt qua bước tương ứng. Truyền điều kiện admission nhẹ, `noexcept`, qua ranh giới storage và kiểm tại điểm trước replace intent. Kiểm lại lease, deadline và proof hợp lệ trước bước purge hoặc transition phá hủy kế tiếp. Chỉ đánh dấu đã thử rename khi qua guard. Test thu hồi quyền khi stage/sync còn chạy, kiểm old epoch và quiesce được nhả; thu hồi sau intent giữ fence để recovery tiếp tục cùng epoch. [Worker reset](../../apps/manager/config_owner.cpp) · [File store](../../libs/storage/src/file_config_store.cpp) |
| **R10 · P1** | Khi replace intent có kết quả bất định, Owner gọi `finish_attempt(pending)` rồi hủy `reset_work`. Nếu reconcile xác nhận intent chưa được ghi, Owner khôi phục view cũ nhưng đã mất các participant cần nhận `aborted_before_intent`. Nếu marker cuối đã bền sau reconcile, cùng đường này có thể publish `completed` mà thiếu callback hoàn tất. | Giữ thông tin có giới hạn về participant của attempt bất định. Khi xác minh root và record xong, phát final disposition đúng operation trước khi công bố view usable. Giữ quiesce trong khi kết quả còn bất định, kể cả lỗi reconcile tiếp theo. Test fault trước rename intent và sau rename marker cuối, kiểm thông báo terminal đúng một lần và thứ tự callback/view. [Finish và recovery](../../apps/manager/config_owner.cpp) · [Contract reset](../architecture/factory-reset-contract.md) |
| **R11 · P2** | `confirm` kiểm stop, deadline, reset fence và hiệu lực session trước khi gọi `mark_confirmed()`. Storage tiếp tục xác minh root/binding, ghi và sync temp trước replace mà không có `FileOperation` cho confirm. Confirm có thể bắt đầu replace sau khi deadline hết, IPC lease bị rút hoặc Owner được yêu cầu dừng. | Cho confirm dùng cùng guard trước replace và truyền deadline, stop, authorization và lifetime của các participant cần thiết. Lỗi sau khi đã thử replace giữ quy tắc indeterminate; kết quả đã bền vẫn là saved. Test giữ worker sau sync temp và trước guard cuối, rồi lần lượt làm hết hạn, thu hồi lease hoặc stop. Đối chiếu revision confirmed trên đĩa và kiểm lại fault sau rename. [Confirm](../../apps/manager/config_owner.cpp) · [Retention](../../libs/storage/src/file_config_store.cpp) |
| **R12 · P2** | `take_apply()` kiểm lifetime của envelope đang lấy. Envelope `site` local không giữ lifetime của participant `network`. Giữa lúc IPC vô hiệu phiên và lúc worker kịp xóa outbound, site vẫn có thể lấy và thực hiện phần apply của một transaction đã mất participant bắt buộc. | Bind điều kiện sống của các phiên bắt buộc vào transaction đã publish. Kiểm khi claim dưới khóa outbound cùng deadline, stop và reset. Lease đã giao vẫn giữ dữ liệu immutable đến khi nhả. Test giữ worker bận, vô hiệu IPC slot rồi thử claim site. Kiểm session mới vẫn apply được. [Envelope và claim](../../apps/manager/config_owner.cpp) · [Adapter IPC](../../apps/manager/config_ipc_adapter.cpp) |
| **R13 · P2** | `root_layout()` có thể decode và lưu reset record vào RAM trước khi `reset_linkage()` xác minh quan hệ với `store.json`. Nếu linkage lỗi, bootstrap hoặc `query_reset` vẫn nhìn thấy record và có thể báo `completed`. Nhánh exact retry lịch sử trong lúc có pending cũng cần dùng cùng điều kiện tin cậy. | Phân biệt record đã đọc với record đã xác minh đủ để báo outcome. Giữ fence bảo thủ khi có dấu hiệu reset đang dở. Một record pending đã xác minh vẫn phải query được trong maintenance. Test marker có checksum hợp lệ nhưng sai linkage, và đối chứng với pending/completed hợp lệ sau reopen. [Store open](../../libs/storage/src/file_config_store.cpp) · [Query reset](../../apps/manager/config_owner.cpp) |
| **R14 · P2** | `retention()` gọi `check_root()` trước `verify_current()`. Nếu root identity hoặc lock không còn hợp lệ, `FileError::unsafe` đi vào nhánh xử lý trước replace, nơi không đổi `StoreState::ready`. `retention_view()` có thể tiếp tục cho ra cache và Owner vẫn báo current authoritative sau khi thao tác ghi đã phát hiện root lỗi. | Khi xác minh nguồn persistent trả `unsafe`, chuyển store sang recovery-required và thu hồi retention view. Giữ version cũ cho diagnostics theo contract. Lỗi pin version không tồn tại hoặc CAS sai cần giữ hành vi hiện có. Test fault ở root/lock cho confirm và retention, kiểm không ghi và mất view authoritative. [Retention](../../libs/storage/src/file_config_store.cpp) |
| **R15 · P3** | `ConfigConsumer::stop()` chỉ join và stop client. Nếu poll worker đã tự thoát vì clock fault, `view()` sau `stop()` có thể vẫn trả `desynced` thay vì `stopped`. | Publish `stopped` sau join trong đường dừng tường minh. Giữ lease lịch sử đã giao. Test clock fault làm poll worker thoát, gọi stop hai lần và kiểm trạng thái cuối. [Consumer](../../libs/ipc/manager_config/consumer.cpp) |
| **R16 · P3** | Codec `ApplyDelivery` kiểm chung owner/session/version/digest nhưng cho phép có delivery khi `owner.apply` là trạng thái terminal như `failed`. Client có thể nhận một message tự mâu thuẫn để chuyển cho applier. | Với delivery có payload, yêu cầu owner phase `applying`. Giữ `no_pending` hợp lệ với các phase phù hợp. Thêm regression encode/decode cho trường hợp mâu thuẫn và giữ golden v1. [Codec](../../libs/ipc/manager_config/codec.cpp) |

### Tối ưu đề xuất

1. **O4 · Giảm hash trùng cho mỗi document.** Khi mở snapshot, một hash được tính để so với manifest, rồi `normalize()` tính lại hash trên cùng bytes canonical để dựng content digest. Khi ghi commit/reset, `normalize()` đã có hash, sau đó code lập manifest lại hash cùng file. Tái dùng hash từ chính bytes đã kiểm canonical để tạo manifest/content digest. Giữ kiểm bytes, schema label, size, thứ tự và các digest tổng thể. Đo số lần SHA-256 và CPU trên fixture hai tài liệu lớn. [Snapshot và normalization](../../libs/storage/src/file_config_store.cpp)
2. **O5 · Tránh mở lại cùng snapshot trong một lượt kiểm retention.** `open`, upgrade và GC có thể đọc lại cùng generation khi `active`, `confirmed` và `pin` trỏ cùng Ref. Trong phạm vi một binding và một lần kiểm, chỉ xét trùng theo full Ref, gồm revision, generation và manifest digest. Các Ref mâu thuẫn vẫn phải kiểm riêng và bị từ chối. Dùng seam đếm read và giữ test corrupt retained data. [Open và GC](../../libs/storage/src/file_config_store.cpp)

### Phạm vi xin duyệt và checkpoint

- **Đợt 1 · R9–R14.** Sửa `apps/manager/config_owner.cpp`, header/trạng thái lease apply và reset nội bộ liên quan, `libs/storage/src/file_config_store.cpp` và `file_config_store.hpp` khi cần guard dùng chung. Thêm hồi quy ở `tests/unit/{manager,storage,ipc}`. Ghi hành vi thực trong technical của owner, reset và store.
- **Đợt 2 · R15–R16/O4–O5.** Sửa consumer/codec trong `libs/ipc/manager_config`, đường hash/retention trong file store và test component liên quan. Cập nhật technical IPC/store và lưu kết quả trước/sau. Giữ tối ưu khi phép đo xác nhận giảm công việc và kết quả byte/digest phù hợp.
- **Tương thích.** Dữ liệu và message hợp lệ giữ tương thích với file format 1–3, reset protocol 1 và wire v1. Caller C++ đã dùng API retention mặc định tiếp tục gọi được. Chốt semantics cancellation và kết quả sau rename qua hồi quy. Các gate mới chỉ từ chối thao tác mất admission, snapshot chưa xác minh hoặc message mâu thuẫn.
- **Kiểm thử.** CP0 build incremental và chạy test mới. CP1 chạy nhóm bị ảnh hưởng, ASan/UBSan cho storage/codec và TSan cho reset/confirm/apply/consumer concurrency. CP2 chạy fault/restart/process của store, owner, reset và IPC, cùng golden Runtime/Manager. Dùng lại bài ngoài phạm vi khi input/flags vẫn khớp. Cập nhật `SESSION.md` ở checkpoint, ghi kết quả thực tế và các bài đã dùng lại.

Người dùng đã **duyệt** R9–R16/O4–O5 ngày 26/11/2026. [Technical ConfigOwner](config-owner.md), [reset](factory-reset.md), [store](file-config-store.md) và [Manager IPC](manager-config-ipc.md) mô tả các đường xử lý đã triển khai.

### Số đo O4–O5

So với artifact Debug của checkpoint mục 9, chạy WSL2 Ubuntu 24.04 x86_64 với hai document khoảng 271 kB mỗi file. Mỗi biến thể chạy ba lượt xen kẽ, 12 lần mỗi workload mỗi lượt. Bộ đếm theo dõi SHA-256 trên document và lượt đọc manifest. CPU là median ba lượt.

| Workload | SHA-256 document trước → sau | Lượt đọc manifest trước → sau | CPU trước → sau |
| --- | ---: | ---: | ---: |
| Open với active | 4 → 2 | 1 → 1 | 64,83 → 63,11 ms/lần |
| Commit config | 4 → 2 | 0 → 0 | 68,40 → 66,15 ms/lần |
| Open khi active, confirmed và pin cùng Ref | 12 → 2 | 3 → 1 | 195,41 → 61,08 ms/lần |

Content digest khớp trước/sau cho cả ba workload. Mức chênh CPU của open active và commit nằm trong dao động giữa các lượt. Trường hợp ba Ref trùng có mức giảm CPU nhất quán trong phép đo lab. Log và script ở `build/evidence/pl06-review2/`.

### Checkpoint triển khai

| Lượt native | Kết quả | Phạm vi |
| --- | ---: | --- |
| Debug CP0 | 10/10 | Chạy trực tiếp các hồi quy mới và ca consumer stop sau clock fault. |
| Debug CP2 | 197/197 trong 46,29 s | Storage, ConfigOwner, reset và Manager IPC, gồm bốn bài process/restart. |
| Runtime codec/golden | 16/16 | Codec, descriptor và protoc contract của Runtime. |
| ASan/UBSan | 21/21 | Parser/codec, storage, reset, confirm và IPC lifetime. |
| TSan | 48/48 | Apply, reset, IPC lifetime và consumer clock. |
| Kiểm lại trên bản cuối | Debug 69/69, ASan/UBSan 6/6, TSan 27/27 | Các ca chịu ảnh hưởng sau khi chốt đường xác nhận marker, từ fault storage tới process recovery. |

Thêm chín test và mở rộng hai test hiện có. Hai descriptor khớp golden. Metadata đã lưu và wire v1 tiếp tục tương thích với dữ liệu hợp lệ. C++ targets phải build cùng header hiện hành vì `FileOperation` mang thêm guard. Evidence nguồn, JUnit và log tại `build/evidence/pl06-review2/`. Checkpoint này dùng kết quả các nhóm ngoài phạm vi từ mục 9.

## 11 Rà soát lần ba trước khi chốt PL06

Ngày 26/11/2026. Đối chiếu các đường cleanup reset, reset retry, truy vấn journal, confirm/apply và vòng đời IPC sau R9–R16. Toàn bộ 207 input khớp SHA-256 của checkpoint mục 10. Các mục dưới đây là phát hiện qua đọc mã. Lượt này kiểm tài liệu và dùng lại evidence native theo checkpoint hiện hành.

### Phát hiện cần xử lý

| Mục | Hành vi hiện tại và tác động | Phương án và hồi quy |
| --- | --- | --- |
| **R17 · P1** | `remove_generation()` thực hiện `rmdir` rồi mới `fsync` parent. Cleanup temp trong `bindings/` cũng unlink rồi sync parent. Nếu thao tác xóa thành công nhưng parent sync lỗi, lần recovery kế tiếp có thể thấy entry đã biến mất và không sync lại thư mục đó. Marker `cleaning` hoặc `completed` vẫn có thể bền vì nó sync config root, trong khi thay đổi trong thư mục con chưa được xác nhận bền. Điều này để hở khả năng dữ liệu cũ xuất hiện lại sau mất điện. | Trước khi publish checkpoint cleanup, xác nhận đồng bộ các parent liên quan như `generations/`, `staging/` và `bindings/`, kể cả khi lần quét lại trống. Lỗi sync giữ operation pending. Fault-injection sau unlink/rmdir và trước hoặc trong `fsync` parent cần chứng minh lần retry sync thành công trước marker. Đối chứng lỗi sync lần hai vẫn chặn completion. Kiểm power-cut eMMC được ghi riêng ở bước target. [Cleanup và phase reset](../../libs/storage/src/file_config_store.cpp) |
| **R18 · P2** | `query_operation` còn chạy trong reset và `operation_info()` dựng `ConfigVersion` bằng `epoch` hiện tại của store. Từ vòng `advance_reset()` đọc control đã qua epoch fence đến lúc journal cũ được xóa, journal RAM thuộc epoch cũ nhưng kết quả có thể gắn epoch mới vào revision và generation cũ. | Cho phép query journal trước khi intent chặn. Khi intent đã bền hoặc còn bất định, chỉ trả trạng thái reset qua `query_reset` và chặn việc dựng kết quả journal cũ ở Owner và API store. Kiểm tồn tại đồng thời marker `purging`, epoch mới và journal cũ đang giữ, kiểm cả kết quả truy vấn reset hợp lệ. Đối chứng query trước intent và journal mới sau reset. [Query Owner](../../apps/manager/config_owner.cpp) · [Journal RAM](../../libs/storage/src/file_config_store.cpp) |
| **R19 · P2** | Retry trực tiếp trong khoảng backoff có thể gọi `start_reset_work()` và reconcile ra marker `completed`. Callback participant và fence được xử lý, nhưng chỉ nhánh timer tại `pump_reset()` đặt lại `status.reset`. Exact retry có thể trả `reset_completed` trong khi view Owner vẫn công bố `blocked`. | Dùng chung bước cập nhật trạng thái đã reconcile cho timer và request trực tiếp, trước khi publish view hoặc complete handle. Test lỗi sync sau replace marker cuối rồi exact retry trước timer. Kiểm outcome, phase của view, version/epoch và số thông báo terminal. Kiểm thêm trường hợp reconcile xác định intent chưa được ghi rồi request bị từ chối, để view trở về phase phù hợp với lần reset đã xác minh. [Retry trực tiếp và timer](../../apps/manager/config_owner.cpp) |

### Tối ưu đề xuất

1. **O6 · Mở lại journal với một lần đọc active snapshot.** `recover_journal()` kiểm active của intent, sau đó `open()` đọc lại cùng snapshot của selected binding. Chỉ tái dùng snapshot đã xác minh trong lần reopen đó nếu binding, epoch và full Ref khớp sau reconcile. Giữ checks của manifest và operation fingerprint, thứ tự sync, kiểm confirmed/pin và fail-closed khi đổi Ref. Hồi quy hiện tại đếm hai lần đọc manifest đích. Phép đo và hồi quy đề xuất kiểm giảm còn một. [Recovery và open](../../libs/storage/src/file_config_store.cpp) · [Bài đếm đọc manifest](../../tests/unit/storage/file_config_store_test.cpp)
2. **O7 · Ghi trực tiếp reset marker đã encode.** `persist_reset()` encode record, parse lại kết quả rồi gọi `atomic()` để serialize thêm một lượt. Cho atomic writer nhận byte đã encode từ reset codec, giữ cap, guard trước rename, marker canonical và outcome sau lỗi ghi. Kiểm golden byte và ghi số lượt encode/parse trên một reset hoàn chỉnh. [Reset marker](../../libs/storage/src/file_config_store.cpp)

### Phạm vi và checkpoint đề xuất

- **R17–R19** tập trung vào `libs/storage/src/file_config_store.cpp` và `apps/manager/config_owner.cpp`. Test mục tiêu ở `tests/unit/storage/config_reset_test.cpp` và `tests/unit/manager/factory_reset_test.cpp`. Cập nhật technical reset, store và Owner theo hành vi đã triển khai.
- **O6–O7** chỉ đổi đường mở và ghi metadata nội bộ của file store, với regression ở `tests/unit/storage/`. Kiểm số lần đọc hoặc encode trước/sau rồi mới quyết định giữ tối ưu.
- Metadata format 1–3, reset protocol 1 và wire IPC v1 tiếp tục đọc dữ liệu hợp lệ. Các gate hẹp hơn giữ trạng thái pending đúng khi durability chưa xác nhận, chặn journal site cũ sau intent và đưa view về đúng kết quả reconcile. Phạm vi này dùng dữ liệu hiện hành và không cần migration.
- CP0 kiểm trực tiếp các fault-path mới, reuse test ngoài phạm vi. CP1 kiểm nhóm `file_storage`/`config_owner`, ASan/UBSan theo thay đổi parser hoặc dữ liệu và TSan cho retry/publication. CP2 kiểm process reset/restart, Manager IPC status và snapshot/golden. Test lỗi sync trên host kiểm đường xử lý và thứ tự checkpoint, còn mất điện eMMC cần evidence trên target.

Người dùng đã **duyệt** R17–R19/O6–O7 ngày 26/11/2026. Hành vi triển khai ghi tại [technical store](file-config-store.md), [factory reset](factory-reset.md) và [ConfigOwner](config-owner.md).

### Số đếm O6–O7

- **O6.** Manifest của active snapshot khi reconcile intent được đọc **hai lần → một lần**. Bài fault test xác nhận cả nhánh active cũ và active mới đọc đúng một lần. Một ca riêng đổi selected binding sau khi ghi terminal journal và xác nhận store trả `recovery_required`.
- **O7.** Fixture reset hoàn chỉnh đếm **tám lần ghi `reset-state.json`**. Byte trong cả tám marker khớp canonical codec. Đường ghi bỏ một lần parse lại và một lần serialize lại cho mỗi marker, tương ứng **tám lượt parse và tám lượt serialize dư** trên fixture. Số đếm này áp dụng cho đường ghi marker, còn recovery tiếp tục đọc và kiểm dữ liệu persistent.

### Checkpoint triển khai

| Lượt native | Kết quả | Phạm vi |
| --- | ---: | --- |
| Debug CP0 | 11/11 | Chín ca mới và hai ca reopen đếm manifest. |
| Debug CP2 | 206/206 trong 27,47 s | `file_storage`, `config_owner`, `manager_config`, gồm process reset/restart và golden Manager. |
| Runtime golden descriptor | 1/1 | Đối chiếu descriptor của Runtime IPC với fixture. |
| ASan/UBSan | 17/17 | Lỗi cleanup, retry/publication, journal và golden/reset marker. |
| TSan | 30/30 | 29 ca Owner reset và một ca Manager IPC fence qua factory reset. |

Fault test chặn tiến phase khi parent sync lỗi hai lượt và kiểm sync đủ trước cả marker `cleaning` lẫn `completed`. Hai descriptor IPC khớp SHA-256 của mục 10. Log, JUnit và 207 source input tại `build/evidence/pl06-review3/`. Kết quả mô tả native WSL. Độ bền sau mất điện eMMC cần kiểm ở checkpoint trên board.
