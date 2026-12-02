# U3D3 — RAUC target và boot-state có mapping rõ ràng

Ngày02/12/2026, tự duyệt theo quyền P0 active. Lượt trước có progress: U3D1/U3D2A–C
đã có actual U-Boot/Linux B→A→A, native NOR read và Linux marker persistence trên
QEMU256MiB/hai NIC. Các jobs đã terminal; [checkpoint C](ota-uboot-env-tools-checkpoint.md)
source604 là baseline, chưa signed install/effect grant. Không thu nhỏ mục tiêu U3D
thành chỉ status-compatible; phải hoàn thiện inactive install/trial/health/fallback.

## Nhóm triển khai trước checkpoint

1. Sửa typed NOR view cho trạng thái boot thực: BOOT_ORDER là subset có thứ tự của
   các bootname được provision, có thể rỗng để biểu diễn không còn bootable slot.
   Giữ đủ counters của mọi slot, kể cả bị loại khỏi order; không biến omitted thành
   zero/default. Tách canonical slot ID (slot-a) và U-Boot bootname (A), map theo
   profile/actual root serial, không theo vector position. Profile LAB lên v2;
   prototype v1 chưa production, không tự migration data/config của Manager.
2. Build RAUC1.15.2 ARM64/service=true từ source pin đang có, network/streaming/create
   tắt, JSON bật, không tự mở downloader hoặc installer API cho các app. Target
   policy riêng tham chiếu source pin để không thay metadata equality của host
   verifier đã được nghiệm thu. Ubuntu target deps có exact version/hash từ signed
   archive metadata, extract vào sysroot mới; không mutate SDK cũ/apt host.
3. Nối RAUC service/D-Bus private trong guest, profile readonly và custom bootloader
   handler chỉ get-primary/get-state từ native kernel/NOR view. set-primary/set-state
   bị từ chối trước mọi writer. Kiểm slot booted/current/disabled qua actual RPC,
   canonical↔bootname/root mapping, startup/teardown và credentials. Rootfs/boot disks
   readonly trong pha này; Mark/InstallBundle chưa được cấp quyền. Không nhận service
   version/status thành proof real install hoặc signed rootfs.
4. Sau khi service/handler contract được kiểm, tiếp tục Root effect gate và backend
   guarded batch trước mở write: one in-flight operation, original job/op/boot/slot/
   release/hardware/config/data/deadline, check sát effect, durable intent/readback,
   lost ACK/reconcile và lease giữ tới child thật sự quiesce. Old handler không được
   lấy grant mới sau retry/service restart; cần immutable per-operation context và
   process instance/path identity. Không lấy caller JSON hoặc bool làm authority.

## File/component, tương thích và quyền sở hữu

platform/linux/boot_source.hpp/.cpp; unit boot_source_test.cpp; lab native probe/
handler và tests/CMakeLists.txt; target dependency policy trong dependencies.lock.json;
tools/ota target builder, tools/qemu package/runner, tests/qemu guest flow và Python
tests. Technical/README/SESSION/evidence đi cùng. Core UpdateBackend/TrialBinding và
current installed-trust/Manager IPC/storage schemas giữ nguyên trong nhóm target.

Native API prototype có thay kiểu order/counters và mapping; mọi consumer hiện tại
là lab probe, sẽ sửa cùng đợt. RootFs profile LAB v2 tách production/bootstrap. MTD
name/size/erase/env offset vẫn từ actual128MiB/256KiB/64MiB và policy; không hard-code
QEMU board trong domain hoặc đổi business port counts. Cấu hình vẫn bằng file.

## Thứ tự kiểm thử

Gom parser/mapping/handler/target recipe/package/guest trước một checkpoint native
incremental trực tiếp + ARM64 targets + QEMU256MiB/hai NIC. Có thể kiểm package
metadata/build dependency sớm vì là prerequisite, không chạy app full matrix sau
mỗi helper. Regression subset/empty/missing counters/duplicate/canonical collision,
denied set methods, wrong root/geometry/cancel/expiry và D-Bus method/state correlation.
Reuse firmware/unchanged envtools; build riêng probe/handler/RAUC service, không
rebuild toàn gateway. Full Debug/Release/sanitizer nhóm boundary và full-app QEMU
gom CP2 sau khi actual privileged flow nối xong.

## Gate giữ mở

Service checkpoint dùng launcher LAB cố định role, no-new-privileges và xóa mọi
capability; private bus có thư mục0700 và EXTERNAL auth. Guest kiểm actual RPC
status/Mark-denied, kernel credentials của hai process và EACCES khi UID65534
kết nối socket. Đây là OS ACL probe, không chứng minh RBAC của API sản phẩm.
So SHA256 environment trước/sau RPC để không chỉ dựa vào return code; record PSS
và MemAvailable là mẫu đo tại thời điểm status, chưa reservation/full-app peak.
Public CA được stage, private key chỉ trong fresh private host LAB directory.

Readonly phase không hoàn thành phần4: cần guarded effect ngay trước erase/write,
không chỉ check trước spawn fw_setenv. Nếu effect đã bắt đầu thì timeout không tự
hủy remote; pending không được đổi operation hoặc mất lease trước quiescence.
Single NOR environment hiện tại chưa power-cut-safe; redundant layout/CRC selection
và fault tests phải được thiết kế/kiểm trước production boot control. RAUC default
mark-bad xóa bootname khỏi order bằng riêng một flush; không dùng backend đó để
giả atomicity hay healthy confirmation. Candidate chữ ký đúng chưa là admitted.

Không host block/MTD writes, không board/tunnel hoặc auto commit/push. Giữ user UI/
AGENTS và thay đổi không liên quan. C4C2 SIGCONT reliability vẫn mở. P0/U3D active.
