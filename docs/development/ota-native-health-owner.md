# Native Root health owner trong image QEMU

Đợt sửa sau fallback r2 chuyển `history.latest_good()` dùng riêng cho event
`current_boot_health_confirmed` sang pha chuẩn bị dưới cùng owner lease. Ghi
fallback observation không thêm health receipt/last-good nên flag này giữ
ngữ nghĩa; nó không cấp health authority. Native capture và checks trước/sau
publication giữ nguyên window500ms, startup30s và Main1000ms. Thêm một dòng
stderr số/boolean cho NOR equality, boot error, live windows, capture/publication/
reader duration để lỗi combined guard không bị suy đoán từ mỗi message. Bản
sửa đã đạt baseline B trên QEMU như checkpoint bên dưới; chưa kiểm fallback
publication, không công bố fallback fix đạt chỉ từ việc dời diagnostic read.
Không đổi schema hoặc record bytes.

Fallback COW r2 ngày06/12/2026 đã tiêu thụ ba failed-startup boot B và khởi
động source A Manager đúng version. Root261 từ chối tại guard sau publication
trong `NativeSource::finalize_generation`: `native fallback observation changed
during publication`. Offline copy xác nhận observation đã durable nhưng
last-good vẫn revision2, health banks2/3 unused, chưa tạo Main/health effect.
Combined guard gồm NOR/native boot/window nên chưa quy nguyên nhân riêng cho
timeout. Giữ pending snapshot cho recovery; bước tiếp tách diagnostic từng
điều kiện và thời gian journal I/O, giữ nguyên native500/Main1000ms. Chi tiết
và evidence tại [checkpoint fallback COW](rl09-qemu-vmware.md). Phần này chưa
đổi implementation native hoặc phủ nhận positive cold5 phía dưới.

Bản dời diagnostic read có CP0 native incremental4steps và25regressions
fallback/health-plan/generation đạt590ms, ARM4steps. Package Root57db36ca8ed31db732b3acbe4fdb91d07729cacc3afa40bee8ef89feed8311ef
chỉ mapped health actor đổi, Gateway85 giữ. Cohort đã ký A0/B0/B1/A2;
baseline28316 natural exit0 đủ startup/install5phase/health/release trên B.
Boot fb4091e1-7aee-4967-8881-b2a8c60df2b2, op7930a77dc27c83dff61d25385ed1314a,
MainPID281, Root effect1/Main receipt_verified, registry5. Offline journal/NOR/
signed images khớp. Diagnostic B fallback0: capture23965/publication0/readers97/
total26783us, native window500ms; original Main1000ms giữ. Log/lineage và
archive/checkpoint đã SCP/SHA verify tại evidence/fallback-finalize. Người dùng
yêu cầu tạm dừng sau checkpoint để cài VM mới: chưa chạy cold/fallback Root57,
không coi positive B thay nghiệm thu nhánh publication fallback. Giữ r2 pending
cùng positive cold5 Root261 và baseline Root57; scratch/native temp đã dọn.

Cold COW startup ngày06/12/2026 phát hiện `finalize_generation` đưa việc đọc
lịch sử journal/reader floor vào cửa sổ native500ms. Cold-r2 đã qua readonly
RAUC primaryB và mở target fork, nhưng Root từ chối trước Main với
`native fallback observation expired before publication`.

Finalization đã tách hai pha dưới cùng owner lease: chuẩn bị read-only
generation/history/reader floor với startup budget30s, sau đó tạo một window
native mới tối đa500ms, còn bị chặn bởi deadline30s gốc. Chưa có authority
trong pha chuẩn bị. Native snapshot xác minh lại hardware, startup files,
supervisor/process birth, boot/slot và marker; full NOR sector so với trước
chuẩn bị phải giữ nguyên. Kiểm native/NOR trước và sau publication vẫn giữ,
không renew request Main1000ms hoặc native window đã tạo. Diagnostic timing
một dòng stderr chỉ chứa microsecond cho preparation/native-publication, window,
effect_dispatches0 và production_admission false; không chứa secret/nonce.
Native12 scope +22 fixed-health và8 owner contracts đạt trước đổi diagnostic
sang stderr vì Supervisor không forward event stdout mới. Logic functional
giữ nguyên qua đổi route diagnostic; native final rebuild4steps/ARM5steps
đạt. Chỉ mapped health actor đổi byte trong package; Gateway85 giữ nguyên.
Root manifest365da06fa87b25a5a17124d07ab2c9fdcca88a2630aa0e01aeddfc695aa49297.
Log/hash/seal đã SCP/verify tại evidence/finalize-preflight, fixture native đã
rmdir. Không sanitizer/full matrix mới.

