# C4D4 — Supervisor process evidence và protected source

C4D5 correction: process recorder enabled thì publisher có monotonic cadence100ms
độc lập dirty/service output. Trước đó100ms chỉ là cache interval, quiet healthy
services có thể để publication già hơn500ms. Timer giữ actual process sample và
health progress/sequence/timeout, không tạo fake healthy progress hoặc renew proof
của publisher bị SIGSTOP. Legacy recorder-disabled giữ dirty-only rule. Khi dùng
v3 production, status publication phải ở `/run` RAM; không ghi tick100ms lên eMMC.
Quiet child timer/legacy regression (6 Python cases), startup/maintenance và native
installed assessment đã đạt ở [C4D5](ota-installed-catalog-checkpoint.md).

Đã triển khai và kiểm native checkpoint theo [plan](ota-supervisor-process-plan.md).
Không dùng kết quả C4D3 làm evidence source mới; C4D4 có snapshot riêng bên dưới.

Composition LAB có `prepare_services` tách chuẩn bị inputs khỏi start owner.
Opt-in COW health giữ nguyên legacy/site và polling roots đã có, kiểm UID/GID
và mode0700; không provision store site/polling rỗng thay selection hiện tại.
Time/archive và credential vault của composition được provision riêng như
fixture hiện có. Manager command dùng `run-config-cow`; Supervisor vẫn là
owner kiểm process evidence và actual health. Viết inputs không là bằng
chứng services hoặc health đã đạt; cần native composition/QEMU riêng.

## Publisher và quyền

Supervisor opt-in `process_evidence:{services:[...],reader_gid:...}` từ root
deployment,≤8 service IDs. Root đo actual child /proc PID birth, credentials,
effective capabilities/NoNewPrivs và native executable FD/stat; so inode với
command executable và recheck birth/path/FD trước/sau. Đọc bounded status16KiB/
stat4KiB; operation budget100ms, không full hash executable trong loop. Metadata
chỉ là actual ELF executable, không chứng minh script/interpreter argv content.
Permission/type/exec/credential mismatch -> thiếu evidence, không dựng giá trị
default. Read-only survey thực xác nhận root có thể đo child UID21001; watcher
UID21005 cũng dùng pidfd/starttime được mà không thêm ptrace capability.

Cache process evidence tối đa100ms, sample riêng không được renew khi publish
status khác. Stop/restart/paused/terminating xóa proof. Publication có Supervisor
PID/birth/instance/boot và actual time/pid/mount namespaces, bounded sequence,
MONOTONIC/BOOTTIME samples. Status atomic rename root-owned0640/configured gid,
group chỉ đọc; không secret/raw config. Default Supervisor không bật option giữ
legacy behavior. Root/publisher/kernel compromised nằm ngoài provenance này.

## Native views và atomic publication

ProtectedPublication giữ immutable copy≤16KiB và Root/original clock guard. Leaf
được mở no-follow, regular safe owner/mode và single-link; inode retired bởi
atomic rename được phép nlink0/ctime-unlink khi held FD identity/size/mtime không
đổi. Không dùng ngoại lệ retirement này cho startup/release files: chúng tiếp
tục strict named-path pins. Publication check giữ root/read-time provenance,
không hứa filename hiện tại còn là inode cũ. Caller bắt buộc recapture và semantic
CAS trước dùng changing source; không lấy một snapshot cũ làm current authority.

LiveProcessSet cap9 pidfd và public /proc/PID/stat starttime, check trước/sau open
và poll. Không signal/ptrace/kill hoặc claim executable identity từ pidfd. PID exit/
birth mismatch/window/clock failure làm fenced; same-PID exec cần image evidence
riêng. Các views dùng original stop/clock/deadline/BOOTTIME continuity, TTL≤500ms,
serial owner; không new context/thread/queue. System facts thêm PID namespace và
self-executable stamp để bind updater image ở bước aggregate.
Clock phải sống lâu hơn mọi views. Read-only syscall có kiểm trước/sau và budget,
không hứa cưỡng bức ngắt kernel I/O đang bị treo.

## Typed Supervisor view và settings v3

