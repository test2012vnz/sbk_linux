# Kênh xác nhận boot giữa updater và owner Root

C2B1 bổ sung codec và Linux UpdateBackend, cùng mode trong updater chính:

```text
sbk-edge-update-lab --development-boot-confirmation CHANNEL_FD JOURNAL_ROOT [--enroll]
```

Mode này yêu cầu UID/GID khác0, stdin FIFO, journal private của updater và một
endpoint AF_UNIX SOCK_SEQPACKET được launcher Root truyền qua exec. Nó không
khởi tạo file backend, không mở thêm network listener, không có install/catalog
authority và không thay mode file-backend/catalog cũ. Đây là development path;
chưa có production RAUC service hoặc native Root admission source trong C2B1.

## Ownership và luồng

Root launcher giữ một đầu channel, spawn updater không đặc quyền với đầu kia,
đóng bản sao không dùng. Backend duplicate CLOEXEC rồi main đóng fd gốc. Root
phải pin PID/birth của đúng updater, kiểm SCM_CREDENTIALS và cùng namespaces;
SO_PEERCRED của socketpair phản ánh creator, không thay identity thực của child.
Client kiểm Root creator UID/GID0, pin SO_PEERPIDFD và kiểm credentials từng
response đúng PID đó. Peer là tiến trình Root còn sống, không chỉ cùng UID0.

Client giữ boot/time/mount/PID namespace của chính nó; unprivileged process không
được mặc định có quyền đọc /proc namespace của Root. Boot và actual kernel clock
được đối chiếu từng exchange với original UpdateWindow. Root phải kiểm namespace
của child độc lập trước admission/effect; client authentication không chứng minh
Root đã triển khai đúng native proof. Kernel thiếu SO_PEERPIDFD hoặc time namespace
được từ chối, chưa có fallback cho board kernel cũ.

Inspect trả binding/policy/begin từ owner Root đã xác thực. Main dùng đúng
ConfirmationOwner, TrialJournal và ServiceHealthAdapter: enroll/resume, nhận
typed health, đủ probation mới có confirm intent. Sau ghi journal, owner inspect
lại context, clamp window theo health, gọi confirm, rồi inspect receipt. ACK
accepted không tự tạo phase confirmed. Root phải có actual boot/image/data proof
và protected health gate riêng sát writer, original operation/window/cancel/lease;
message JSON từ updater không tự cấp những quyền này.

Main đọc health frame≤16KiB, status/quit có input_sequence, ngừng khi health FIFO
đóng hoặc signal. Invalid health tạo negative proof qua adapter hiện có; duplicate
không kéo dài tuổi mẫu. Channel fenced thì process kết thúc với exit4, không
reconnect hoặc tự tạo backend thay thế. Journal lưu confirm_intent cho lần resume
đối chiếu durable receipt. Rollback qua channel này chưa hỗ trợ và luôn rejected;
không tự kích hoạt slot khác hoặc reboot từ health input.

## Wire v1 và giới hạn

Format `sbk.edge.boot-confirmation`; request/admission/success version1, riêng
inspect not_applied dùng response2 theo [C3B](ota-no-effect-recovery.md).
Hai method `inspect`, `confirm`.
Frame≤4096 bytes, closed fields, từ chối key trùng, depth>4/events>256, boolean
thay số, overflow, slot/binding/policy sai. Mỗi endpoint có random session128bit,
sequence tăng1..1000000, boot và issued MONOTONIC/BOOTTIME, exclusive deadline;
window≤1000ms (main mặc định500ms). Không nhận command/path tùy ý hoặc rollback.

Inspect response chỉ có observation hoặc unavailable; confirm response chỉ có
BackendAction, không kèm receipt. Observation1 chỉ trial/confirm_pending/confirmed;
observation2 chỉ not_applied với operation nonzero và không cho rollback,
cùng current boot; sau observation đầu, binding/policy/begin/max_attempts bất biến.
Sample phải nằm trong original request window, không nhận cached/future sample.
Receipt từ boot trước không thể được dùng như fresh confirmation trong mode này.
Không chấp nhận phase6 trong wire1, response2 cho phase cũ hoặc request2. Decoder
cũ fail closed trước outcome mới. Main có thể resume terminal not_applied mà giữ
request journal ở confirm_intent; channel từ chối confirm sau terminal. Root
physical outcome source của C3B vẫn đang nối, synthetic process pass không thay
actual Root/NOR recovery proof.

Socket buffers bounded, nonblocking send/recv với poll≤10ms, cancellation và
pidfd liveness; SO_PASSCRED mỗi message. Cấm SCM_RIGHTS: đóng mọi fd đã nhận kể cả
frame lỗi/truncated. Sai identity/sequence/context/frame, timeout/cancel/peer exit
đóng cả endpoint; không mang reply muộn sang request sau. Caller phải sở hữu
endpoint độc quyền vì shutdown cũng áp dụng cho fd aliases. SIGPIPE dùng
MSG_NOSIGNAL, không thay disposition toàn tiến trình.

## Kiểm thử và trạng thái

Native test target `sbk-edge-confirmation-channel-tests` và CTest
`ota-confirmation-channel-process` kiểm protocol, kernel peer boundary và main
health/journal qua synthetic Root source. Root source trong test không ghi NOR,
không đọc signed image/native installed receipt; pass không chứng minh RAUC hoặc
boot A/B. [Checkpoint C2B1](ota-boot-confirmation-channel-checkpoint.md) ghi native68
unit/14 process cases, ASan/UBSan10 unit/5 process và ARM64 compile đã đạt; chưa
chạy mode này trong QEMU hoặc actual RAUC broker.

C2B2/3 vẫn cần actual Root broker + RAUC writer, versioned durable binding/receipt,
confirmation cả A/B mỗi healthy boot, fault/reply loss và repeated QEMU boots.
InstalledCatalog/full admission và các việc C3 không được đóng bởi transport này.
Xem [kế hoạch](ota-boot-confirmation-channel-plan.md).