Baseline Root365 trên QEMU đã qua startup3/install5 và health/release,
pipeline30595 exit0. Diagnostic guest của finalization ghi preparation163520us,
native-publication32212us/window500ms. Main receipt_verified/reason12 và
Root effect1 cùng operation/updaterPID; readback trên copy khớp journal/NOR,
release registry5 và signed slots. Archive/checkpoint đã SCP/SHA verify trong
[evidence](../../build/evidence/qemu-vmware-rl09-cow-startup/finalize-preflight/finalize-preflight-r1-evidence.json).
Cold3 từ exact positive snapshot đã qua finalization868104us/33344us nhưng
scoped confirmation unwind1129194us trước final grant, không có NOR health
effect mới. Archive/readback giữ pending intent/plan để recovery; cold health
vẫn mở. Bản memoize giải mã trong [storage adapter](native-journal-fixed-slots.md)
đã đạt Debug12scope+23fixed-health, ASan/UBSan23fixed-health và ARM6steps.
Root913/Gateway85 signed baseline12886 đã qua startup3/install5/health/release
và readback lưu bền. Main receipt_verified/reason12, Root effect1; marker
grant_health_ready924117us từ Root enter, effect giữ issued/deadline1000ms gốc.
Cold4 qua finalization/Main nhưng unwind1078614us trước final grant; readback
xác nhận pending intent/plan và không health effect mới. Chưa cold health bản
cache. Tối ưu parse toàn inventory ở storage adapter đã đạt Debug25 và
ASan/UBSan25, ARM6steps và Root261/Gateway85 package. Signed baseline14347
đạt startup3/install5/health/release và readback; Root effect1/Main receipt_verified,
marker grant_health_ready883547us từ Root enter, original1000ms giữ.
Cold5 đã đạt health boot/op mới và last-good1→2, raw journal/NOR khớp Main,
registry bytes5 và26service credentials giữ nguyên. Archive/checkpoint đã
SCP/SHA verify tại [QEMU evidence](rl09-qemu-vmware.md). Marker cold
grant_health_ready953108us từ Root enter, original1000ms giữ. Chưa COW fallback/
full service preservation trước OTA hoặc5jobs pass.
Timing guest không là physical timing evidence.

Triển khai theo [plan](ota-native-health-owner-plan.md). R4 đã đạt actual confirm
A→B→cold B, Runtime fault/fallback A→cold A và independent raw audit trên
QEMU256MiB/hai NIC. Xem [checkpoint](ota-native-health-owner-checkpoint.md).
Đây là proof LAB, chưa production admission hoặc đóng toàn bộ OTA.

Với COW Profile3, Instance phân biệt native check ở `preflight` và
`prepared_grant`. Preflight diễn ra trước durable health intent, nên chưa có
operation binding trong fixed journal. Nó vẫn kiểm requester, readers và
local health trên original window. Sau khi intent/plan đã durable, prepared
grant kiểm thêm completion capacity của đúng operation, rồi mới gửi NOR
permit. Không dùng admission đơn lẻ để suy operation hoặc cho phép effect;
journal vẫn từ chối operation chưa bind, khác boot hoặc terminal đã dùng.
Điều này sửa lỗi COW health preflight đòi binding quá sớm; không đổi wire,
persistent schema, deadline hay quyền phục hồi. CP1 có19 fixed-health cases
và11 owner/effect contract cases đạt. Chứng cứ boot/confirmation COW mới được
ghi riêng trong [lượt QEMU RL09](rl09-qemu-vmware.md); kết quả R4 phía trên
không tự chứng minh COW health/rollback đã đạt.

