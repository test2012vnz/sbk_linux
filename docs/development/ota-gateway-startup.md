# U3D5C2A — gateway đang chạy trong signed image

Theo [plan](ota-gateway-startup-plan.md). Native/direct/ARM/package và actual
QEMU A/B/cold flows đã đạt với explicit instruction clock theo
[checkpoint](ota-gateway-startup-checkpoint.md). Independent disk/owner/SQLite
audit đạt; [C1](ota-kernel-gateway-image.md) giữ kết quả riêng. Đây chưa production
admission, fresh RAUC health grant hoặc wall-clock/board timing pass.

## Package ARM64 ngoại tuyến trên VMware

Ngày 05/12/2026, Ubuntu VMware build Release cho Runtime, Manager, Connector,
Updater và helper Root từ snapshot khớp working copy Windows. Cấu hình LAB bật
RTU, TCP, IEC104 và archive. Khôi phục 11 archive nguồn, 15 gói Python ARM64 và
cặp libmodbus từ các đầu vào đã xác minh. Dùng host protoc 36.2 có SHA đã ghi.
Build tối ưu dùng cấu hình CMake riêng trong sandbox, chỉ giao compile/link cho
GCC ARM64. Lần đầu Autoconf của libsodium thiếu đường dẫn libc trong sysroot.
Build incremental qua sau khi bổ sung cờ linker trong overlay của sandbox.

Recipe gateway package v2 đóng gói bốn service, Python và ba simulator. Audit
đọc lại 673 file từ staging, so kích thước, SHA và mode được khai báo. Audit
tương tự trên staging Root đạt 17 file gồm 11 helper và runtime closure. Các
note ARM64 sau strip được kiểm bằng parser native. Manager có branch-reader,
Trial có install-dispatch v2, Health có thêm dispatch-capacity v1 và fixed-health
v3. Bản ELF Manager bỏ note bị từ chối. Signed image và COW qua boot/NOR vẫn
cần kiểm riêng.

Cache đóng gói nằm tại `~/work/sbk-arm64-gateway-offline` trên VM. Giữ build,
staging và gói đã khóa để tạo image. Xem [manifest](../../build/evidence/native-arm64-gateway-offline/attempt1/reports.sha256)
và [báo cáo note](../../build/evidence/native-arm64-gateway-offline/attempt1/reader-notes.txt).

Snapshot installed-slot v2 ngày 05/12/2026 dùng lại GCC ARM64, sysroot, RAUC
và các cache đầu vào. Build incremental Release chạy 38 bước. Audit đọc lại
673 tệp gateway và 17 tệp Root. Script Supervisor trong staging khớp source.
Parser native đọc được cả note branch và installed-slot v2 từ ELF Manager
sau strip. Bỏ riêng note installed-slot v2 làm kiểm v2 bị từ chối, còn kiểm
legacy đạt. Package giữ tại `~/work/sbk-arm64-gateway-offline/installed-v2`
trên VM. [Audit package](../../build/evidence/native-arm64-installed-v2-package/package-report.json).

Bản ARM64 lineage v2 của RL09 dùng lại cache Release và đóng gói 4 ứng
dụng, 11 Root helper. Audit kiểm 871 Git blob nguồn, 13 SHA-256 của
checkpoint native, ABI AArch64, closure thư viện và note của helper
sau strip. Note `lineage-checkpoint:2` và lệnh thu hồi còn nguyên trong
các helper đem ký. [Audit package](../../build/evidence/native-arm64-rl09-lineage-v2/package-report.json).

## Thành phần guest LAB

Package gateway opt-in version2 thêm Python3.12 ARM64/stdlib và extension closure,
Supervisor/provisioner installed, declared LAB device profiles/helpers/simulators.
Mọi cached runtime package có exact size/hash trong dependencies.lock.json; base
RAUC libc/crypto ưu tiên hơn extra library. Không clone/mutate SDK/sysroot. File/
stdlib/metadata count/bytes/path/ABI/conflict có giới hạn; chỉ runtime LAB, không
product SDK/firmware. Package v1 giữ default file-only flow.