V3 thêm startup.supervisor.{root,path} riêng protected startup.root, authority
UID0 từ bootstrap. Publication thường xuyên ở /run/sbk-edge trên RAM trong ví dụ
production, không buộc nằm cạnh config persistent /etc hoặc /data và gây ghi
eMMC liên tục. Lab vẫn được dùng temp root cách ly; chưa là endurance evidence.
V1/v2 giữ parser/output behavior; old readers1..2 reject v3,
release storage-support fixture nâng read1..3 cùng regression rollback-reader2.
Protected publication phải healthy/no maintenance, đúng boot/time/pid/mount ns
với ObservedLinuxSystem. Ba child PID/birth/receipts/credentials và Supervisor
PID phải thật/live; child UID/GID dương, cap0/NNP. Private SupervisorStartupView
giữ publication/system/pidfd pins; freshness clamp cả publication và cached child
samples. Raw JSON/FIFO hoặc plain process stamp không tạo được verified view.

Collector v3 so supplied snapshot như CAS, lấy receipt authoritative từ protected
file; đọc trước/sau owner IPC, cho phép sequence/sample tăng nhưng instance/PID/
birth/image/startup/context phải giữ. Reject forged FIFO, stale/writable publication
hoặc changed context; không fallback v2/config-only ready. Report thêm
startup_receipt_producer_verified và supervised_processes; persisted_startup_verified,
catalog_complete/install_authority vẫn false tới installed/platform/boot assembly.

VerifiedReleaseFiles.match_executable so exact component/pinned file stat, không
chứng minh caller DTO là process proof. SupervisorStartupView.match_current kiểm
ba child stamps và actual updater self stamp với current role signed files; không
nhận fallback làm current. API này chưa được nối installed pair vào main updater
catalog trong đợt này. Running snapshot không còn live khi maintenance cố ý dừng
process; prepare/quiescence proof phải là bước chuyển riêng có CAS/job/pins.

## Checkpoint và phần còn mở

[Verification](../../build/evidence/ota-c4d4-supervisor/verification.json) khóa582
source inputs SHA35aec766880f05e93d6474ae409ac242ac384e80e0c04c2a4ebbe25d0421ba64,
20 inputs đổi so C4D3; base7be91564e60e81596e955ad0841f7b60a1622ade/worktree chưa commit.
Một group Debug build đạt48,196s, **106 unit chạy mới đều đạt**: runtime17/files40/
sources16/readers33. Ba CTest không skip đạt chung15,098s: Supervisor startup/
maintenance2,909s, process evidence0,213s (4 Python actual-process cases) và legacy
updater10,599s. Same-PID exec, actual credential/image, changed birth, exited PID,
atomic replacement/retirement, writable publication và reader3/fallback2 được kiểm.

[Gateway report](../../build/evidence/ota-c4d4-supervisor/native-gateway-report.json)
đã kiểm v3 ở enrolled/process_resumed, UID21005/groups[21001]/cap0/NNP, actual
Supervisor PID/birth và ba executable stamps so kernel độc lập. Forged FIFO,
publication writable, stopped/stale publisher và changed startup file đều bị
chặn; resume/restore cần fresh capture mới đạt. Gateway103,967s wall; cùng client,
denials7, lost ACK86/resume zero confirm dispatch và archivefault0/quota=false giữ.
12 actual-signed MODEL cases với support1..3 đạt2,592s; chúng không là main updater
signed-current/process composition. Sampled native updater PSS12353KiB không là
guest256MiB/board reservation hoặc so sánh performance có kiểm soát.

Job51739 terminal/reaped exit0, source freeze nhả. Source/technical/schema/README/
SESSION đồng bộ; Markdown cuối chỉ kiểm content/link/diff, không build/test lại.
Chưa ASan/TSan/full Debug/Release/ARM/QEMU/HIL/CI/commit/push mới; full matrix/target
gom CP2. Deployment production còn phải mount/kiểm /run là RAM; native temp-root
test không chứng minh mount policy hay tuổi thọ eMMC trên board. C4C2 SIGCONT
reliability vẫn mở, không gọi lượt pass này là root-cause fix.
Installed current/fallback/candidate trust composition, actual image conformance/
rootfs/verity/layout/boot và U3D install/trial/rollback còn tiếp. Không board/
tunnel/block-device/commit/push hoặc tăng quyền updater trong đợt này.

