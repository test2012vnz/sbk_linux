# OTA U2.1: journal boot trial

## Vai trò và interface

`sbk::edge::update_state` triển khai TrialJournal qua platform DurableFiles, một serial owner và root private riêng của update-agent. Không dùng FileConfigStore/catalog của Manager, không thêm SQLite. Root Linux phải absolute/canonical, euid owned0700, owner.lock0600 với flock độc quyền; platform từ chối symlink/hardlink/unsafe ancestor/root hoặc lock inode bị thay. Journal không mở block device hoặc sửa config/archive/credential của service khác.

Public header `include/sbk_edge/update/trial_journal.hpp` có open/reconcile/initialize/begin/transition/state/current. Snapshot immutable gồm revision uint64 và optional TrialRecord; idle revision0 có trial=null. Active record chứa binding/policy/origin ClockPair từ U1, phase và operation ID16 byte. Không có health proof, observed stable window, eligible flag hoặc lệnh control trong record. Reopen phải tạo health gate mới, giữ begin/deadline origin cũ và tích lũy probation mới; không lấy process restart time làm deadline mới.

Result mặc định recovery_required, không tự mang nghĩa empty/loaded/saved. Mutator bị fence trả not_open, chỉ open/reconcile được đọc kiểm lại trước action tiếp theo.

| Thao tác | Điều kiện và kết quả |
| --- | --- |
| open/reconcile | Đọc authoritative current, kiểm format/checksum/typed fields, sync directory rồi publish snapshot; không tự initialize |
| initialize | Tường minh ở bootstrap root empty, ghi idle revision0 durable; retry exact idle không ghi lại |
| begin | CAS full snapshot từ idle hoặc terminal confirmed/rolled_back sang job mới; active trial chỉ exact retry, không đổi boot/binding/policy/origin |
| transition | CAS full snapshot, phase/operation đúng bảng; exact immediate retry idempotent, stale request sau phase tiếp theo conflict |
| current | shared_ptr const chỉ có khi ready; fenced/recovery trả null, snapshot consumer đã pin vẫn là giá trị cũ, không là quyền ghi |
| inspect(expected, window) | Read-only trên cùng serial owner: exact full-snapshot CAS và đọc kiểm actual current; metadata/hash có thời hạn, không reconcile hoặc cấp quyền cài |

Begin job mới từ terminal yêu cầu job ID khác. Journal giữ một trial hiện tại, không là lịch sử audit/last-good catalog hoặc replay log vô hạn. Config/data digest được trusted prepare owner cấp; chữ ký/ABI/layout/schema/rollback pairing và current boot context do updater/backend kiểm ở bước tích hợp, journal không tự cấp authority từ JSON.

## State machine

```mermaid
stateDiagram-v2
    [*] --> Idle: explicit initialize
    Idle --> Trial: begin + CAS
    Trial --> ConfirmIntent: operation C
    ConfirmIntent --> Confirmed: same operation C
    Trial --> RollbackIntent: operation R
    ConfirmIntent --> RollbackIntent: new operation R
    Confirmed --> RollbackIntent: new operation R
    RollbackIntent --> RolledBack: same operation R
    Confirmed --> Trial: new job + CAS
    RolledBack --> Trial: new job + CAS
```

Phase trial dùng operation zero, mọi phase khác cần ID khác zero. Rollback intent phải dùng ID khác operation trước. Intent chỉ là ý định đã lưu; phase confirmed/rolled_back chỉ là receipt trusted owner yêu cầu ghi, không tự chứng minh mark-good/rollback vật lý đã xảy ra. U2.2 sẽ query/revalidate backend trước khi ghi receipt và reconcile ACK bị mất, không tự suy thành công từ phase intent.

## Format, quota và tuổi thọ storage

Chỉ ba tên được phép trong root: owner.lock, trial-state.json và trial-state.next; unknown file/directory/unsafe object làm fail closed, không tự xóa. Hai record mỗi file≤8192 bytes, lock rỗng; không đặt gói OTA hoặc log vào root này. Mặc định giữ free-space floor64KiB ngoài encoded write, configurable bằng TrialJournalLimits với kiểm cộng không overflow. Đây là preflight application threshold, không là quota/reservation filesystem hay bảo đảm storage không đầy sau check.

Envelope format=`sbk.edge.ota-trial`, format_version integer1, payload và sha256 của canonical JSON payload. Payload có revision decimal string canonical và trial null/object. IDs/digests lowercase hex exact length; attempt/slot/clock/policy theo U1. Parser từ chối unknown/missing fields, duplicate key, integer giả dạng bool/float, revision không canonical/overflow, JSON sâu hơn8 và checksum sai. Future format không được đọc như version1. SHA-256 dùng phát hiện sai hỏng, không thay signature release hoặc chống người có quyền sửa journal và checksum.

