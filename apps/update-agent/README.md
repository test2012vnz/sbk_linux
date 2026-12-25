# sbk-edge-update-agent

Điều phối OTA job, download/staging, compatibility, maintenance, backend RAUC và health confirmation. Một install owner; Web/Cloud dùng chung job contract. Test backend chỉ thao tác artifact cách ly, tách evidence logic khỏi boot A/B và HIL.

Đã có [health gate](../../docs/development/ota-trial-health.md), [trial journal](../../docs/development/ota-trial-journal.md), [confirmation owner/Backend interface](../../docs/development/ota-confirmation-owner.md), [service health adapter](../../docs/development/ota-service-health.md) và [updater/file Backend development](../../docs/development/ota-file-backend.md). Chưa có production updater executable hoặc RAUC install adapter được nghiệm thu trên board; QEMU LAB boot A/B/Root health có các checkpoint riêng. Tích hợp/test theo [plan](../../docs/development/ota-confirmation-owner-plan.md).

[Root slot readers](../../docs/development/ota-root-slot-readers.md) đọc metadata/
ELF từ actual readonly A/B, kiểm prospective writer floors và inventory dưới cùng
lease trước native health-journal mutation/grant. [C3C2A checkpoint](../../docs/development/ota-root-slot-readers-checkpoint.md)
đã qua QEMU256MiB/two NIC no-effect/resume/fallback/cold và raw audit. Gate sau
install không thay [signed candidate preflight trước inactive write](../../docs/development/ota-root-candidate-reader-plan.md);
legacy/reciprocal/repeated OTA và production admission vẫn còn mở.

[Candidate/activation gate LAB](../../docs/development/ota-root-candidate-readers.md)
đã qua integration QEMU ARM64 R9 với policy3/full bundle binding, sealed bounded reader channel,
readonly signed image, actual writer requirements và fresh installed A/B gate
trước activation. Xem kết quả cài, recovery và fallback trong
[checkpoint C3C2B](../../docs/development/ota-root-candidate-readers-checkpoint.md).

[Staging native](../../docs/development/ota-artifact-staging.md) và [native signature verifier](../../docs/development/ota-native-release-verifier.md) đã có API riêng, chưa nối admission/install job vào executable development cũ. `sbk-edge-ota-reader-sandbox` là helper nội bộ fixed role signature/manifest với FD đã pin, NNP/resource/PDEATHSIG/staging lease; không endpoint hoặc installer. Target/catalog/maintenance/job và real RAUC A/B tiếp tục theo [U3 plan](../../docs/development/ota-release-admission-plan.md).