C2B2B thêm `SupervisorStartupView::publication_bytes()` để Root health owner đọc
đúng immutable publication đã dùng tạo view. string_view chỉ sống cùng view,
không renew sample hoặc cấp admission; không đổi schema/file permissions. Không
ghép health bytes của một lần đọc khác với PID/startup evidence của view cũ.
Xem [native owner](ota-native-health-owner.md) và trạng thái kiểm chứng ở đó.

## Supervisor COW trước reboot

`sbk-edge-supervisor.py --config-cow-job <absolute-deployment>` là chế độ
Root opt-in cho luồng NOR LAB của RL09 M6.2. Nó chạy theo thứ tự reserve,
source hold, prepare, install, activate. Root actor cho từng phase vẫn tự
xác minh LAB, chữ ký, file đã cài, boot, locks, journal và quyền effect.
Mỗi phase phải thoát với mã 0 và trả đúng kết quả nghiệp vụ. Supervisor dùng
registry revision đã quan sát từ hold cho prepare và từ prepare cho install
cùng activation. Receipt install và activation phải cùng generation đã
reserve và kết quả readback tương ứng.

Deployment dùng format `sbk.edge.cow-supervisor` version 1, gồm các mục sau.

| Trường | Nội dung |
| --- | --- |
| `manager` | `executable` của Manager và `startup` trỏ đến file template `run-config-cow` version 1 có `config_branches`. Template chưa có `root_writer`, `root_install` hoặc `root_activation`. Dùng archive staging riêng cho Manager. |
| `installer`, `trial` | Đường dẫn tới Root installer và Root trial W. Trial phải hỗ trợ protocol 2 và các entrypoint COW. |
| `policies` | Năm đường dẫn `reserve`, `hold`, `prepare`, `install`, `activate` tới policy tương ứng của Root actor. Dùng chung canonical plan, metadata và record reservations. |

Mọi đường dẫn tới deployment, template, policy, plan và executable đều tuyệt
đối, có owner Root, không mở symlink. Policy writer và activation cung cấp
các trường tĩnh, bỏ `broker` vì supervisor tạo descriptor và điền PID
lúc chạy. Scope `hold` dùng `operation: hold_source` và revision lúc bắt đầu.
Scope `prepare`, `install` và `activate` bỏ `registry_revision` để supervisor
điền từ kết quả đã quan sát. Hold và prepare dùng cùng `operation_id` của
canonical plan, với action tương ứng. Supervisor kiểm ID này trước phase
reserve. Lock Root tại `/run/sbk-config-cow.lock` giữ một
supervisor COW trên máy. Profile và schema dữ liệu trên đĩa dùng cùng contract
của các Root actor. Mode supervisor thường giữ schema deployment version 1.

Supervisor tạo socketpair AF_UNIX SOCK_SEQPACKET với SO_PASSCRED ở hai đầu.
Manager có PID trước nhưng chỉ exec sau khi Root phát readiness. Manager
nhận đúng PID của Root và một descriptor. Root nhận đầu đối diện và PID/UID/GID
dịch vụ của Manager. Hai bản sao ở supervisor được đóng để kernel báo mất peer
đúng lúc. Phase install khởi động Manager ở chế độ query trước khi chạy
installer. Supervisor kiểm SHA-256 startup receipt trước khi tiếp tục.
Policy sinh lúc chạy nằm dưới thư mục Root 0700 trong `/run`, được xóa sau khi
các tiến trình đã dừng. Các Root actor tự giữ lease và cửa sổ riêng của chúng.
Chạy mode COW khi Manager của deployment thường đã dừng để dành owner lock
của branch và endpoint cho Manager theo phase.

