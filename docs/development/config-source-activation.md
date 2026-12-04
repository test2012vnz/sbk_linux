# Source maintenance proof trong Root activation

Theo [plan](ota-config-source-activation-plan.md), CP1 ngày04/12/2026 đã đạt
186native/host-refusal1 và37nonroot, kết quả chi tiết cuối tài liệu. Maintenance
IPC315/native và63/nonroot là checkpoint nguồn trước, không cộng thành distinct
cases cho gate mới. Không bật production COW foreground hoặc lease issuer.

## Transport, ownership và observation

SourceMaintenanceClient giữ một actual Manager Client cho Root orchestration và
query proof. Constructor bắt buộc branches.v1/source-maintenance.v1; không expose
internal transport để tạo thêm session cùng principal. call(BranchRequest) trả
DTO/error, không cấp quyền; trước mỗi call/capture đều invalidate observations
cũ bằng generation counter. stop/clock discontinuity/producer change cũng chặn
proof. Serial caller, không callback/I/O dưới state lock.

SourceMaintenanceObservation có constructor private, chỉ cấp sau actual query
observed/registry revision>1, canonical plan SHA/operation/job/source đúng, actual
active branch/version=expected, source_verified=true, không release. Giữ actor/
source/trace/reset thực từ worker, producer/boot và namespace được kiểm; không
tự refresh bằng thời điểm socket nhận. Expiry từ worker sample+1s trừ7ms guard,
capped bởi request deadline2s. valid/provenance_live chỉ đọc in-memory/steady time.
Clock/transport/query validation dùng chung implementation với prepared client.

recheck(proof,plan,deadline) hỏi actual Manager bằng cùng session, không mint
proof mới hoặc kéo dài until của proof cũ. So exact maintenance record, registry
revision, producer và boot; clock/age/stop/scope lỗi thì invalidate proof cũ.
Source query DTO bình thường không được dùng thay private observation.

## Gate và NOR deadline

Gate constructor bắt buộc cả PreparedBranchClient và SourceMaintenanceClient,
không có overload bỏ qua source. Lease.permits nhận cả hai proofs để trusted
provider bind actual Root job/readers/reset/reservation cùng observed context.
Gate so producer/boot/hash/job/source/trace/reset epoch+generation của hai replies;
hai canonical sources đều khớp plan. Actual installed/activation journal binding
vẫn do Root callback dựng, stable install operation tách activation nonce.

Trước metadata publish cần fresh pair. Metadata I/O dưới stable live lease có
thể vượt first reply age; sau publish bắt buộc capture pair mới, so exact source
record/revision và prepared receipt với lần đầu. Permit private giữ cả pair và
exact metadata snapshots. check trước NOR: kiểm clock/lease/age, actual metadata
equality read-only, rồi actual source requery và kiểm lại deadline/liveness.
Native release sau prepare vẫn bị final requery phát hiện dù Lab lease boolean
còn true. Recheck không hủy hold hoặc gia hạn grant.

Deadline child=min Root window/prepared proof expiry/source proof expiry, floor
ns→ms. Không dùng fresh Root receive time để gia hạn worker observation. Source
client call/release/stop invalidate permit hiện có. Các invariant này chưa thay
actual Root install owner, image/signature/reader floor hoặc physical reservation.

## Tương thích và kiểm thử còn chờ

Development native API thay constructor/lease signature cùng các caller; không
đổi schema/wire/persistent formats. Legacy Root mode giữ nguyên, COW provider
vẫn default deny. Positive COW tests phải hold nguồn thật và query qua actual IPC;
Root reader/reservation authority còn dùng explicit Lab fixture, không production.

Regression đã chạy: thiếu actual hold không grant dù target prepared; source
job/hash/version/release/actor/trace/reset/producer/old-future sample; native release
sau permit; call/capture/stop invalidation; suspend/namespace; unchanged deadline;
orchestration dùng cùng Root session, slow metadata phải renew cả hai proofs.
Chưa sanitizer/ARM/QEMU/CI mới. Bảo trì Windows Admin đã thực hiện, verified26hash
trước build theo [runbook](../operations/wsl-headroom-2026-12-04.md).

Sau checkpoint còn actual job/reader/reservation lease provider, privileged
foreground, reader-first floor2 và pending-intent recovery; RL09/P0 vẫn mở.

## Kết quả CP1

Incremental group build62,802s thành công, gồm Root trial helper với interface
mới; install target không cần rebuild source. **186/186 native**: Owner162/
publisher14/bootstrap10. Owner52,092s. Host-refusal Python contract1/1 đạt,
16install/trial invocations ngoài guest đều reject, không ghi host block device.
UID65534 rerun **37/37** (source/activation/child23 +publisher14), không cộng vào
distinct cases. Missing hold/live Lab lease không cấp permit, release sau permit
bị actual final requery phát hiện, recheck giữ nguyên deadline, clock/scope/
sample faults không grant. Slow metadata1,1s vẫn renew actual pair trước grant.

Source38 SHA/cache/ELF/XML/log và UID report tại
`build/evidence/config-source-activation/attempt1/`, source unchanged khi đo.
Cache96031757..., Owner ELFb5b17e8c..., trial ELF07cbdfc0.... Guard native
floor3,75GiB/growth128MiB không dừng; C cuối4.750.864.384B. Không đổi gate
image/QEMU6GiB. Không full matrix, new CI/commit/push hoặc positive NOR effect;
Root source proof thực, reader/reservation lease trong tests vẫn explicit Lab.
