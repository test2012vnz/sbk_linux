# OTA U2.2A: confirmation owner và Backend

Ngày01/12/2026. Phần A nối U1 health gate với U2.1 journal và UpdateBackend interface. Checkpoint A chưa có service adapter/QEMU; phần B sau đó đã nối [service proof](ota-service-health.md) và [updater/file Backend](ota-file-backend.md), có CP2/QEMU riêng bên dưới. Chưa có RAUC adapter, downloader, install/activate slot hoặc production updater executable.

## Ownership và trust

ConfirmationOwner là serial owner, borrow journal/Backend/clock/ID provider có lifetime dài hơn nó; không worker/state lock/network endpoint. Adapter không được reenter owner. Report trả immutable journal snapshot và assessment có expiry; report() là giá trị lần xử lý gần nhất, không là permit còn hiệu lực.

UpdateBackend hiện là boot-action subset inspect/confirm/request_rollback, sẽ mở rộng cùng pipeline install. BackendObservation có admitted binding/policy/origin/max_attempts, current_boot, phase, operation và original sampled_ms. Default unavailable/unadmitted, BackendAction default indeterminate. Backend phải chứng minh actual image/data/profile và rollback pairing qua trusted platform/catalog, không lấy admitted=true từ JSON caller. Fake Backend unit chỉ mô phỏng contract, không chứng minh boot thật.

Receipt giữ original trial binding kể cả sau reboot. Confirmed receipt cần operation khớp intent; rolled_back receipt còn cần current boot khác boot trial và Backend đã verify fallback pairing. Boot ID mới tự nó không là receipt. Inspect phải sample trong chính UpdateWindow hiện tại; sample trước issued hoặc tương lai bị từ chối. Policy/binding/clock/attempt/phase đều kiểm closed bounds.

C3B bổ sung Backend not_applied6/Core not_applied8 cho exact confirm_intent/op
cùng boot và rollback_permitted=false. Đây là terminal không thành công, do Root
outcome durable xác nhận; request journal1 giữ intent2, không ghi confirmed giả.
Core latch terminal theo đầy đủ binding/policy/begin/operation trong phiên, không
để health input/backoff dựng lại gate hoặc làm status lùi. Backend regression về
trial/confirmed sau terminal bị fence context mismatch, không regrant. Resume
process phải đọc Root outcome lại; explicit next boot/attempt admission vẫn theo
API riêng. [Contract, publication và compatibility](ota-no-effect-recovery.md).

## Window và health

UpdateClock trả optional MONOTONIC/BOOTTIME milliseconds. Missing/invalid clock chặn action; owner latch clock regression trong phiên, kernel reboot tạo owner/clock epoch mới. UpdateWindow có issued/deadline/cancellation và BOOTTIME offset guard, deadline exclusive. Backend/ID adapter phải kiểm live ngay trước effect. Đây là cooperative contract, chưa là chứng nhận driver/RAUC hard realtime/HIL.

U1 valid_until_ms=min(job deadline, original sample+max_age, last receive+max_gap), zero khi chưa eligible. Backend call còn bị cap operation_budget_ms mặc định500ms. Không reset tuổi proof theo lúc nhận/inspect. Deadline không dùng UTC; require_time=false chỉ bỏ health time requirement đã được deployment admit, không bỏ signature/TLS/freshness/context.

Options mặc định budget500ms, backoff500ms, tối đa4 confirm và4 rollback dispatch mỗi phiên. Retry cùng operation ID; counter không reset khi resume cùng owner/context. Restart process với trial chưa có terminal proof phải full probation mới, giữ origin/deadline từ journal. Backoff sau attempt/exception; mọi ACK đều phải inspect receipt/outcome trước terminal phase. Pending có thể queued hoặc outcome chưa verify, không replay hay ghi đè bằng rollback mù.

## Flow và recovery

```mermaid
flowchart TD
    A[Load hoặc enroll admitted trial] --> B[Health đủ probation và còn hạn]
    B --> C[Inspect context]
    C --> D[Persist confirm intent]
    D --> E[Inspect và evaluate expiry sau I/O]
    E --> F[Backend confirm với deadline]
    F --> G[Inspect exact receipt]
    G --> H[Persist confirmed]
    G --> I[Pending hoặc unknown: query có backoff]
```