Không ghi mỗi heartbeat/health sample. Chỉ ghi bootstrap/job/phase, exact retry đọc kiểm current nhưng không rewrite. Encoder/snapshot allocation hoàn tất trước mutation; ghi full temp qua write_new (file sync và checked close), atomic replace rồi directory sync/check root mới publish snapshot và trả saved. Begin/phase thay đổi tăng revision; UINT64_MAX vẫn đọc được nhưng không thể cấp revision mới. Equality mới của TrialPolicy/ClockPair phục vụ CAS typed; không đổi field hoặc behavior health U1.

## Lỗi và recovery

Lỗi sau attempt rename trả commit_indeterminate; lỗi tạo temp cũng fence writer đến reconcile. current() và result.snapshot null khi fenced; không dùng trạng thái cũ để gọi backend. Capacity preflight chưa mutation có thể giữ snapshot durable trước đó. Không có callback hoặc I/O dưới state lock; module không tạo worker, không thread-safe/reentrant, caller phải serialize.

| Disk state khi open | Hành vi |
| --- | --- |
| Không current/temp | empty/uninitialized, chưa ready; chỉ provisioner/job admission tường minh được initialize, updater không tự thay journal mất bằng default |
| Chỉ orphan idle revision0 hợp lệ | Xóa temp riêng rồi sync, trả empty; chưa có job, không promote |
| Current hợp lệ + temp bounded regular | Sync current directory, bỏ temp chưa commit, sync lại; giữ phase/origin/revision current |
| Current sai checksum/type/version hoặc unsafe object | recovery_required, không overwrite current hoặc promote temp |
| Thiếu current + temp active | recovery_required, giữ temp để owner/backend đối chiếu; không mặc định trial hoặc confirm |
| Known owner mất current hoặc đọc bản cũ/foreign hợp lệ | Reject theo bản last-verified/pending đang giữ, không rewind state; sau interrupted publish chỉ chấp nhận exact old hoặc exact proposed target |

Open/reconcile của owner còn sống nhớ last-verified snapshot và exact pending publication. Owner mới sau process crash chỉ tin dữ liệu hiện hữu đã parse/sync, chưa biết trạng thái backend thực; binding/boot/deadline admission và phát hiện journal mất phải được trusted orchestrator/backend xác minh trước action. Không có anti-rollback counter phần cứng hoặc authenticity guarantee cho kẻ có quyền root/storage.

Nếu lần bootstrap đầu bị ngắt giữa partial write và chưa có current, temp không parse được sẽ recovery_required. Journal không tự xóa dữ liệu chưa biết để đạt empty; production provisioning cần atomic directory initialization hoặc authority recovery kiểm Backend. SIGKILL test ở boundary sau full write/rename không chứng minh mọi sector/file-system power-cut window.

## Kiểm thử và giới hạn

U2.2A bổ sung next_attempt tường minh, chỉ từ trial/confirm_intent: cùng job/release/slot/hardware/config/data, attempt đúng+1≤32 và boot ID khác. Giữ policy, origin thuộc boot mới; owner phải verify Backend admission/max-attempts trước gọi. Retry exact idempotent, clear operation cũ, không thay layout JSON v1. Generic begin vẫn không đổi active binding; process resume không dùng nhánh này để kéo dài deadline. [Confirmation owner](ota-confirmation-owner.md).

Build target sbk-edge-ota-journal-tests và sbk-edge-ota-trial-tests; `ctest --test-dir NATIVE_BUILD -R '^TrialJournal|^OtaTrialHealth' --output-on-failure`. Cases gồm CAS/retry/phase/operation, active job/origin fence, malformed/deep/duplicate/oversize, reserve/no-space, UINT64_MAX, root/lock/symlink/hardlink, lỗi trước/sau write/rename/dir sync và exception sau rename. Fork/SIGKILL kiểm process crash trước/sau rename; không là eMMC power-cut hoặc RAUC A/B boot pass. Reuse DurableFiles platform fault seam, thêm regression khi review phát hiện cached replay/missing state.

CP0/CP1 kết quả thực chạy ghi trong plan/SESSION/evidence; ASan/UBSan subset và ARM64 compile trước bàn giao. Module single-owner chưa cần TSan riêng. Actual supervisor→confirmation owner/backend→journal, signed bundle admission, slot write, migration và QEMU OTA boot/rollback sẽ kiểm ở các bước tích hợp sau. RAM mục tiêu256MiB/hai Ethernet WAN/LAN, tunnel/board thật hoãn.

