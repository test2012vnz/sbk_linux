# Prepared branch capture và Root activation gate

[Mandatory source proof](config-source-activation.md) đã đạt CP1 native riêng:
Gate API yêu cầu source client/proof và actual final source requery, giữ deadline
gốc. Checkpoint44 bên dưới là nguồn lịch sử trước đợt này; gate mới có evidence
Owner162/publisher14/bootstrap10 và host-refusal, chưa positive NOR/QEMU.

[Dispatch recovery](activation-dispatch-recovery.md) bổ sung protocol2 reader
bridge và no-grant witness sau đó, CP1 Root source230/declaration30. Required
COW mode hiện bắt buộc protocol2; default writer1 vẫn giữ, nên chưa bật COW
foreground cho tới actual writer2 image floor/provider. Source checkpoint và
dispatch checkpoint có phạm vi riêng, không dùng thay bằng chứng QEMU.

[R/W executable variants](activation-writer-variants.md) đã kiểm actual default
protocol/query/PT_NOTE riêng sau đó. Default R không đổi; W tường minh chưa
packaging/rollout và không cấp production Root lease. Gate required COW vẫn
phải có actual provider, không bật từ read-only query hoặc variant name.

[Metadata job mode](root-metadata-jobs.md) yêu cầu Root coordinator reserve
context/selection trước khi gọi Gate. Gate không mint resource/job authority
từ inspect loaded; opaque resource proof còn phải nối cùng actual native global
install/journal/source/readers/reset lease ở B2. Legacy2root test checkpoints
không là end-to-end evidence cho job mode hoặc signed COW image.

Triển khai theo [plan](ota-config-cow-activation-plan.md), sau
[publisher](config-branch-root-publication.md). Không bật COW foreground hoặc
writer floor trong batch này; actual Root lease provider vẫn phải được nối.

## Quan sát qua Manager

`PreparedBranchClient` dùng actual ZeroMQ Manager Client, required feature
manager.config.branches.v1, query-only và mỗi call có deadline tối đa2s. Canonical
plan/hash/op/job/source/target phải khớp; receipt eligible/verified, inventory/
reservation/limits và mọi target ConfigVersion được so với plan. Capacity16 trong
receipt chỉ là kiểm tương thích parser, không phải actual retained-reader proof.

Worker sampled_ns phải nằm sau capture bắt đầu, không future, không lùi; expiry
tính worker sample+1s trừ age guard7ms, giới hạn bởi call deadline. Không dùng
receive timestamp để refresh proof. ClockGuard pin boot/time namespace và
MONOTONIC/BOOTTIME; mismatch/suspend/producer change fail closed. Capture mới,
failure hoặc stop invalidates observation cũ. Private constructor ngăn tạo
observation từ reply DTO; đây vẫn chưa phải Root install authority.

Client có một serial caller. Capture/check có I/O; observation.valid chỉ atomic
sequence/liveness và monotonic expiry; provenance_live chỉ xác nhận lifetime/
capture generation, không khẳng định freshness. Capture failure có stage string
static để chẩn đoán, không chứa credential/record payload. Cancel kiểm trước/sau bounded Client call,
không tuyên bố interrupt ngay mọi syscall. Producer change/clock latch yêu cầu
client mới, không âm thầm chấp nhận Manager vừa restart dưới lease cũ.

## Root coordinator

ConfigBranchActivationBinding là DTO của Root owner: actual source boot/slot,
target slot, installed generation/job/release, stable installation_operation,
operation của durable activation intent và hashes install intent/receipt/
activation intent. DTO không có quyền. Hai operation có lifetime khác nhau:
mapping giữ install identity qua retry, permit bind từng activation attempt.
RAUC generation adapter dùng installed.job làm stable installation_operation,
và nonce của activation intent làm operation. Không gán nonce activation vào
install-context; backend khác có thể cấp install operation riêng.
Bắt buộc ConfigBranchActivationLease pin actual source maintenance, native
retained readers, reset và whole-job reservation; valid/permits bounded/no I/O.
Default implementation deny. Production issuer/broker của lease chưa triển khai;
LabActivationLease chỉ ở test, không được thay cho native evidence.

