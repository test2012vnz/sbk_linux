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
