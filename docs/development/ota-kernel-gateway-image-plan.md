# U3D5C — kernel/rootfs và full gateway trong image OTA

Ngày02/12/2026, tự duyệt theo quyền P0 active. Nhóm B đã đạt signed installed boot/
LAB confirm/natural fallback nhưng kernel còn shared, full application admission/
health chưa nối. Mục tiêu C giữ nguyên cả kernel pairing, actual services/owners,
protected target/admission, grant sát effect và recovery; không đóng OTA từ C1.

Trạng thái C1: đã đạt native/direct/ARM, hai QEMU scenarios và audit độc lập theo
[checkpoint](ota-kernel-gateway-image-checkpoint.md). C2/C3 bên dưới còn mở.

## Nhóm triển khai C1 trước source

1. Signed runner thêm explicit paired-kernel/gateway-package mode. Boot disk chỉ
   chứa boot.scr, không còn Image dùng chung; script chọn kernel `/boot/Image`
   trong đúng rootfs A/B. Rootfs256MiB mỗi slot (RAM vẫn256MiB/two NIC), module
   closure pin cùng kernel. Không tự flash board hoặc dùng disk device host.
2. New protected LAB policy/receipt v2 bind layout/image_bytes256MiB/kernel SHA/
   kernel release; reader v1 giữ layout64MiB cũ, reject version/field/layout mix.
   Root O_DIRECT readback nhận exact size từ protected policy/receipt đã validate,
   không mặc định mọi slot64MiB hoặc nhận size/path do RPC caller tự khai.
3. Kernel file hash streaming/read-only cùng uname release và U-Boot selection/
   kernel-device log xác nhận cặp boot. Đây chưa secure boot/measured kernel,
   không giả khác version kernel khi dùng cùng package6.8.0-151 ở cả hai slot.
4. Build actual ARM runtime-service/Manager/Connector/updater hiện tại một nhóm,
   CMake install/strip vào fresh private package. Giữ original build/artifact SHA,
   manifest của installed stripped ELFs và dependency closure; không stage source/
   SDK/private key. Reuse RAUC sysroot; chỉ thêm exact pinned libmodbus dependency
   từ package có sẵn nếu executable NEEDED yêu cầu, không clone sysroot mỗi vòng.
5. Stage bốn ELF và protected app-file manifest trong cùng image trước ký; guest
   streaming hash đối chiếu chúng ở installed B/fallback A/cold boots. Dùng actual
   RAUC install→activation→trial/confirm/fallback như B trên paired image. Hash
   file/package pass chưa là running process/IPC/health proof, không tăng authority.

Files: tools/qemu boot-script/ELF closure/signed runner/new package helper;
tests/lab strict policy/receipt/install support/trial/kernelfile checks; native
unit/process/Python regressions/CMake khi cần; technical/evidence/README/SESSION.
Default old mode/v1 vẫn hỗ trợ, không migration persistent Manager/Connector data.
256MiB slot là LAB update layout v2 riêng, không đổi hardware schema/cổng business.

Gom source/tests/package trước native incremental/direct tests/ARM targets; native
v1/v2 mutation và boot-script/default vectors, actual two QEMU scenarios/cold boot,
independent raw disk/kernel/app files/journal audit. Không full matrix mỗi file.
Giữ cache/toolchain và bounded retention, C chưa đủ dung lượng thì không tạo
thêm full clone; hiện C khoảng6,7GiB và VHD đã có free blocks sau cleanup.

## C2/C3 giữ trong mục tiêu đầy đủ

Nối actual four running ELFs/Supervisor/startup/Manager primary-polling-time/archive
với native boot/layout và Root protected installed target trong main updater.
Fresh health mỗi boot cả fallback A, thử nhiều reboot hơn counter; không reuse
historical receipt thành grant. Source missing vẫn unknown/install=false.

RAUC image-write boundary phải kiểm original job/context/cancel/lease sát first
write, không coi authorize trước D-Bus call là đủ. Nối actual v3 crash/reply-loss/
reconcile/late callback và config-data reader/rollback pair; xử lý C4C2 SIGCONT
reliability trong luồng thật. Chốt CP2 full Debug/Release/ASan/TSan subset/ARM/QEMU
khi composition đủ, đo full-gateway/install RAM. Chưa main production admission,
powercut/redundant NOR/board/HIL/tunnel hoặc commit/push mới ở nhóm C1.
