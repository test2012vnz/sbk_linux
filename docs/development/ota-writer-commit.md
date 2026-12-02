# C3A — commit của QEMU NOR writer

Theo [plan](ota-writer-commit-plan.md). Đã đạt primitive checkpoint C3A native/
ASan và QEMU, xem [evidence](ota-writer-commit-checkpoint.md). Nền trước là actual Main→Root→RAUC và
recovery/retention ở [C2B3](ota-native-health-recovery-checkpoint.md).

## Ranh giới và ownership

FD3 vẫn là private grant channel của parent Root, FD5 là requester pidfd, FD6 là
operation lease được writer giữ qua exec. Trước commit, guard kiểm parent/channel,
requester, original deadline, boot/suspend clocks và full-sector preimage. Commit
logic là lần live/hash/live cuối thành công rồi đặt started; caller MEMERASE ngay
sau hàm này. Có scheduling gap userspace/syscall, không gọi đây là atomic erase
hoặc khả năng chịu powercut. Sau commit không hủy writer khi deadline/owner mất;
writer hoàn tất đường erase/restore, owner hoặc subreaper chờ quiescence rồi mới
lấy lại lease và đọc toàn sector. ACK không phải bằng chứng persistence.

## Đồng bộ test riêng

Tool khởi tạo optional FD7 tại entry main trước mọi open của fw_env. Nếu absent
thì ghi nhớ disabled, tránh nhầm FD7 được file/lock mở sau đó là test channel.
FD7 hiện diện phải là AF_UNIX/SOCK_SEQPACKET có Root peer; SO_PEERCRED lưu PID của
Root coordinator, mỗi ACK phải có đúng SCM_CREDENTIALS PID/UID/GID. Coordinator
có thể là Root supervisor thay vì parent writer để kiểm parent death. Event/ACK
ABI1 có magic/version/stage/operation/request SHA, event có cặp clock đã được
live() kiểm thành công. Không chấp nhận stage/version/reserved khác contract.

Hai barrier là trước final check và sau started, trước MEMERASE. ACK chỉ thả
barrier; không thể tự cấp grant hoặc kéo dài cửa sổ cũ. Mỗi barrier chờ tối đa8s
monotonic riêng của test, precommit lỗi thì deny, postcommit lỗi vẫn cho writer
hoàn tất. Không có environment/config product switch để bật barrier; coordinator
LAB phải chủ động truyền FD7, spawn thường đóng từ7 trở lên. Protected QEMU LAB
marker/native MTD checks vẫn bắt buộc trên mọi writer effect.

## Kịch bản và tương thích

Sáu ca before/after × hết5s original deadline/requester chết/owner chết. Requester
dummy UID/GID21005, cap0/NNP, đóng mọi FD đặc quyền; không đại diện health Main.
Supervisor subreaper dùng pidfd quan sát/kill đúng process, kiểm writer còn sống
và lease bị giữ, chờ/reap owner/writer/requester rồi kiểm lease có thể lấy lại.
Postcommit phải đúng proposed-sector SHA, CRC, marker mới, preserved tail và mọi
biến ngoài scope; precommit phải byte-for-byte toàn erase sector không đổi.

Grant wire3, confirmation wire1 và durable records4 giữ nguyên. Guarded-tool LAB
metadata version2 pin thêm header/ABI1; package current source từ chối metadata
cũ hoặc input hash lệch. Firmware U-Boot baseline không đổi. Không migration dữ
liệu persistent; các ca mới chỉ thêm marker SBK_COMMIT và test owner.lock riêng.
Không có durable intent mới cho sáu primitive cases; no-effect durable intent
recovery là gate kế tiếp, không xóa intent cũ để giả recovery thành công.

## Build và evidence

Dùng target sbk-edge-boot-effect-tests/boot-effect-lab và các RAUC helpers bị ảnh
hưởng; tools/ota/build-guarded-uboot-env.py dựng clone pinned U-Boot mới rồi
tools/qemu/run-ota-uboot-lab.py với guarded tool/probe/envtools. Source/binary và
command/status nằm ở build/evidence/ota-c3a-writer-commit/. Chỉ incremental/direct
CP0/CP1 rồi QEMU CP2; CP3/full matrix để khi đủ gate OTA. Board/HIL, tunnel,
redundant NOR/powercut và production install admission chưa được kiểm chứng.
