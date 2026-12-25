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
reservation/limits và mọi target ConfigVersion được so với plan. Retention trong
receipt phải dương, không quá capacity parser16 và lớn hơn số target version;
mặc định Manager8 hợp lệ. Không yêu cầu đúng16. Đây là kiểm tương thích parser,
không phải actual retained-reader proof. Regression dùng actual Manager/store/
IPC với giới hạn mặc định, đồng thời từ chối0, quá16 hoặc thiếu headroom.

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
RAUC generation adapter dùng `installed.job` cho cả job ID và
`installation_operation`. `operation` nhận nonce riêng của activation intent.
Backend khác có thể cấp install operation riêng.
Bắt buộc ConfigBranchActivationLease pin actual source maintenance, native
retained readers, reset và whole-job reservation. `valid` và `permits` không
thực hiện I/O trên tài nguyên. Gate gọi `recheck` tuần tự trước metadata publish
và trước NOR grant. Deadline đưa cho NOR dùng cận sớm nhất của clock window,
Manager observations, broker và native readers. Default implementation deny.
`LabActivationLease` được dùng trong các ca kiểm Gate trên host.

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
Trong job mode, inspect và publish phải trả cùng `RootConfigReservation` đã
hoàn tất trước khi cấp permit. Permit giữ handle này. Mở lại ledger đổi handle
và làm permit cũ mất hiệu lực ngay, kể cả khi bytes metadata giống hệt.

Actor có publisher mapped hoặc fixed-health truyền đúng
`RootJobRecordSession` đã mở cùng cặp bootname lấy từ NOR policy. Gate đối
chiếu cả hai bootname, stable installation operation, job, generation, release
và reset epoch/generation với Root binding và request metadata dẫn xuất từ
Manager. Gate kiểm ledger và slot đã reserve trước khi publish metadata, sau
đó kiểm lại ở lần `check(permit)` trước grant. Permit mất hiệu lực nếu record
store dừng. CP1 VMware Debug đạt 18 ca activation IPC, 8 ca journal và 2 actor
contracts. Ca mới dùng ledger thật, từ chối reset sai trước khi ghi và thu
hồi permit sau khi store dừng. Fixture giữ explicit Lab Root lease.

check(permit) chạy serial ngay trước NOR grant: clock/lease/observation còn live,
actual metadata vẫn bằng snapshot (selection raw SHA) và handle vẫn là handle
đã pin qua read-only observe,
không fsync lại successful publication; rồi kiểm clock/liveness
lần cuối. valid() không đọc file và không thay được check(). Source quiescence
phụ thuộc actual maintenance lease; query receipt đơn lẻ không chứng minh source
không được save/reset. Chưa có production source/reader/reservation provider.

Native [durable source hold](config-source-maintenance.md) đã nối Owner worker,
restart và child/parent behavior; held-source query/publish qua actual IPC đạt
ở CP1 tiếp theo. Root lease trong test vẫn explicit Lab fixture, chưa là
production authenticated broker hoặc whole-job reservation provider.

## Kênh giữ tài nguyên Root–Manager

`root_job_broker` dùng một cặp AF_UNIX SOCK_SEQPACKET cho từng lần cấp lease.
Supervisor bật SO_PASSCRED ở cả hai đầu trước khi chuyển descriptor và đóng
bản sao của mình. Mỗi phía kiểm PID, UID và GID được pin qua SCM_CREDENTIALS.
Manager gửi hash plan và challenge ngẫu nhiên 128 bit. Root phản hồi đúng
challenge trong một cửa sổ monotonic tối đa 5 giây với lệnh gọi hiện tại.
Manager trừ thời gian đi về khỏi lease. Kênh từ chối frame thừa, ancillary
data ngoài credentials, identity sai và phản hồi không khớp challenge.