Khi Manager hạ sang UID dịch vụ, policy `manager` có thể khai báo
`manager_peer_key` trỏ đến bản public key thuộc UID Manager. Phase install và
activate khai báo thêm `manager_prepared_peer_key`. Hai trường này được
Supervisor dùng cho handoff Manager và bỏ khỏi policy gửi Root, giữ schema
client của Root nguyên trạng. Root vẫn dùng `public_key`, `secret_key`,
`prepared_public_key`, `prepared_secret_key` trong keyring UID0. Provisioner
phải tạo các bản public key cùng bytes, mỗi keyring private 0700 và file 0600
thuộc owner tương ứng. CURVE từ chối khi các bản public key không khớp.
Endpoint dùng mode 0750, GID Manager và Root actor cần membership của nhóm
này. Private key không được chuyển cho Manager để giải quyết khác UID.
Các field bổ sung là tùy chọn tương thích deployment version 1. Checkpoint
process fixture đã có regression cho việc tách path và giữ Root schema;
kiểm tích hợp Root/Manager đa UID trên QEMU còn đang chạy.

SIGTERM, lỗi, hoặc hết thời gian quan sát dừng chuỗi. Supervisor chờ Root
đang chạy thoát và giữ Manager phục vụ cho tới lúc đó vì một effect đã được
cấp quyền có thể đang đọc lại kết quả. Với lỗi install hoặc activation khi
chưa có yêu cầu dừng, supervisor chạy Root recovery sau khi các tiến trình
của phase đã thoát. Event `config_cow_recovery_observed` ghi pha thực tế,
và quá trình cài ban đầu vẫn trả lỗi. Đường này không chạy lại phase ghi.