Gate capture prepared proof, đối chiếu Root binding, kiểm source BranchId/
store/binding/epoch/revision floor/reset trong metadata với plan và receipt, rồi
derive request expected revisions. Resume chỉ khi actual row mang cùng op/gen/
job/release và full target row; không mint lại op hoặc bỏ conflict. Publisher
nhận admission guard xuyên toàn I/O. Snapshot đầu fresh ở admission, sau đó
metadata làm việc dưới live lease/window/provenance; snapshot hết age không
biến thành quyền activation. Source/readers/whole-job lease vẫn phải valid, không
tự kéo dài nó bằng receive time. Sau metadata complete phải query actual
Manager lần nữa, giữ producer/receipt identity, kiểm lease/window. Private permit
giữ final observation và exact metadata snapshots, không serialize authority.

check(permit) chạy serial ngay trước NOR grant: clock/lease/observation còn live,
actual metadata vẫn bằng snapshot (selection raw SHA) qua read-only observe,
không fsync lại successful publication; rồi kiểm clock/liveness
lần cuối. valid() không đọc file và không thay được check(). Source quiescence
phụ thuộc actual maintenance lease; query receipt đơn lẻ không chứng minh source
không được save/reset. Chưa có production source/reader/reservation provider.

Native [durable source hold](config-source-maintenance.md) đã nối Owner worker,
restart và child/parent behavior; held-source query/publish qua actual IPC đạt
ở CP1 tiếp theo. Root lease trong test vẫn explicit Lab fixture, chưa là
production authenticated broker hoặc whole-job reservation provider.

## Đường Root thực tế và deadline

`rauc_activation_guard::activate` nhận explicit ConfigGateOptions. Required mode
thiếu gate hoặc legacy mode kèm gate đều reject; default legacy giữ nguyên.
Callback ngay sau durable prepare_activation và trước NOR grant dựng binding
từ actual journal/native boot; slot lấy NorBootPolicy logical ID. Gate publish
và cấp permit, physical/native checks và gate.check được chạy lại trước gửi.

NOR reply deadline được cap bởi permit worker-proof expiry và Parent grant,
không giữ5s nếu Manager proof chỉ còn<1s. Root helper kiểm thời gian ngay trước
reply, child nhận deadline đã cap; không dùng fresh Root receive time để kéo
dài Manager proof. Khi lỗi sau metadata publish, không có NOR permit; target
vẫn disabled theo Root caller contract. Metadata có thể cần reconcile riêng.

Root actor hiện chưa có COW mode provider/privileged Manager entry trong CLI;
default legacy không trở thành COW tự động. Pending activation-intent resume
trong real Root actor, actual reader rollout/global reset/GC/registry whole-job
reserve và QEMU256MiB/haiWAN-LAN còn mở. Gate test pass không phải boot A/B pass.

## Kiểm thử

Native tests dùng actual Manager worker, actual ZeroMQ server/client và actual
Root metadata/preallocation, explicit Lab Root lease/binding. Wrong manager
job/hash/source/versions/freshness/limits, default deny, revoke, Manager restart,
target tamper, late metadata mutation, expiry và suspend/ns được kiểm. Root lab
install/trial targets compile và host contract phải từ chối ngoài guest; không
thực hiện host block-device effect. Kết quả/evidence ghi SESSION sau checkpoint.

CP1 ngày04/12/2026: **44/44 native** (activation/branch IPC/startup30 +publisher14)
và Python host-refusal contract1/1 (16 invocation install/trial ngoài guest đều
reject). Native tests dùng explicit Lab lease, chưa positive NOR effect hoặc
production lease/provider. Rerun25 native execution UID65534 đạt, không cộng
thành69 distinct test. Fixture đã sửa umask0177 cho private IPC socket. Fault
responses được isolate bằng fresh transports để backoff và quota1session/
principal của profile256MiB không che mất từng fault; không nới IPC policy.

Source18 SHA/cache/ELF/XML/log/nonroot tại
`build/evidence/config-branch/activation-cp1/attempt4/`. Initial build79,649s;
final incremental36,085s, tests7,637s/0,556s và host contract0,225s. Disk guard
floor3,75GiB/growth128MiB cho nhóm có thêm Root lab/transport dependencies không
dừng; C cuối4.182.233.088B. Image gate6GiB giữ nguyên. Chưa ARM/QEMU/sanitizer/
new CI/Git, không nhận checkpoint này là chốt RL09/P0.