Root đối chiếu job, stable install operation, generation, release và reset
của hai handle, rồi quan sát lại publisher ở chế độ read-only và kiểm nguyên
trạng slot record trước khi phản hồi. Mất session, bị thay metadata
reservation, hủy yêu cầu hoặc mất socket thu hồi quyền. `valid()` chỉ đọc
state trong bộ nhớ. Hai bên đóng kênh khi lease bị hủy hoặc hết hạn.

VMware Debug đã kiểm 40 ca publisher/transport, 34 ca record store và 4 ca
broker trong user namespace UID 0 không có capabilities. Ca tiến trình con
dùng SCM_CREDENTIALS thực và thoát với descriptor đang mở. Lease này cung
cấp bằng chứng giữ tài nguyên. Kiểm signed release, reader floor và
source hold/reset vẫn thuộc Root và Manager composition trước khi cấp quyền
COW hoặc boot.

Gate activation có thể nhận lease gốc từ Root issuer. Gate so identity của
cả hai handle với các handle dùng để publish và đúng plan SHA, kiểm kết nối
trước khi ghi và lại ngay trước grant. Manager-side lease chỉ có plan SHA
và lifetime, nên bị từ chối tại Root gate. Deadline của lease chặn metadata,
Manager RPC và giới hạn deadline truyền cho NOR child. Actor fixed-health
yêu cầu lease Root khi mở đường activation. Recovery đọc sau reboot vẫn dùng
các durable record, không yêu cầu kết nối cũ. Native test kết hợp Manager IPC,
Root reservations và socket thật, xác minh sai đầu socket bị từ chối trước
publish và đóng peer làm permit mất hiệu lực.

## Lease ghi registry

Broker frame `SBKJOB2` dành cho một thao tác giữ nguồn, chuẩn bị, recover
hoặc release. Challenge và digest ràng buộc canonical plan, operation, trace,
actor, registry/revision, reset epoch/generation và actual active branch/version.
Root xác minh hai slot A/B với boot policy NOR, signed current/fallback,
Manager ELF reader note và mount ext4 readonly đúng device. Root đối chiếu
selection/install context, candidate manifest và exact job reservation trước
khi trả lease. Deadline lấy cận sớm nhất của lease, boot và hai release
views. Frame `SBKJOB1` tiếp tục phục vụ resource lease cho activation.

Manager gắn scope với principal Root rồi gửi `SBKJOB2.` xác nhận cùng challenge
qua kênh có SCM_CREDENTIALS. Sau xác nhận này, `execute_root_branch_write`
có thể gửi lệnh bằng lease do Root cấp. Serial worker kiểm lại registry thực
tế và trace trước khi ghi. Prepare/recover cần durable hold đúng plan, actor,
trace, reset và revision. Release kiểm active branch/version và giữ nguyên
hold nếu reset lineage, registry revision hoặc operation khác scope. Socket
đóng, job bị thu hồi hoặc lease hết hạn làm lệnh mới mất quyền. Hold đã commit
đi theo registry qua restart và chỉ được release bằng giao dịch riêng.

Mỗi lần thực thi gửi tối đa một lệnh. Root kiểm boot/clock namespace và
identity của Manager khi nhận ACK. Sau khi gửi, Root query read-only có giới
hạn trong cửa sổ gốc để xác nhận hold, prepared receipt cùng hold, hoặc release
receipt khớp operation/trace. Mất ACK dẫn đến query cùng loại. Kết quả phân biệt
chưa gửi, bị từ chối, chưa xác định và đã quan sát. Observation là dữ liệu chẩn
đoán. Activation Gate vẫn cấp permit riêng từ bằng chứng còn hiệu lực.

## Đường Root thực tế và deadline

