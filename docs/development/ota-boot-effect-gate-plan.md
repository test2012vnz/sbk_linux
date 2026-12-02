# U3D4 — Root effect gate trước khi mở boot-state writer

Ngày02/12/2026, tự duyệt trong quyền P0 active. Tiếp nối [U3D3 đã đạt](ota-rauc-target-checkpoint.md).
Nhóm A đã có actual LAB writer/[checkpoint](ota-boot-effect-gate-checkpoint.md);
Root production grant và mục tiêu tích hợp đầy đủ bên dưới vẫn chưa hoàn tất.
Không thu nhỏ U3D thành readonly service hoặc một bộ unit model.

## Mục tiêu và nhóm triển khai

Nối actual boot-state với một owner Root để RAUC không thể thực hiện Mark trễ,
nhận grant của operation khác hoặc báo confirmed chỉ từ RPC ACK. Giữ RAUC làm
engine cài rootfs; không viết lại engine partition. NOR env tool là primitive
riêng cần guard tại boundary thực, không chỉ wrapper kiểm trước spawn.

1. Boot policy protected/pinned từ bootstrap, canonical↔bootname↔root serial phải
   khớp native kernel/NOR và current/fallback đã ký. Root không nhận file path,
   admitted=true hoặc digest thay thế từ request Web/IPC để tạo authority. Nguồn
   chưa đủ actual layout/image/config/data/health phải giữ install=false.
2. Một owner, một in-flight operation, immutable context job/operation/boot/slot/
   release/hardware/config/data và original MONOTONIC/BOOTTIME/deadline. Durable
   intent phải có trước effect; eligibility/proof gốc không được renew khi retry,
   qua process hoặc đổi window. Cancel/suspend/context đổi thu hồi dispatch mới.
3. RAUC process/custom handler thuộc operation instance riêng. Không file grant
   toàn cục mà old handler có thể đọc lại sau khi owner chuyển job. Root kiểm kernel
   peer/process instance và pin lifetime; private per-operation channel/context
   không tái dùng. Handler cũ không được đổi thành operation mới bằng một request.
4. Guarded fw_env integration kiểm immutable original context/window ngay trước
   first erase/write thực, exact MTD geometry và expected environment preimage.
   Batch các key của một boot action thành một flush, giữ nguyên sector tail và
   unrelated variables; không dùng nhiều fw_setenv độc lập như atomic transaction.
   Chỉ LAB QEMU được phép write trong giai đoạn này, không host block/MTD.
5. Khi effect đã bắt đầu, deadline/ACK timeout không khẳng định đã hủy. Giữ lease
   tới child thật sự quiesce; readback exact intended state/context rồi mới receipt.
   Lost ACK/restart/ambiguous outcome phải reconcile durable intent, không cấp op
   mới hoặc đổi confirm thành rollback mù. Một lần flush NOR chưa power-cut atomic.
6. Nối signed inactive rootfs install → actual trial → fresh full-app health →
   confirm hoặc actual fallback, đối chiếu config/data reader pair. Chưa có nguồn
   admission đủ tin cậy thì chỉ chạy LAB fault scenarios và giữ main catalog deny;
   không nâng fixture grant thành production grant hoặc đánh dấu toàn U3D hoàn tất.

## Phạm vi file/component dự kiến

Platform Linux boot source/protected policy và boot-effect adapter; update-agent
Root orchestration/RAUC integration; tools/ota guarded env tool recipe/local patch
và lock provenance; tools/qemu package/runner/guest scenarios. Unit/process/fault
tests, CMake và technical/evidence/SESSION đi cùng. Giữ core/domain không syscall
Linux, giữ Manager là owner config file và Connector là owner IEC104 history.
Không sửa user UI/AGENTS, không tự commit/push, board/tunnel để sau.

## Tương thích, migration và checkpoint

### Nhóm A triển khai ngay: actual guarded fw_env trên NOR QEMU

Thêm private C wire/hook trong tools/ota và LAB native coordinator ở tests/lab;
recipe clone source/build envtools vào fresh /var/tmp, không sửa U-Boot baseline.
Patch từ chối file/UBI/redundant/geometry khác trước mọi write path, handshake
qua inherited SOCK_SEQPACKET riêng cho mỗi child và kernel credentials, kiểm
original clock/deadline/cancel ngay sát first erase. Child giữ inherited owner
flock tới exit; khi erase bắt đầu phải finish/resolve thay vì hủy mù giữa flush.

QEMU thêm journal ext416MiB riêng, chỉ guest mount/write; boot/root disks giữ
readonly. Native LAB tạo/fsync intent trước grant, one flush đổi BOOT_ORDER B A→A B
cùng hai operation/boot marker, không đổi tries/health. Failure scenarios missing/
expired/revoked/stale proposal phải giữ nguyên NOR. Positive bỏ ACK có chủ ý,
wait/reap/readback rồi fsync receipt, không dispatch lần hai; A/cold boot kiểm lại
receipt/markers và counter do bootloader giảm. Đối chiếu raw host CRC/tail độc lập.

Scope A kiểm actual effect/deadline/lease/readback primitive bằng fixture owner,
chưa signed admission hoặc Root production grant, chưa RAUC handler write path.
Readonly RAUC profile không đổi quyền, main catalog install=false. Phải nối các
nguồn protected/admitted và RAUC per-operation instance ở nhóm tiếp sau để hoàn
thành mục tiêu đầy đủ, không nhận scope A là toàn bộ U3D4/OTA.

Boot policy LAB v2 và readonly RAUC profile vẫn là baseline; không âm thầm cho
profile readonly quyền ghi. Grant/journal/handler protocol mới phải version rõ,
unknown version fail closed; retry/reboot không phục hồi quyền từ cached health.
Nếu đổi single/redundant environment layout phải có profile/reader version và
CRC/selection/fault tests riêng, không coi format hiện tại là redundant.

Gom code/test/docs theo luồng trước incremental native/direct tests. Chỉ build ARM
và chạy QEMU256MiB/hai Ethernet khi writer/owner/scenario đã nối; giữ host paths
file-only và hashes firmware/config. Cases: missing/expired/cancelled grant,
changed boot/slot/preimage/data, delayed old handler, duplicate operation, lost ACK,
child chưa quiesce, counter/order/tail readback và reboot persistence. Positive LAB
grant không thay signed admission. CP2 sau integration mới gom full Debug/Release,
ASan boundary và TSan concurrency phù hợp; không full matrix mỗi helper.

Gate nghiệm thu cuối còn có redundant/power-cut/real board/HIL và C4C2 SIGCONT
reliability; các checkpoint primitive không tự đóng các gate này.

Nhóm tiếp theo cần gom crash/reconcile/strict protected journal và Root authenticated
per-operation RAUC handler vào cùng luồng, sau đó actual signed inactive install.
Không lặp lại baseline readonly để thay cho các đầu ra còn thiếu. Reuse hook/tool
v2 nếu source/ABI/sysroot không đổi; build/test coordinator/adapter mới theo nhóm.
