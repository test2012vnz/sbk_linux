# Native Root health owner trong image QEMU

Triển khai theo [plan](ota-native-health-owner-plan.md). R4 đã đạt actual confirm
A→B→cold B, Runtime fault/fallback A→cold A và independent raw audit trên
QEMU256MiB/hai NIC. Xem [checkpoint](ota-native-health-owner-checkpoint.md).
Đây là proof LAB, chưa production admission hoặc đóng toàn bộ OTA.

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