Timing COW f03 cho thấy original window1000ms bị vượt trước grant: intent
durable ở1044,672ms sau Root enter, prepare plan kết thúc lỗi ở2394,450ms.
Đã triển khai tối ưu số lần kiểm journal, giữ nguyên deadline và fail closed. Mỗi
publish intent/receipt hoặc prepare plan dùng một logical read view private
trong đúng một call/owner lease. Read view không cấp capacity/grant; concrete
publisher vẫn fresh-check capacity và validate publication. Mọi write xóa
view trước và sau, kể cả exception; không cache qua call, boot hoặc generation.
Strict record capture gom unused extent proofs thành batch như tài liệu
[Root record store](root-job-record-store.md). Native42+20 và ASan/UBSan42+20
đã đạt, cùng focused case dùng lại
một Journal sau exception và sau terminal. Timing là diagnostic, không là
evidence confirmation. QEMU da7 giảm unwind từ2394,450ms tới893,601ms nhưng
vẫn negative tại native boot view cũ hết500ms; không nới request1000ms.

Da7 đã đo intent/plan durable dưới original1000ms nhưng dừng ở native view
500ms cũ. Scoped NOR helper nay dùng nguyên issued/deadline của request;
sau journal I/O nó capture một observation mới trong window đó, so toàn
boot ID, slot/root device/serial, NOR geometry/order/counters, sample không
lùi và raw sector preimage không đổi. Observation mới vẫn có freshness tối
đa500ms của platform; không renew view cũ, không kéo dài request. Check mới
diễn ra ngay trước grant; original hết hạn vẫn fail closed. Unscoped helper
giữ window500ms cũ. D5 đã qua startup3/install5; Root confirm thực đi qua
grant trong1000ms và ghi durable receipt/last-good sau đó, nhưng Main hết
thời gian chờ và exit4, nên health pipeline vẫn negative. Offline replay
journal trên copy kiểm đủ envelope/payload SHA và liên kết good→intent/receipt;
NOR có đúng healthboot/operation, signed slots và tail NOR không đổi.
[Readback](../../build/evidence/qemu-vmware-rl09-cow-startup/native-reobservation-readback.json)
không thay thế health trọn luồng. Bản IPC mới cho read-only reconciliation
reply muộn đã đạt15unit+13process QEMU; xem
[contract channel](ota-boot-confirmation-channel.md). Root binary d5 giữ
nguyên trong package mới; updater mới phải qua signed cohort trước nghiệm thu.

Signed cohort391/8e với chính Root binary d5 đã qua target health tại B trên
r4: Root effect/readback/last-good và Main receipt_verified sau read-only
reconciliation, cùng boot/operation/PID, chỉ một confirm. Offline readback
so exact intent/receipt hashes, last-good và sector NOR, signed slots giữ
nguyên. [Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmation-reconcile-r4-target-health-checkpoint.json)
chỉ xác nhận health B; source release còn not_sent/error2/broker4, registry4
chưa có release record. Không nhận full COW health/rollback hoặc RL09 pass.

Trong cùng confirm/owner lease, preflight trước mọi journal mutation dùng
lại immutable reader inventory đã kiểm ở đầu confirm, cùng kiểm lại pinned
readers/ranges. Pre-intent, receipt và final grant vẫn capture inventory mới.
Completion capacity dùng một strict capture `preserve_floor`, kiểm đủ cả
floor/namespace/inode/byte/extent rồi kiểm terminal slots của exact operation;
bỏ vòng `check` trùng ngay trước capture. Không đổi schema hoặc quyền ghi.

R1 đã build native/ARM, đạt 22 source/storage cases và 4 nhóm integration/contract
trên host; QEMU dừng sau signed install/activation với lỗi main authenticated
request frame. Đây là kết quả chưa đạt, chưa có scoped Mark-good. Diagnostic bổ
sung ghi kích thước frame, ancillary flags và kernel sender so với PID/UID/GID
đã pin; coordinator giữ lỗi của main để phân biệt exec/constructor/EOF với lỗi
credential. Không nới kiểm quyền hoặc deadline để làm test đạt. Khi chỉ hai file
owner/coordinator đổi, kiểm manifest và binary unchanged để reuse các test source,
install/runtime/startup không bị ảnh hưởng; vẫn build incremental và chạy contract
owner cùng QEMU thực tế của revision mới.

R2 xác định Root nhận EOF trước main ready; không có credential/frame sai được
chứng minh. Boot-confirmation mode nay ghi lỗi bootstrap cố định lên stderr gồm
admission availability hoặc Core phase/reason/journal outcome, và exception khởi
tạo; không xuất secret hoặc payload health. Root ghi request đầu và child exit
status để phân biệt bên đóng kênh. Các lỗi vẫn giữ exit code và fail closed cũ.