`sbk-edge-ota-transfer` nhận gói qua HTTPS hoặc từ route upload của Manager
Web và bàn giao một artifact `ready` có định danh, kích thước và SHA-256.
Chữ ký, tương thích, maintenance và quyền cài do các bước downstream kiểm
riêng. Xem [cách bật, cấu hình và kiểm thử RL10](../../docs/development/rl10-ota-transfer-interruption-plan.md#đường-nhận-gói-đã-triển-khai).

## Metadata cấu hình qua Manager IPC (development)

`sbk-edge-update-lab --development-catalog ENDPOINT KEYDIR HARDWARE` đọc hai owner primary/polling qua một Manager Client, cùng deadline≤500ms; stdin pipe nhận `capture`/`quit`. Manager run-config phải bật `catalog_ipc` và peer catalog role riêng. Private vault chỉ thuộc updater; report không có document body/key hoặc install authority. [Technical contract và kiểm thử](../../docs/development/ota-config-catalog-ipc.md#c2c2c-manager-executable-và-updater-typed-client).

`--development-catalog-archive` thêm required archive feature/source qua cùng connection/deadline tổng. Metadata thiếu lineage, hết hạn hoặc không cùng Manager/boot/clock/hardware làm toàn bộ capture thất bại; không trả config-only success. Report giữ `catalog_complete:false` và `install_authority:false`, chưa là admission/maintenance hoặc real A/B. [Contract executable và kiểm thử](../../docs/development/ota-archive-catalog-ipc.md#c3b3-executable-và-typed-reader).

Hai mode trên nhận optional trailing `--require-time-policy`. Manager cần run-config2 với managed `time_store` và `catalog_ipc`; raw time-file không advertise storage feature. Report thêm `requires_time_policy` và metadata `time_policy` riêng, giữ `owners` đúng hai phần tử primary/polling. Tất cả nguồn bắt buộc dùng cùng Client/deadline tổng≤500ms; pending_restart/empty/recovery, feature thiếu hoặc provenance/progress sai làm toàn capture thất bại, không trả partial/cached success. Public client dùng `CatalogRequirements{.archive = true, .time_policy = true}`; overload bool archive cũ giữ nguyên. [Contract T3C](../../docs/development/ota-time-policy-catalog-ipc.md#t3c-executable-và-required-reader).

## Updater-owned journal metadata (development)

Mode riêng `--development-boot-confirmation CHANNEL_FD JOURNAL_ROOT [--enroll]`
nối ConfirmationOwner tới owner Root qua inherited seqpacket, không file effect.
Chỉ chạy không đặc quyền; typed health và journal vẫn thuộc updater, actual
admission/effect/readback thuộc Root. ACK không thay receipt. Native Root/RAUC có
checkpoint C2B2B/C2B3; mode này chưa bật installed/storage catalog. C3B bổ sung
consumer not_applied và response2, resume giữ intent không fake confirmed;
assembler physical no-effect đã đạt C3B2 actual Root/QEMU recovery/fallback,
chưa cross-version rollout hoặc powercut proof. Xem
[contract và trạng thái](../../docs/development/ota-boot-confirmation-channel.md).

Mode `--development-file-backend` nhận thêm stdin `storage-status`, trả event
`update_storage` theo input_sequence. Nó dùng TrialJournal của chính owner, exact
CAS/read kiểm file thực và deadline≤500ms, trả format/revision/raw-record SHA cùng
sample/deadline. Trước health/enroll/resume hoặc khi storage fenced/mất/sai thì không
có observation, không tự initialize/reconcile. Command không ghi revision/phase,
không export binding, vẫn catalog_complete:false/install_authority:false. Đây chưa
là toàn bộ backend/update-platform/installed-state catalog hoặc stable lineage.
[Contract, lỗi và giới hạn](../../docs/development/ota-trial-journal.md#c4b1-đọc-kiểm-actual-updater-journal).

`--catalog-config FILE` trong file-backend mode bật thêm `storage-catalog` trên
cùng updater owner. Nó nối required Manager primary/polling/time/archive với
journal/backend/admission và startup receipts từ local Supervisor input, dùng
original window≤500ms. Report giữ catalog_complete:false/install_authority:false
vì persisted startup, protected target/installed và required-source proof vẫn cần
nguồn riêng. Settings v2 thêm actual Linux/self facts và protected startup-file
equality trong cùng capture window, giữ các cờ authority/completeness false;
xem [runtime sources](../../docs/development/ota-runtime-sources.md).
Settings v3 đọc protected Supervisor publication với PID/birth/executable evidence,
semantic CAS trước/sau capture và kernel pidfd liveness; FIFO không thay producer.
Publication root/path riêng để đặt status ở RAM và giữ config persistent riêng.
Whole installed/boot authority vẫn thiếu; xem [Supervisor source](../../docs/development/ota-supervisor-process.md).
Từ C4C2 mode này yêu cầu negotiated actual inventory của cả ba config
owners, qua cùng Client và deadline tổng. Report control_and_retained_inventory
phân biệt facts đã scan với whole-catalog completeness; formats giữ ranges hoặc
known absence thay vì suy version từ active writer. [Contract](../../docs/development/ota-inventory-ipc.md)
và [luồng, lifecycle](../../docs/development/ota-source-catalog.md).

`manager-catalog` trong mode này đọc metadata qua cùng client/session với collector,
trả event update_manager_catalog. Profile256 giữ một session/principal; fixture
unified không chạy thêm standalone catalog process cùng key. Request vẫn≤500ms,
process restart phải đợi session cũ hết hạn qua retry bounded của caller.
