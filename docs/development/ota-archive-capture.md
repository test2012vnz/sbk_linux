# Capture metadata trên serial worker IEC104

Ngày 01/12/2026, C3B1 theo [kế hoạch archive catalog](ota-archive-catalog-plan.md#c3b1-trước-sửa-source-serial-worker-capture). Đây là foundation cho Connector publication qua Manager IPC. Chưa có message/role hoặc updater archive reader được bật bởi bước này.

## API và dữ liệu

`EvnArchiveWorker::Config.catalog_producer` là ID 16 byte do app adapter cung cấp. Zero mặc định tắt capture, giữ caller cũ; sampler disabled không tạo pimpl/credit allocation hoặc khóa queue mỗi vòng worker. App bật chức năng phải cung cấp producer ID mới cho mỗi instance worker, tách với persisted branch của DB. Protocol không tự gọi Linux entropy hoặc đọc hardware config.

`inspect_catalog(ArchiveCatalogRequest)` thread-safe với các caller khi owner còn sống. Request có steady deadline, stop token và optional expected branch. Deadline quá 500 ms hoặc expected branch toàn zero trả invalid; đã hết hạn/cancel trả expired. Rejection không cấp future. Accepted submission có future completion; thả future không đợi worker.

Thành công trả shared pointer tới `ArchiveCatalogSample` immutable gồm producer, sequence, sampled_at, valid_until, station identity/CA, physical data schema version và optional persisted lineage. `valid_until` giữ đúng deadline request gốc; timestamp lấy **trên worker trước read SQLite**, không phải thời gian socket nhận. Worker gọi `store.lineage()` thật, không lấy `Report.lineage` cache để đáp metadata. Metadata legacy absent vẫn là explicit legacy-unverified; consumer phải chặn completeness phù hợp, không tự adopt. Không đưa cursor, số record hoặc time-quality generation vào schema lineage.

Sequence là counter riêng của worker, tăng khi tạo sample, không đổi store revision và không wrap; khi hết counter trả sequence_exhausted. Gaps có thể có nếu sample vừa tạo bị expiry/close chặn trước delivery. Expected branch lệch hoặc DB legacy khi caller yêu cầu branch cụ thể trả conflict. SQL read lỗi trả storage_error, allocation thất bại trả capacity; không đổi lỗi thành cached success.

Sample không là install authority, maintenance, lease hoặc physical generation pin. Portable sampler không tự phát hiện Linux suspend/time-namespace change; IPC adapter phải giữ ClockGuard/MONOTONIC–BOOTTIME/provenance checks khi publish/read, và phải kiểm `valid_until` trước dùng. Thời hạn future là ngân sách hợp tác, không bảo đảm preempt được kernel I/O hay callback đang kẹt.

## Giới hạn, ownership và lifecycle

Một ngân sách **bốn credit tổng cộng** cho pending, in-flight và sample đã completed còn được consumer/future giữ. Array queue bốn slot, không deque tăng không giới hạn. Hết credit trả busy trước khi tạo promise/future/job. Credit thuộc shared state nhỏ độc lập, không kéo lifetime worker/thread/SQLite; sample có thể sống sau destruction mà không giữ DB handle. Consumer giữ bốn mẫu phải thả ít nhất một để lấy mẫu tiếp.

Queue lock chỉ bảo vệ submit/pop/close và linearization completion. SQLite, UTC callback, job/sample allocation và drain pending đều ngoài lock. Completion dùng `std::promise` đã tạo; `std::future` không chạy inline continuation của người dùng. Immutable sample và atomic credits cho phép nhiều caller; store và sequence chỉ serial worker truy cập. Mỗi vòng service tối đa một read sau các việc capture/replay hiện có, không tạo thread, listener hoặc store owner mới.

Controller-thread `stop()` đóng sampler, hoàn thành pending unavailable/expired, request stop và join worker. Có thể race với inspect/report, không gọi stop/destruction đồng thời từ nhiều controller hoặc từ chính worker. Callback/I/O đã kẹt có thể làm join chờ, nhưng pending future được đóng trước join. Stop giữ DB lock tới khi object bị hủy; không nhận stop là đã release physical store. Kết quả đã linearize trước close vẫn là point-in-time sample cũ và không tự biến thành authority sau owner stop.

RAII destructor gọi stop. Lỗi ném từ worker callback/I/O allocation được catch ở biên thread, tăng faults và đóng sampler thay vì `std::terminate`. Running flag atomic tắt capture_due khi thread đã thoát; không dựa vào `jthread::joinable()` như bằng chứng worker còn khỏe. Không có adoption khi worker đang chạy, không persistent migration hoặc thay semantics replay ACK/retention/quota.

## Pending telemetry capture và backpressure

Một producer/controller thread gọi `capture_due` rồi `capture`; worker là consumer
duy nhất của mailbox một sample. Khi mailbox vẫn có sample chưa tiêu thụ,
`capture_due` trả false kể cả đã qua cadence. Main loop hoãn capture tới khi worker
lấy sample ra; không ghi đè sample đã capture khi worker bị treo hoặc vừa SIGCONT.
Sau consume, gate lại xét cadence gốc bình thường; không thêm buffer/thread/credit
hoặc replay các timeslot đã lỡ trong thời gian process dừng. Timestamp/quality vẫn
lấy tại capture thật, không tạo GOOD/UTC cho khoảng đã bỏ qua.

`capture_due/capture` là API một producer, không thành concurrent multi-producer.
Direct `capture` bỏ qua gate vẫn giữ overflow diagnostic hiện có; không clear
cumulative faults hoặc biến full DB/I/O lỗi thành healthy. Batch/quota/retention,
replay cursor/ACK và catalog deadline500ms không đổi.

Regression deterministic giữ UTC callback trên worker, producer vẫn chạy, đặt
sample1,25 rồi thử vòng capture đến hạn. Bản cũ báo due, overwrite thành2,5, fault1
và SQLite reopen xác nhận mất sample đầu. Guard pending mailbox được thêm sau red
test; kết quả component/sanitizer/process ghi trong evidence checkpoint mới khi
chạy xong. R3 gateway hai boot với diagnostics đã pass trên binary cũ, nhưng không
tái hiện r2 archive health fault; không coi logging là fix hoặc quy chắc r2 cho
mailbox khi thiếu counter r2. Thay đổi này sửa lỗi mất pending sample đã có proof
riêng; gateway/guest cần build lại trước gắn evidence cho header mới.

CP0 sau guard đạt11/11 worker. CP1 frozen source548
SHAcdbd8d5020322088569c9de415a8351799b180ca6e19992921445c38e1cf0e9b:
**11/11 worker +12/12 bridge mỗi Debug, strict ASan/UBSan, Clang19 TSan và ARM64
user-mode Cortex-A53** đạt. Connector process subset ba CTest (archive catalog,
Connector standalone/IPC) mỗi Debug/ASan đạt; actual native gateway1/1 đạt102,07s
(CTest102,14s), fault/quota counters0 trong các pha OTA. Không lặp store/wire matrix
cho schema/library không đổi. Full Debug và QEMU r4 source mới đã bắt đầu, chưa
ghi final pass; source freeze giữ tới khi mọi job terminal. Red/cp0/CP1 logs ở
`build/evidence/ota-u3c3b4-archive-backpressure/`; final collector cần kiểm artifact/
source/guest/package/hash trước chốt. Không lấy R3 observation hoặc native snapshot
trước guard làm evidence code mới.

Chốt CP2 source548/CDBD ở trên: full Debug1278 pass/1 optional VPN process skip/0
fail trên1279 (412,36s), inventory có regression mới; QEMU r4 rebuilt đạt hai boot/
19pha RAM256MiB/hai Ethernet WAN/LAN, mọi archive observation fault0/quota=false.
Collector đã kiểm source trước/sau, flags/artifact hashes/descriptors, full inventory,
package/export/boot/provenance; mọi job terminal/reaped và đã nhả freeze.
[Verification](../../build/evidence/ota-u3c3b4-archive-backpressure/verification.json)
giữ red failure/header reconstruction đúng SHA frozen R3, không gọi reconstructed
manifest là pre-pinned. [Composition và memory](ota-time-policy-catalog-ipc.md#chốt-composition-t3d-sau-backpressure-fix)
ghi riêng R1/R2/R3/R4 và giới hạn actual target/read floors/prepare/real A/B. Metadata
catalog không tăng authority do guard này; không mới HIL/tunnel/CI/commit/push.

## Checkpoint

CP0/CP1 Debug ban đầu: 10/10 sampler tests đạt, store lineage regression 17/17 và hai Connector process tests đạt ở build trước review validity field. Tests gồm timestamp/CAS/legacy, invalid/expired/cancel/disabled/failed, bốn held credits, stalled worker không trả diagnostic cache, future abandoned, stop, callback throw, sample lifetime/restart và 16 caller cùng tranh bốn credit. Review thay sleep đợi abandoned credit bằng FIFO barrier, kiểm disabled owner thật sự khỏe và giữ deadline gốc trong sample.

CP1 source cuối: Debug, strict ASan/UBSan và Clang19 TSan mỗi loại **10/10 capture + 17/17 store regression** đạt. Debug và ASan mỗi loại hai Connector process tests đạt. Store-test binary cả ba build có SHA giữ nguyên so C3A: thêm sampler không kéo object mới vào executable chỉ dùng store; result regression vẫn được giữ riêng. ARM64 Release Connector/lab consumer/capture tests compile/link, QEMU user-mode `-cpu cortex-a53` đạt 10/10. Không suy user-mode pass thành full-system guest/RAM256MiB hoặc board/HIL.

Evidence [verification.json](../../build/evidence/ota-u3c3b1-archive-capture/verification.json): 528 source inputs, manifest SHA `90df338b748c49f7c2bc99bcae718990f600982d5ff39a0bc571acaa1f19c67b`, compiled flags và binary hashes của bốn build. Mọi build/test/collector đã terminal và thu kết quả; source freeze đã nhả. Chỉ kiểm nội dung/link/diff sau cập nhật Markdown, không chạy lại test vì tài liệu.

Không lặp full-system QEMU C3A vì API mới chưa bật trong app; C3B2 executable/IPC mới gom gateway/QEMU và full Debug khi tích hợp catalog ổn định. [Lineage DB và compatibility đã kiểm ở C3A](ota-archive-lineage.md) là checkpoint lịch sử, không thay evidence code mới. Foundation này không nhận chốt archive publication hoặc whole catalog/admission.

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-iec104-archive-catalog-tests sbk-edge-connector sbk-edge-ct01-site-power-lab -j2
"$LINUX_BUILD/tests/sbk-edge-iec104-archive-catalog-tests"
```

Chưa commit/push/CI mới. Required time-policy/actual target/current-fallback/read floors/prepare/job và real boot A/B vẫn mở; giữ RAM 256 MiB/hai Ethernet WAN/LAN, tunnel/board để sau.
