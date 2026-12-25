# Worker cấu hình thời gian của Manager

## Phạm vi T2B1

`sbk::edge::time_owner` sở hữu đúng một worker cho nguồn thời gian, coordinator và
`TimePolicyStore`. Public header `sbk_edge/manager/time_owner.hpp` nằm trong
namespace `sbk::edge::manager::development`. T2B1 là checkpoint component; T2B2 đã
nối managed startup/provisioning vào executable (vẫn giữ raw API), xem
[deployment](time-policy-deployment.md). IPC catalog thuộc T3. Component này chưa
làm catalog hoàn chỉnh hoặc cấp quyền OTA.

Raw constructor đọc/validate file đồng bộ trước `start`, giữ lỗi duplicate policy
trước khi Manager listen. Raw mode không có persistent ConfigVersion và trả
unsupported cho storage operations. Managed options sở hữu repository, hardware
immutable, expected store/epoch, startup AdmissionLease và optional enrollment
directive. Bootstrap chạy trên worker, chỉ enroll khi store trống có directive.
Store đã có dữ liệu bỏ qua nội dung seed, dùng actual persisted bytes; sai identity,
hardware digest hoặc unsupported/recovery không fallback raw/default.

T2B2 thêm bootstrap.seed_file: path owned, mutually exclusive bytes, chỉ bounded
read trên worker khi thật sự enroll empty store. Store loaded không mở seed, kể
cả seed đã bị xóa. API bytes T2B1 giữ nguyên; [composition](time-policy-deployment.md)
dùng managed outer run-config2 để older Manager không bỏ qua time_store.

## Saved và applied

`TimePolicyStatus` là immutable atomic view, có owner instance, persisted/applied
versions và hash policy đang chạy. Chỉ startup thành công mới ghi applied binding.
Save tạo version mới nhưng giữ coordinator/source cũ, phase pending_restart.
Reconcile xác minh lại persistent store, không tự áp dụng. Worker mới sau restart
load đúng version mới rồi mới thành ready. Nếu chưa có applied binding, phase là
unavailable; getter không tạo tiến triển hoặc authority.

Khi save cần thu hồi generation, worker truyền version đang áp dụng cho
repository giữ trên đĩa. Sau restart, version thực sự được worker mới áp
dụng trở thành mốc bảo vệ. Generation cũ có thể được thu hồi khi không còn
active, confirmed, pin hoặc tham chiếu đã áp dụng.

Save thông thường chỉ thay policy fields. Backend, đường dẫn chronyc, monitor port
và fixture UTC epoch phải giữ nguyên so với nguồn đã áp dụng. Thay source cần
provisioning/update-platform riêng, tránh quyền sửa policy trở thành quyền chọn
executable. Custom observation factory chỉ là lab seam; production dùng adapter
Linux/RTC. Không set giờ, cài daemon hoặc sửa mạng máy phát triển.

## Queue, thời hạn và dừng

Save/reconcile/inspect chia sẻ array queue tối đa4 gồm cả in-flight. Rejected
submission không có future; payload≤8KiB, version/op/context validate trước copy.
Job sở hữu bytes, version, stop_token và shared AdmissionLease; FileOperation guard
chỉ mượn stack của chính worker trong lời gọi repository đồng bộ. File operations
bị clamp≤5s, inspect≤500ms tính từ submission, không gia hạn khi dequeue.
Admission callback chạy ngoài state lock, phải local/bounded/non-reentrant như
contract OwnerAuthority. Kernel I/O đang kẹt không thể bị deadline cưỡng bức ngắt.

Close đóng atomic admission gate trước lock/stop callbacks; terminal đầu tiên
thắng. Queued futures hoàn tất trước join; in-flight kiểm guard và final result.
Worker không publish snapshot/catalog sau close. Stop trong khi source lỗi không
đổi clean stop thành failed; failure đã latch không bị stop xóa. Repository lock
giữ tới owner destruction, không nhường writer chỉ vì worker dừng. Start chỉ một
lần, stop idempotent; controller không gọi stop từ chính worker/source callback.

Mất admission/deadline/cancel sau commit trả indeterminate; capture/mutation bị chặn
cho tới reconcile. Kết quả đó không xác nhận rollback hoặc file chưa đổi.
Nếu dựng status gặp ngoại lệ sau khi đã vào durable mutation, fallback không cấp
phát cũng trả indeterminate và chặn tới reconcile, không trả capacity như trước effect.
Source thời gian cũ có thể còn sampling khi persistent store cần recovery; catalog gate
độc lập với UTC quality. Không tự confirm/GC/unpin để né cap4 generations. Reader
floor/retention/pin authority phải được hoàn thiện trước production.

## Capture và lifetime

Inspect được thực thi trên worker, chỉ khi verified persisted==applied và không
recovery/stop. Sample giữ original steady-clock sampled_at, owner instance và
sequence riêng; optional expected version là CAS. Không lấy status cache để tạo
timestamp, không open/reconcile/fsync trong hot capture. UTC generation đổi theo
quality/discontinuity không làm policy ConfigVersion đổi.

Pool có8 credit dùng chung cho sample được giữ. Credit và immutable metadata sống
độc lập owner; không giữ disk lock hoặc physical generation pin. Đọc lại sample
không làm nó trẻ hơn. Worker bị kẹt không thể trả capture mới; request hết hạn khi
đang chờ bị bỏ, không sinh sequence tiến triển giả.

## Kiểm chứng

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-time-owner-tests sbk-edge-manager-config-lab
"$LINUX_BUILD/tests/sbk-edge-time-owner-tests"
```

CP0/CP1 cuối đạt **23/23 mỗi Debug, strict ASan/UBSan, Clang19 TSan và ARM64
user-mode Cortex-A53**, không skip/failure. Bao phủ raw regression,
enrollment/reopen/binding, saved/applied, source immutability, CAS/pool8/queue4,
concurrent writers, hot read không I/O, stall/expiry/lease/stop/failure và late
commit. Actual raw executable process4/4 và native gateway-time-service-process1/1
(81,59s) đạt; ARM Manager/worker đều ELF AArch64. Direct allocator injection vào
status refresh chưa thực hiện; fallback sau durable call được kiểm bằng review,
không nhận các fault I/O khác là đã test chính vị trí cấp phát đó.

[Evidence](../../build/evidence/ota-u3c3b4-time-worker/verification.json) xác nhận545
source inputs SHA6ca041c9f4bb3548c8faae88465a34983babdf891bc045095b8edb31d9b0f500,
flags/binary/static-library hashes bốn context; chỉ3 changed/3 added so với T2A,
không đổi wire/schema/dependency. Vòng đầu23 native/sanitizers vẫn giữ riêng; sau
gia cố exception đã repin/rerun component trên source cuối. Compile đầu test dùng
nhầm field digest của document-schema metadata đã sửa fixture đọc/hash actual
stored file, không sửa catalog format để qua test.

Mọi build/test/collector đã terminal/reaped, source freeze đã nhả. Không full
matrix, QEMU guest mới, managed executable/provisioning, HIL, install/boot A/B hoặc
commit/push/CI từ T2B1. ARM user-mode không là guest256MiB/hai Ethernet WAN/LAN.
Checkpoint T2B2/deployment liên kết ở trên có kết quả opt-in managed run-config,
UID Manager và reset preserve riêng; T3 mới nối catalog IPC.