- resume không tự initialize journal mất/corrupt. enroll(provision_empty=true) dành cho bootstrap/admission tường minh: Backend trial admitted, current_boot=trial.boot và origin/deadline hợp lệ. Không dùng thời điểm restart làm origin.
- Observe/tick update gate trong RAM. Eligible → tạo ID có deadline → lưu intent durable → inspect/evaluate lại. Storage indeterminate/fence, proof hết hạn, cancellation hoặc context đổi không được confirm.
- Intent được CAS/no_change verify trước retry, không rewrite mỗi heartbeat. Backend idempotent theo full binding+operation, kiểm exact context/window trước effect.
- Lost ACK sau effect/journal rename: resume/query receipt rồi ghi terminal truth, không replay health cũ hoặc confirm lần hai. Receipt có thể verify sau expiry cho effect xảy ra hợp lệ trước đó; đó là reconcile, không cấp permit mới.
- Deadline/clock gate rejected có thể yêu cầu rollback khi Backend admit fallback. Persist rollback_intent trước request; accepted chỉ là requested/pending. Chỉ verified fallback boot receipt mới rolled_back. Confirm pending phải resolve trước, không đổi operation mù.
- Rollback đến trong cooldown vẫn lưu intent, chờ tick sau backoff, không đánh rơi request. Pending phase giữ khi health degraded, không báo như chưa dispatch.
- Storage lỗi cần resume/reconcile; Backend/ID/clock lỗi clear probation, giữ origin/retry budget. Snapshot null khi storage fence; snapshot cũ không là quyền action.

## Boot attempt mới

Journal next_attempt và owner admit_next_attempt là API riêng, không begin/initialize. Chỉ trial/confirm_intent, cùng job/release/slot/hardware/config/data, attempt đúng+1 và boot ID khác; policy giữ nguyên, origin thuộc boot mới. Backend phải admit trong max_attempts1–32, current boot khớp binding và phase trial. Generic resume thấy context khác fail closed, không đổi binding để làm vừa proof. Retry API idempotent, clear operation cũ và bắt full probation boot mới; record JSON v1 giữ layout.

## Kiểm thử và giới hạn

Build sbk-edge-ota-confirmation-tests/sbk-edge-ota-journal-tests/sbk-edge-ota-trial-tests; `ctest --test-dir NATIVE_BUILD -R '^ConfirmationTest|^UpdateWindow|^TrialJournal|^OtaTrialHealth' --output-on-failure`. Cases kiểm durable-before-effect, expiry trong I/O/tại Backend, wrong context/receipt, no-space/indeterminate, lost ACK, pending, cancellation/regression, retry/backoff, rollback receipt và boot retry. Files thật chỉ temporary root; effects là unit model.

Review có regression trước sửa cho pending phase và rollback request bị rơi trong backoff. Kết quả A ở plan/SESSION/evidence; CP1 ASan/UBSan và ARM64 compile, không TSan riêng khi chưa có worker. Phần B tiếp theo kiểm health snapshot thật, typed scope nguồn, package và QEMU256MiB/hai Ethernet; tunnel/board hoãn.

Checkpoint A01/12/2026: source cuối Debug63/63 (50 OTA+13 DurableFiles), ASan/UBSan50/50 halt-on-error và ARM64 Release update_state build đạt. Evidence `build/evidence/ota-u22-confirmation-owner/`; kết quả unit dùng Backend model, không là effect bootloader/RAUC.

Checkpoint B2 CP2: [file Backend evidence](ota-file-backend.md) có native1018 pass/1 skip trên1019, sanitizer focused và QEMU2boot19 pha. Receipt file giữ operation/revision qua process restart/reboot; không gọi confirm lần hai. Đây là scope confirmation development, không là cài image/real A/B. Positive rollback mới boot hiện chỉ có unit model, process kiểm request/pending/same-boot rejection; real fallback/migration pairing còn gate [U3](ota-release-admission-plan.md).