R3 chứng minh first inspect trả 959 bytes thành công; lỗi là update_lab_root do
DurableFiles cần read permission trên từng ancestor. Launcher nay tạo hai thư mục
cha Root dưới /run với mode 0755. Chúng chỉ công khai tên boot và tên file; file
identity/error vẫn Root-owned 0600, private journal vẫn updater-owned 0700 và
owner.lock 0600. Không đổi DurableFiles, credential gate, schema hoặc deadline.
Regression process tái hiện ancestor 0711 bị từ chối rồi kiểm bootstrap 0755 ở
UID/GID không đặc quyền, quyền journal/lock chính xác và không dispatch effect.

Owner C++ tạo socketpair và spawn actual updater qua fixed --updater role, drop
UID/GID/groups/capabilities, NNP/PDEATHSIG và private Core journal dưới /run.
Channel peer/sender là đúng Root creator PID, không proxy từ PID không được pin.
Main không nhận owner lease hoặc key; Root engine là owner RAUC duy nhất sau
installer/activation đã dừng. Stdin của engine chỉ nhận quit, không control API.

Preflight Root đọc protected signed-install receipt, actual raw A/B SHA, paired
kernel/app hashes và hardware profile. Hash chậm trước begin/window. Fresh captures
đối chiếu native boot/readonly root, pinned config/hardware, applied startup-file
hashes, protected Supervisor publication, actual PID/birth/UID/GID/cap/NNP/ns và
actual /proc/PID/exe với file trong slot đã kiểm. System.self của engine không
được nhận là executable updater; main có pin/check riêng.

SupervisorStartupView bổ sung publication_bytes(): bytes immutable đã xác thực
của chính view, lifetime theo view và không renew freshness. Engine dùng snapshot
đó cho ServiceHealthAdapter để tránh ghép hai publication khác generation. Root
TrialHealthGate độc lập phải eligible trước scoped Mark-good, rồi recapture/check
lại sau fsync sát grant. Original main request/window/job/operation gắn record4;
inspect chỉ xác nhận khi có durable receipt + actual readback, không dùng ACK.

Main health pipe bounded một frame≤16KiB, enqueue theo capture100ms, không flood
duplicate ở mỗi poll. Metadata/admission Root durable trong /state/nor-guard,
Core journal ở RAM giữ qua process restart cùng boot; boot mới có fresh job.
Directory creation kiểm/chmod sau umask; cleanup reap child trước khi bỏ PID,
không kill PID đã reap có thể được tái sử dụng. Journal hiện có hard quota128
entries và pending reconciliation fail closed. [C2B3](ota-native-health-recovery.md)
đã thêm GC manifest1, bounded scan256/ready124/batch12, giữ pending/current/NOR pins;
actual crash/reply-loss resume và4 cold boots đã có raw audit. GC powercut và
cross-version reader compatibility vẫn chưa được nghiệm thu.

Opt-in runner --health-owner cần running package v2; đóng gói helper/marker trước
ký, closure lấy từ pinned sysroot + measured gateway package. Defaults cũ giữ.
Coordinator kiểm catalog/pair với file updater, dừng/reap nó rồi chạy engine+main;
catalog_phase=before_owner_handoff ghi rõ catalog chưa bật trên main mode mới.
Initial A dùng --activate-only helper; B/cold/fallback không bare-confirm. Negative
B SIGSTOP Runtime sau main ready, giữ đủ thời gian để hai health gates từ chối.

Đây là LAB bootstrap, không production install admission/sandbox hoặc measured
boot. Kernel/image cùng version, board và điện/storage wear chưa kiểm. Callback
trước grant không đóng cancel-after-grant/first-erase race; v4 same-boot crash/
retention và repeated boots hơn counter đã kiểm trong C2B3. Reciprocal update,
reboot sau unresolved sector và shared-data/GC reader compatibility còn C3.
RAM samples không là peak/reservation; instruction
clock không là physical timing. Kết quả và giới hạn đã ghi ở checkpoint liên kết
phía trên; [C2B3](ota-native-health-recovery-plan.md) tiếp tục recovery/retention.