Checkpoint source cuối: Debug38/38 gồm25 OTA và13 platform boundary, ASan/UBSan25/25, ARM64 Release library build đạt. [Evidence, regression trước sửa và giới hạn](ota-trial-journal-plan.md#cp0cp1-đã-chạy). U2.1 chưa làm Runtime/Connector link thêm dependency hoặc thay wire/config/archive schema.

## C4B1: đọc kiểm actual updater journal

`TrialJournal::inspect(expected, UpdateWindow)` lấy metadata từ journal đang được
updater owner mở, không mở writer/lock thứ hai. Chỉ ready, exact full-snapshot CAS
và original operation window≤500ms được đọc. Root/shape/current/checksum/format và
typed value được đối chiếu lại trên đĩa; actual old/foreign value dù checksum hợp lệ
không được thay current đang biết. Tạm tồn tại trial-state.next làm fence, không
cleanup/reconcile để biến một inspection thành thao tác ghi. Empty/unopened/fenced
không trả observation và không initialize hoặc phục hồi default.

`TrialJournalInspection` có outcome/file_error và optional observation. Khi thành
công, observation gồm format_version1, **SHA256 raw record vừa đọc**, immutable
snapshot, sampled ClockPair và valid_until_ms là deadline monotonic nguyên gốc.
Whitespace khác có thể đổi raw digest nhưng typed revision vẫn giữ. Không hash lại
JSON dump thay cho raw content, không sửa record, revision hoặc phase. Window_closed
là enum append sau các outcome hiện hữu, không renumber persisted/legacy values.

`UpdateWindow::sample()` trả chính ClockPair đã qua cùng validation với live();
live() delegate vào sample, kiểm cancellation cả trước/sau clock callback. Inspection
giữ sample trước I/O và đối chiếu sample sau I/O với cả issued lẫn sample trước:
không lùi monotonic/boottime, không đổi offset quá suspend tolerance, không vượt
deadline hoặc kéo dài window. Regression đã tái hiện trường hợp1010→1005ms hoặc
offset104→96ms đều còn trong original window nhưng không liên tục qua read; bản
kiểm riêng với issued từng xuất observation và đã được sửa. Expiry/cancel/clock
discontinuity không fence journal khỏe; I/O/unsafe/corrupt dùng fence hiện hữu.
Deadline giới hạn việc chấp nhận kết quả, không bảo đảm ngắt kernel I/O đang bị treo.

Không tạo thread, queue, cache hoặc write/sync/cleanup. Root private/serial-owner
và rootfd/FD safety vẫn do DurableFiles bảo vệ; hash phát hiện content, không chống
root/storage attacker. Observation là point-in-time, **không physical pin hoặc
stable branch/store lineage**; consumer phải giữ lifetime và revalidate CAS trước
prepare/effect. Journal source riêng này chưa là complete updater-owned inventory.
C4B2 đã [ghép với LAB backend/admission và Manager/Connector/startup receipts](ota-source-catalog.md)
qua cùng serial updater, một IPC client và original window≤500ms. Actual control/
retained files, persisted startup và protected update-platform/installed records
vẫn cần actual-target owner, không được suy từ partial active metadata.

Development executable thêm stdin `storage-status`, event `update_storage` và
input_sequence đúng request. Chỉ report boot, ready/outcome/file_error, format/
revision/raw SHA/sample/deadline; không export toàn bộ TrialBinding hoặc health.
Trước khi health làm enroll/resume owner, report unavailable và không tạo journal;
process restart cũng phải resume trước khi có actual sample. Mất current sau ready
không được dựng lại từ cached owner snapshot. `catalog_complete:false` và
`install_authority:false` luôn giữ; input_sequence không thay producer instance,
durable lineage hoặc provenance kiểm chéo process. Catalog IPC modes chưa tự mở
journal của process khác, production updater/admission chưa được tạo bởi command này.

CP0 đầu inspection14+journal17+confirmation24+file-backend13 và process9 đạt; review
bổ sung clock-continuity regression đỏ cùng missing current/future format/unknown
entry tests, tổng inspection18. [Checkpoint cuối](../../build/evidence/ota-c4b1-journal-inspection/verification.json)
khóa553 source inputs SHA`d416f06444a4d65600a35e2edb3f1a023d8486d6151a917692e0da89669ffa37`:
**inspection18+journal17+confirmation24+file-backend13+verifier21 mỗi Debug/strict
ASan-UBSan** đạt; mỗi variant native có process1 CTest/9 Python cases và hai bundle
positive ký thật legacy/storage đạt sau rebuild. ARM64 Release inspection18 đạt qua
QEMU user-mode Cortex-A53; updater executable và signature probe ARM compile đạt.
Đây chưa là guest/QEMU256MiB test của source mới, full P0/TSan hoặc A/B/HIL.

Collector kiểm source trước-sau, compile flags, binary SHA/ELF, red copied source
và delta đúng continuity fix; red manifest dựng sau run được ghi rõ reconstructed.
Mọi job/collector terminal và freeze đã nhả. Theo yêu cầu mới, các bước contributor/
projection/backend/startup tiếp theo được gom thành đợt trước build/test, không
lặp matrix cho mỗi component con. [Chính sách checkpoint](testing-checkpoints.md#gom-triển-khai-theo-đợt-trước-build-và-test).