Gateway launch được chia sẻ với existing native scenarios. Guest init mount
tmpfs8MiB /run,8MiB /tmp/devpts và persistent /state/gateway trên isolated journal
volume64MiB; journal-only mode cũ giữ16MiB. Store free-space floor16MiB giữ nguyên,
không giảm guard để dùng chung volume quá nhỏ. Rootfs A/B vẫn readonly, trước ký.
Runtime poll simulators qua PTY/TCP,
Manager giữ primary/polling/time stores, Connector nhận ZeroMQ, bind LAN/IEC104
và lưu archive. Cấp IP LAB theo MAC hai NIC sau Manager/Runtime ready, kiểm
Connector chưa launch/restart khi LAN chưa có IP và WAN không đọc được listener.
Không quản route/firewall host hoặc giả native net-agent đã apply policy production.

Actual updater UID21005 chạy cùng ba service UID21001/2/3 và native health/
storage catalog. Mỗi boot là fresh development-file-backend health job trong
tmpfs, không reuse admission cũ. Persistent stores/identity/keys/archive lineage
được oracle đối chiếu qua A/B/cold; runtime startup/bindings tạm được tạo lại.
Time backend khai báo fixture riêng, không đổi clock kernel/RAUC certificate time.

Root coordinator giữ services sống trong khi signed installer/trial chạy, lấy
/proc/PID/exe SHA/credentials trước/sau và sample toàn guest PSS/MemAvailable.
Sample không là measured peak/reservation. Health của main file backend không là
quyền RAUC: full_app_health_verified và main install authority vẫn false. C2B phải
bind fresh native health/boot/layout/admission vào actual write boundary, health
confirmation mỗi healthy boot kể cả fallback A và nhiều reboot hơn counter.

Host watchdog full-composition mode300s để chứa
startup/probation, tính riêng mỗi boot từ native boot UUID mới và bounded expected
boot count; file-only giữ180s toàn scenario. Per-service health20s/Root writer deadline không
nới. Negative trial/no-confirm giữ nghĩa LAB, không gọi correlation thành grant.
`--gateway-clock-model instruction` opt-in dùng cùng icount shift0/sleepoff với
existing gateway QEMU; default wall không đổi. Source/report phải tách clock model,
không nhận virtual-time functional pass là wall-clock hoặc board timing pass.
Catalog capture sau một lượt install dài được thử lại tối đa3s bằng các fresh
captures; không gia hạn từng RPC500ms, pin TTL500ms hay một grant đã hết hạn.
Archive LAB giữ tối đa512 records cho bốn boot, SQLite max pages/cache không tăng;
giới hạn production không lấy từ fixture này. Startup failure dừng Supervisor
gracefully và chỉ xuất bounded metadata chẩn đoán, không key bytes.
Chưa CP2 full matrix/v3 crash/reply-loss/powercut/board/HIL/tunnel hoặc CI/push.

R8 đã kiểm bảy boot: confirm A→B→cold B, no-confirm A→B→natural A→cold A.
Mỗi boot actual bốn ELF/UID/cap0/NNP đúng package, LAN gate và2,5kW IEC104 từ
Runtime polling/ZeroMQ đạt; primary/polling/time store versions, identity và
archive branch giữ nguyên qua các slot. Independent SQLite quick_check đạt,
259/274 records theo confirm/fallback. Đây chưa replay cursor/ACK mới hoặc
rollback giữa hai version data schema khác nhau.

185 mẫu toàn hai scenario: min MemAvailable126808KiB (~123,84MiB), max tổng
process PSS78999KiB (~77,15MiB), MemTotal209348KiB trên RAM vật lý256MiB.
Không đo peak/reservation và chưa có riêng swap/OOM gate của composition mới.
Wall-clock r5/r6 vẫn là failures chưa chốt root cause; instruction pass không
được dùng làm bằng chứng đã sửa chúng. Negative B chủ động không confirm dù
services khỏe, chưa là health-fault-driven fallback. Fallback A kết thúc counter0;
fresh actual healthy-boot confirmation và repeated A↔B update thuộc C2B/C3.