`--recover-config-cow-job <absolute-deployment>` gọi riêng Root recovery.
Supervisor lấy trial executable, canonical plan và hai reservation từ
policy `reserve`. Nó dùng cùng supervisor lock và chỉ mở Root recovery actor,
không cần khởi động Manager hay đọc policy của các phase ghi. Khi journal
chứng minh target ghi dở, mode này trả lỗi sau khi báo `install_partial`.
Các mode đều dùng [contract Root recovery](native-journal-fixed-slots.md#phục-hồi-install-và-activation-cow).

Các phase đã hoàn tất phát event cùng kết quả Root. Kết quả
`config_cow_awaiting_reboot` kết thúc luồng trước reboot. Sau reboot phải dùng
boot proof mới, health và release theo các gate của từng actor.

### Supervisor COW sau reboot

`sbk-edge-supervisor.py --complete-config-cow-job <absolute-deployment>`
tiếp tục job sau boot vào slot đích. Deployment dùng format
`sbk.edge.cow-postboot` version 1. Những đường dẫn trong bảng là tuyệt đối và
trỏ vào các tệp Root đã provision.

| Trường | Nội dung |
| --- | --- |
| `services` | Deployment của Supervisor thường. Manager chạy `run-config-cow` với startup policy của slot hiện tại và có `credentials` khớp UID/GID sau bootstrap. Bật health reporting và process evidence cho Manager, Runtime và Connector. |
| `health` | `executable` là health owner W và `policy` là policy health version 6. Catalog schema 3 trỏ đúng file status của `services`. |
| `trial`, `release` | Root trial W và policy `sbk.edge.rauc-config-branch-writer` version 1 cho `release_source`. Scope dùng branch đích, version active, revision registry đã quan sát và ID riêng của lần release. Supervisor điền `broker` khi chạy. |

Health và release dùng cùng canonical plan và hai reservation. Supervisor
kiểm cả cấu hình trước khi mở dịch vụ. Manager bắt đầu bằng quyền Root để chạy
native bootstrap rồi tự hạ quyền. Runtime và Connector vẫn khởi động với
credentials theo deployment. Process evidence phải gắn với PID của supervisor
con và boot đang chạy, còn mới và báo trial candidate ổn định trước khi gọi
`--serve-config-target`. Root health tự đo boot, image, process và health.
Nó từ chối slot nguồn trước khi recover hoặc ghi health của slot.

Supervisor chỉ chuyển sang release khi job/boot/slot của kết quả health khớp
và health owner đã dừng sạch. Nó chờ deployment tạm dừng để chuyển quyền giữ
Manager và endpoint cho phase release. Supervisor con của phase health cũng
dừng dịch vụ khi mất pipe điều khiển. Nếu health chưa áp dụng hoặc actor
thoát lỗi, quy trình dừng và giữ source hold. Release dùng cổng proof riêng
kiểm lại last-good Profile3, metadata và NOR. Nếu release trước đó đã commit
mà mất phản hồi, Root có thể nhận exact observation từ Manager trước khi
gửi lệnh ghi. Sau sự kiện `config_cow_source_released`, supervisor vào vòng
giám sát thông thường với deployment đã chỉ định.

Kiểm thử native dùng CTest `supervisor-startup-maintenance` và
`supervisor-config-cow-job`. Ca COW dùng tiến trình mô phỏng cạnh supervisor
thật và kiểm credentials/PID qua socket kernel. Một ca riêng gọi ELF installer
thật từ supervisor và xác nhận reserve bị từ chối trước khi chạy Manager ở
ngoài NOR LAB. Ca sau reboot kiểm handoff health/release thành công, reject
fallback và health no-effect, health thoát lỗi, reservation lệch và EOF trên
process supervisor thật. Lượt này chưa kiểm chuỗi với signed images/NOR. Xem
[kế hoạch RL09](ota-global-root-owner-composition-plan.md).

### Supervisor COW sau rollback về slot nguồn

`sbk-edge-supervisor.py --confirm-config-cow-fallback <absolute-deployment>`
dùng format `sbk.edge.cow-fallback` version 1. Deployment có `services` và
`health` theo cùng cấu trúc trên. `services` trỏ vào deployment có chính sách
startup của slot nguồn. Manager dùng lại `run-config-cow` để kiểm signed
release, boot và selection rồi mở nhánh cấu hình được pin cho slot đó.

Supervisor đợi bằng chứng process từ deployment tạm và gọi health owner W
`--serve-config-fallback`. Root xác minh boot, hai image, lịch sử cài đặt và
NOR trước khi xử lý health ở slot nguồn. Kết quả health phải cùng job, boot,
slot nguồn và generation đang mở. Nếu đã ghi health ở boot này, actor đọc
lại terminal bền vững. Kết quả no-effect hoặc lỗi dừng quy trình.

Với rolling fallback LAB, Manager có thể báo `scope.held_source_plan` khi
đang đọc đúng branch nguồn đã được source hold bảo vệ. Supervisor chỉ dùng
SHA-256 này nếu trùng plan được pin cho lần fallback, Manager đang ở trạng
thái maintenance và Runtime cùng Connector đạt health với cùng generation.
Kết quả health tổng vẫn phản ánh `owner_available`. Quyền ghi vẫn đi qua
release riêng sau receipt. Root kiểm lại boot, plan và scope ở health owner.

Sau khi hai tiến trình phase đã thoát sạch, Supervisor báo
`config_cow_fallback_healthy` rồi chạy deployment thông thường. Deployment
fallback version 1 dùng health-only. Source hold còn hiệu lực tiếp tục khóa
ghi ở branch nguồn.

Deployment `sbk.edge.cow-fallback` version 2 thêm `trial` và `release`.
`trial` là Root trial W. `release` trỏ vào policy
`sbk.edge.rauc-config-fallback-release` giữ cùng plan và hai reservation của
health. Supervisor điền `confirmation` gồm boot ID, generation và operation
từ lần health vừa xác nhận, rồi gọi `--release-config-fallback`. Khi Root đã
quan sát release trong registry, Supervisor báo
`config_cow_fallback_source_released` cùng revision và chạy lại deployment.
Health no-effect, handoff sai hay Root từ chối đều làm luồng dừng trước khi
chuyển sang vòng dịch vụ thường. Xem
[cổng release](config-source-maintenance.md#release-source-hold-sau-rollback-về-slot-nguồn).

Kiểm trên VMware dùng actor mô phỏng để đo handoff và vòng đời tiến trình.
Startup Manager và Profile3 journal có ca native riêng qua file thật.
Signed boot/NOR cần một lượt nghiệm thu riêng.

### Vòng đời stdin và diagnostic COW

Supervisor giữ stdin Manager mở sau byte cho phép exec và trong phase
install; đóng sau khi Root đã kết thúc/drain. Foreground Manager dùng EOF
để dừng, vì vậy đóng pipe ngay sau unblock có thể thu hồi owner trước Root
dispatch. Regression kiểm stdin chưa EOF trước listening ở cả hai đường.
`config_cow_phase_failure` ghi phase, stage cố định, exit code của hai
process và state/revision/error enum nếu đã có terminal event. Diagnostic
không ghi khóa, nội dung config hoặc tạo quyền thay cho terminal receipt.

`config_cow_supervisor_failure` trên stderr bổ sung loại exception và tối đa
12 vị trí function/line tĩnh trong chính Supervisor, kể cả lỗi khi cleanup
sau terminal. Không ghi exception message, source line, locals hoặc argv.
Lượt signed cohort đã commit prepared revision4 nhưng thiếu terminal phase
trên UART; phải khảo sát journal/registry trước resume, không suy rollback
hoặc chưa có tác động từ exit code của Supervisor.

`config_cow_confirmation_timing` chuyển tiếp timing v1 của Root để khảo sát
confirmation chậm/lỗi. Chỉ nhận đúng schema, operation ID hex32, counter int63,
tối đa16 stage có nhãn tĩnh và thời gian tăng dần; không xuất trường lạ hoặc
exception message. Mỗi child được xuất tối đa một diagnostic hợp lệ. Event này
không được đưa vào terminal map, không làm phase đạt hoặc cấp grant; Supervisor
vẫn cần native health terminal và child exit sạch. Payload diagnostics đổi
không đòi build/ký lại Root binary nếu helper và signed slot giữ nguyên.

### Main đã đối chiếu receipt trước khi dừng health owner

Supervisor COW đợi cả native terminal của Root và `update_status` của Main
được Root chuyển tiếp từ stdout kế thừa. Main phải dùng confirmation channel,
không file backend/install authority, có phase confirmed3, reason receipt_verified12,
journal phase3 và revision dương. Operation và owner_updater_pid phải khớp
terminal Root; ACK hoặc status waiting_backend không đủ. Sau hai proof đó
mới gửi quit, kiểm actor/services exit0 và cho phép source release.

Sau `resume`, Core có thể đã commit journal3 rồi lần `observe` ngay sau đó
giữ phase confirmed nhưng reason rate_limited9 vì chưa tới poll kế tiếp.
Gate kiểm shape/mode/journal rồi tiếp tục chờ reason receipt_verified12;
không coi trạng thái chuyển tiếp hợp lệ này là receipt hoặc lỗi terminal.

Hai event được nhận theo bất kỳ thứ tự nào trong cùng deadline120s hiện có;
không tạo effect budget mới. Mỗi child giữ tối đa một projection Main receipt,
heartbeat lặp cùng receipt được bỏ qua; receipt xung đột làm phase fail.
Thiếu/sai proof hoặc lỗi cleanup chặn release. Áp dụng cả target và fallback,
không đổi deployment/wire/persistent schema. Regression process dùng actor
mô phỏng chỉ chứng minh gate/lifecycle; signed QEMU health phải kiểm riêng.

`config_cow_main_status` là diagnostic cho tối đa8 thay đổi projection mỗi
child: phase/reason/journal/revision/count/PID dạng int64 không dấu và ba
mode flag dạng bool, cùng kết quả field-set match. Không xuất operation,
trường lạ, payload hoặc lỗi tùy ý. Heartbeat chỉ đổi input sequence không
tạo thêm diagnostic. Projection không được đưa vào terminal map; thiếu Main
receipt vẫn chặn source release.

Policy `manager.preflight_ready: true` opt-in handshake trước lease cho
hold/prepare/activation/release. Supervisor đưa cờ vào broker của Root và
handoff Manager, bỏ khỏi client-key schema của Root. Phase install không
dùng broker nên từ chối cờ. Policy v1 không có cờ tiếp tục dùng giao thức
cũ. Xem [contract preflight](config-branch-activation.md#preflight-của-broker-trước-lease).

Template Manager COW và Manager trong postboot services nhận startup schema1
hoặc2. Schema2 đi cùng managed `time_store` và parser Manager hiện có; receipt
giữ nguyên version/hash của từng file handoff. Process test schema2 dùng actor
để kiểm transport/vòng đời, không thay cho actual signed Manager boot/health.