`rauc_activation_guard::activate` nhận explicit `ConfigGateOptions`. COW yêu
cầu native inputs, fixed-health record session và live Root broker. Callback
sau `prepare_activation` đọc lại install intent, install receipt và activation
intent đã persist. Native issuer đối chiếu bundle và manifest ký, slot logic
từ boot NOR, device của hai cây slot ext4, Manager ELF reader và source reset
với hai reservation. Candidate phải còn disabled. Lease chỉ cho phép đúng
operation đã persist và durable hold của actor, trace và registry revision
đã chọn. Gate kiểm lại publisher, journal, device và source hold trước grant.
Callback `valid` của lease chỉ đọc lifetime/clock. Serial `recheck` có I/O
có giới hạn và thu hồi lease nếu journal, slot reader hoặc broker đổi.

NOR reply deadline được cap bởi permit worker-proof expiry và Parent grant,
không giữ5s nếu Manager proof chỉ còn<1s. Root helper kiểm thời gian ngay trước
reply, child nhận deadline đã cap; không dùng fresh Root receive time để kéo
dài Manager proof. Khi lỗi sau metadata publish, không có NOR permit; target
vẫn disabled theo Root caller contract. Metadata có thể cần reconcile riêng.

Manager có [entrypoint native opt-in](config-branch-startup.md#manager-foreground-trên-linux)
để chọn branch đã commit qua boot proof và gắn writer lease với Owner.
`sbk-edge-rauc-trial-dispatch-v2-lab --config-branch-write <absolute-policy>`
là entrypoint LAB cho một thao tác registry. Root kiểm marker NOR LAB và
device-tree, sau đó đọc file root-owned đã pin. Format policy
`sbk.edge.rauc-config-branch-writer`, version 1, dùng các mục sau.

| Trường | Nội dung |
| --- | --- |
| `scope` | Cùng operation, actor, trace, active version và plan file với [Manager](config-branch-startup.md#manager-foreground-trên-linux). Bỏ các trường handoff `descriptor`, `root_pid`, `peer_key`. |
| `broker` | `descriptor`, `manager_pid`, `uid`, `gid` của Manager sau khi hạ quyền. Root gắn CLOEXEC trước khi chạy verifier. |
| `installed_trust`, `candidate` | Đường dẫn policy trust và chuỗi `installed-catalog <job> <bundle-sha256> <bytes>` dùng để mở staged artifact. |
| `metadata` | `context_root`, `selection_root`, `jobs_root`, `reservation_id` của metadata reservation đã finalize. |
| `records` | `root`, `reservation_id`, `generic_count` của record session fixed-health đã provision. |
| `manager` | `directory`, `secret_key`, `public_key`, `server_key` của Root qua CURVE. |

Root xác minh ba archive rồi phát `config_branch_writer_ready`. Supervisor
cho Manager bootstrap bằng archive riêng để tránh tranh owner lock của staging.
Root nhận tín hiệu có challenge qua descriptor sau khi Manager nhả khóa
metadata, rồi giữ lock `/state/nor-guard`, mở lại hai reservation, đo hai
cây slot đã cài và boot NOR hiện tại. Broker xác thực challenge bằng credentials
và ràng buộc proof trước khi gửi lệnh. Các store/lock/job phải có sẵn. Tác vụ
hold/prepare dùng cặp release còn được giữ trước install. Release sau đổi boot
dùng cặp đã commit, scope hiện tại và
[last-good của đúng boot đích](config-source-maintenance.md#release-source-hold-sau-health-của-slot-đích).
Root `--release-config-fallback` dùng cùng broker và operation với
[proof riêng của boot slot nguồn](config-source-maintenance.md#release-source-hold-sau-rollback-về-slot-nguồn).
Kết quả `config_branch_writer_result`
có trạng thái, mã lỗi và registry revision khi quan sát được.

`sbk-edge-rauc-trial-dispatch-v2-lab --activate-config-generation <absolute-policy>`
dùng format `sbk.edge.rauc-config-activation`, version 1. Dùng `broker`,
`metadata`, `records`, `installed_trust` như writer. `scope` gồm `plan_path`,
`actor_id`, `trace_id` và registry revision quan sát được sau prepare.
Root mở lại install intent từ slot đã reserve và đối chiếu SHA với
`journal-binding` cùng persisted receipt. `install_intent_path` là trường tùy
chọn để đối chiếu thêm với bytes của intent trong journal đang giữ khóa.
`manager` có thêm `prepared_public_key` và
`prepared_secret_key` cho peer đọc prepared branch.

Sau khi xác minh hai archive ký của source và candidate đã cài, Root phát
`config_branch_activation_ready`. Supervisor bật Manager với cấu hình
[root_activation](config-branch-startup.md#manager-foreground-trên-linux).
Root chờ challenge sau bước nhả khóa metadata, rồi mở lại owner lock,
metadata ledger, fixed-health record session và mapped install journal.
Root giữ kênh qua quá trình chuẩn bị intent, kiểm gate và cấp NOR grant.
Nếu timeout, giữ trạng thái journal để quan sát và phục hồi theo witness.

Installer COW ghi trực tiếp vào [fixed-health session](native-journal-fixed-slots.md#đường-installer-cow).
[Supervisor COW](ota-supervisor-process.md#supervisor-cow-trước-reboot) nối
installer và activation trong cùng chuỗi chuyển phase trước reboot. Chuỗi còn
cần provisioning signed inputs và kiểm pending activation-intent resume trên
signed NOR, reader rollout, global reset/GC và physical whole-job registry reserve.

## Kiểm thử

### Preflight của broker trước lease

LAB Root/Manager có thể cùng opt-in `preflight_ready: true` ở broker handoff.
Manager gửi frame `SBKPRE1?` sau bootstrap; Root kiểm SCM_CREDENTIALS theo
PID/UID/GID đã pin rồi xác minh archive và cây file. Root gửi `SBKPRE1!`,
đợi challenge lease được xếp vào socket rồi mới lấy boot proof mới. Manager
chỉ bắt đầu deadline xin lease sau reply. Mỗi bước preflight có deadline
monotonic tối đa 30 giây, hỗ trợ cancellation/disconnect; frame không phải
lease và không cấp quyền ghi. Lease vẫn bị giới hạn 5 giây và writer vẫn
bị giới hạn bởi boot proof 500 ms cùng các evidence khác.

Supervisor điền cờ vào cả hai process handoff khi policy Manager yêu cầu;
không truyền cờ vào schema client IPC của Root. Không có cờ thì dùng giao
thức cũ. Cờ false/sai kiểu hoặc ở phase install không có broker bị từ chối.
Hai actor khác phiên bản/cấu hình không tự fallback. Readiness không thay
kiểm scope/hash/challenge/credentials hoặc writer attachment của lease.
Regression native đợi xác minh 600 ms rồi xin lease 250 ms, kiểm sai PID,
frame sai, timeout, cancellation và process exit; bằng chứng QEMU ghi riêng.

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

### Chẩn đoán admission trên QEMU

`RootBranchCommandResult.registry_revision` là revision từ maintenance query
đã được kiểm trong cùng lần observe. Với prepare, giữ nguyên prepared record
trong `observation`, rồi lấy revision từ held-source query tiếp sau. Prepared
wire reply không có revision và giữ giá trị0 theo schema; không đọc trường
đó để báo kết quả ghi. Hold/release dùng revision của maintenance reply, kể
cả release idempotent. Lỗi chưa observe giữ revision0. Native regression qua
Manager IPC thật đối chiếu cả record và revision registry đã commit.

`ConfigBranchActivationResult.stage` và tham số chẩn đoán tùy chọn của
`check` trả nhãn tĩnh của bước kiểm, không chứa dữ liệu đầu vào. Lỗi final
check được giữ đúng loại thay vì quy mọi lỗi thành `expired`. Callback
trusted tùy chọn của `prepare` chỉ chạy một lần sau metadata saved/loaded,
trước truy vấn Manager mới, và phải trả lease khác cho đúng binding; LAB
issuer kiểm lại cùng immutable activation intent. Không renew operation/
broker window. Lease rỗng, trùng, revoked hoặc source hold đã release đều
không tạo permit. Caller cũ không callback giữ nguyên hành vi. LAB
ghi elapsed và thời gian còn lại của native proof để phân biệt IPC, metadata
và native recheck. Các nhãn không cấp quyền, không đổi deadline hoặc schema
persistent. R9 expiry xác định tại `final.native`, vượt500ms98/76ms; bản sửa
đạt24 native activation và4 process/contract checks, chưa positive NOR.

### Diagnostic khi thương lượng writer lease thất bại

`issue_root_branch_write_lease` và requester ghi tối đa một dòng stderr khi
trả lỗi. Dòng chỉ gồm role/stage tĩnh, enum lỗi và thời gian microsecond:
elapsed, budget lúc bắt đầu, lúc nhận request/kiểm xong, thời gian còn lại
trước reply và lúc gửi reply. Giá trị chưa đo là -1. Issuer phân biệt channel,
scope/ownership/deadline, receive_request, metadata/readers/records,
send_reply, receive_attachment, attachment và lease. Requester chỉ ra scope,
channel hoặc exchange để đối chiếu timeout cùng lượt.

Diagnostic không chứa plan, nonce, ID từ request, khóa, credential hoặc
exception message; không đổi deadline, return error hay wire/persistent
schema và không tạo authority. Không log mỗi lần thành công. Regression
native dùng scope chứa dữ liệu riêng tư để kiểm không xuất dữ liệu đó và
không tạo lease từ hai phía lỗi.

CP1 ngày06/12/2026:10 ca broker native đạt, ARM incremental cho các executable
liên quan đạt. Package diagnostic chỉ thay Manager và ba Root actor, updater
giữ byte đã đạt health B. Cohort ký riêng qua startup3/install5 và health B
Root+Main; release vẫn lỗi. Root reply chỉ còn9553us sau154680us validation,
Manager đã mất482840us từ request nên từ chối TTL, Root gặp disconnected
ở receive_attachment. Evidence nằm tại
`build/evidence/qemu-vmware-rl09-cow-startup/broker-diagnostic/`.

### Chuẩn bị release trước preflight, gắn boot proof sau challenge

LAB writer tách `ReleaseProofIssuer::prepare` và `issue`. Prepare mở journal
mapped/retained dưới global owner lock, kiểm last-good đúng job/slot/boot/
image/NOR và giữ expected hash. Handle private giữ session, publication,
readback immutable và các descriptor duplicate bằng RAII; không chứa boot
authority hay lease. Hai lần snapshot chuẩn bị hoàn tất trước preflight.
Sau đó writer xác minh InstalledPair mới, hoàn tất preflight và đợi challenge
thực đã queued, rồi reobserve boot và bind release proof với metadata đúng
scope. Target dùng current signed archive; fallback dùng archive của target
đã cài, giữ kiểm identity/manifest với job. Không thay schema hoặc migration.

Khi broker cấp reply và trước dispatch, proof vẫn đọc journal vật lý mới,
đối chiếu last-good hash, boot và raw NOR preimage. Không cache authority
hoặc bỏ kiểm tại grant/dispatch. Prepared handle chỉ dùng cùng clock và
cửa sổ bằng hoặc hẹp hơn operation gốc; giữ stop token gốc, kiểm discontinuity
và hết hạn trước/sau I/O. Caller không thể reset issued/deadline để hồi sinh
proof. Bind thiếu metadata/native boot bị từ chối. Freshness500ms, Manager4s
và semantics TTL từ thời điểm request giữ nguyên.

CP1 ngày06/12/2026:22/22 `RaucFixedHealthSlots.*` đạt Debug (22,395s) và
ASan/UBSan (76,173s), gồm pin descriptor/session, journal tamper và
narrowing/expiry/cancellation/clock. ARM incremental ba Root actor6steps
exit0; gateway không relink. Source hash và hai log đã SCP/verify tại
`build/evidence/qemu-vmware-rl09-cow-startup/release-preflight/`; thư mục test
tạm đã rmdir. Không full matrix/TSan mới. Chưa source release QEMU pass.

Cohort release-preflight qua startup3/install5 và health B Root+Main, nhưng
bind mới từ chối trước broker: so trực tiếp slot ID `slot-a/slot-b` của
metadata với bootname `A/B` trong record scope. Bind đã sửa dùng mapping
`NorBootPolicy.slots`: ID source/target phải có và khác nhau, bootname từng
ID khớp record scope, native facts đúng ID và bootname của target hoặc source
fallback. Không suy mapping từ chuỗi tên slot. Các kiểm native boot/hash/
scope/reset và window giữ nguyên; regression bao phủ cả target/fallback,
unknown/duplicate logical slot và lẫn hai namespace. CP1 mapping23/23 native
đạt22,598s, ARM ba Root actor6steps exit0. Package chỉ trial actor đổi byte;
hai Root actor khác và Gateway85 giữ byte. Root manifest mới a350c045d32ad48be29522b9f91797d1b0eb2e8a215f2e23437443db01560108.
Log/hash/seal đã SCP/verify trong evidence/release-slot-binding; private
fixture đã rmdir. Không ASan/TSan hoặc full matrix mới cho guard mapping;
ASan22 của handle ở CP1 trước là evidence lifetime riêng, không gắn nhãn
source mapping hiện tại đã chạy sanitizer.

Signed QEMU cohort `cow-release-slot-binding-1796483156232` đã qua startup3,
install5 và clone target health/source release, pipeline70445 exit0. Root
và Main cùng boot/operation/updaterPID275, reason12/confirm_calls1. Release
trả observed/error0/broker0, registry5. Readback trên copy có journal replay
đối chiếu release operation/actor/trace, job, canonical plan hash, source
version/reset và registry với durable record. Root health intent/receipt/
last-good khớp Main và NOR vật lý, hai signed slot không đổi. Deadline1000ms,
native freshness500ms và Manager4s giữ nguyên; không actor override/rearm.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/release-slot-binding/release-slot-binding-r1-target-health-checkpoint.json)
và archive đã SCP/verify SHA; snapshot và activated parent giữ cho cold boot/
recovery tiếp theo. Đây là gate health/source release; rollback, đầy đủ data
stores và chuỗi5job/quota/GC vẫn mở, không là đóng RL09 hoặc full CP2 matrix.

### Kiểm ThreadSanitizer trên VMware

Ngày 05/12/2026, Clang 19.1.1 build offline hai target
`sbk-edge-config-owner-tests` và `sbk-edge-config-branch-publication-tests`
qua preset `linux-tsan`. CMake xác minh SHA-256 của host `protoc` 36.2.
Clang mặc định dừng ở `fiemap` trong Linux durable files do `-Werror`.
Lượt đạt thêm `-DCMAKE_CXX_FLAGS=-Wno-error=zero-length-array` vào cache
của VM. Hai ELF có `__tsan_init`. Ca đối chứng có đồng bộ trả 0 và ca có
tranh chấp dữ liệu cố ý báo `ThreadSanitizer: data race`, trả 66.

**76/76 ca đạt** trên ext4, UID/GID 0 trong user namespace và CapEff 0.
Nhóm Manager/IPC có 70 ca gồm source hold, activation, ZeroMQ và restart.
Nhóm Root có 6 ca gồm timeout, sai PID hoặc challenge, mất record session
và Manager process thoát trước khi đóng lease. Cả hai nhóm không skip,
không có diagnostic TSan và chạy với `halt_on_error=1`. Báo cáo lưu bộ
lọc, tên ca, log và 75 hash delta source. Fixture tạm đã được dọn. Phạm
vi này xác nhận hành vi và concurrency native, còn signed boot/NOR và
rollback ARM64 cần kiểm trên target. [Báo cáo](../../build/evidence/native-cow-thread-sanitizer/report.json).
