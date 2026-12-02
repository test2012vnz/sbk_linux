# U3D5C2 — composition gateway trong image OTA

Ngày02/12/2026, tự duyệt theo ủy quyền tự động P0. C1 đã kiểm kernel và service
files, chưa chạy services trong signed rootfs. Mục tiêu C2 nối actual startup,
health, owners/config-data qua A/B với main updater; không đóng OTA từ package.

Trạng thái C2A: native/direct/ARM/package và bảy actual QEMU boots ở explicit
instruction clock đã đạt, independent audit hoàn tất theo
[checkpoint](ota-gateway-startup-checkpoint.md). C2B/C3 và wall-clock diagnosis
còn mở; không đóng mục tiêu đầy đủ từ C2A.

## Nhóm C2A: startup, telemetry và catalog thực

1. Tách phần launch khỏi scenario faults hiện có của gateway_boot_test.py để dùng
   chung Supervisor/provisioner/UID/network readiness trên host và image OTA.
   Không chạy lại full fault suite cho mỗi boot image hoặc dựng service giả.
2. Package opt-in gateway boot v2 thêm Python ARM64/stdlib/extension closure từ
   exact cached Ubuntu packages có hash/size pin, Supervisor/provisioner đã install,
   simulator executables và declared LAB fixtures/helpers. Strip chỉ bản installed;
   không copy SDK/full source/private release key hoặc clone sysroot. Package v1
   giữ nguyên. Các script test chỉ trong explicit LAB package, không product image.
3. Signed images chứa package trước ký, dùng kernel riêng từng slot. Root init
   mount tmpfs/devpts và persistent gateway tree trên64MiB journal/data volume
   cách ly, giữ16MiB free-space floor của config store;
   giữ Manager primary/polling/time store, identity/keys và IEC104 archive qua boot.
   Network LAB cấp địa chỉ trên đúng hai NIC theo MAC; Connector vẫn đợi LAN và
   chỉ bind LAN. Không thêm tunnel/host route/firewall hoặc chạm board thật.
4. Guest coordinator chạy actual Runtime/Manager/Connector qua Supervisor với
   UID riêng và actual main updater UID21005. Runtime poll PTY/TCP simulators,
   Connector nhận ZeroMQ, đọc IEC104; time-policy store/archive catalog qua Manager.
   Chạy signed installer/trial trong lúc services còn sống, đo RAM toàn composition.
   Native updater dùng explicit development file backend hiện có; unknown target/
   install_authority=false giữ nguyên, không biến health metadata thành admission.
5. Đối chiếu actual /proc/PID/exe hashes/credentials, typed health, native updater
   confirmation và live storage catalog; lưu config/store/time-policy/archive
   lineage reference độc lập rồi so qua installed B/fallback A/cold boot. Health
   được quan sát trong các boot, chưa nhận correlation này là grant sát NOR write.
   Nhánh no-confirm vẫn là negative LAB scenario, không gọi file backend là RAUC.

Files dự kiến: tools/qemu/prepare-gateway-ota-package.py, ota_gateway_image.py,
new bounded Python runtime packaging helper, signed runner/verifier;
tests/integration/gateway_boot_test.py và new gateway image coordinator;
tests/qemu/signed-install-init.sh; exact runtime dependency lock, unit/integration
fixtures/tests/CMake, technical/checkpoint/README/SESSION. Không migration format
config/data; shared path cố định giữa A/B, profile chỉ LAB. Default v1/old runner
không thay; v2 là opt-in và phải có đủ runtime/fixtures, không fallback ngầm.

CP0 gom source/tests/docs trước direct tests/import/shell checks. CP1 native
composition/startup test, grouped incremental ARM package. CP2 QEMU256MiB/hai NIC
actual signed install/confirm/natural fallback/cold với source/artifact freeze,
independent read-only disk/config/receipt audit. Reuse source không đổi, không
full Debug/Release/sanitizer matrix mỗi file. Giữ current caches/latest passing
runs; không tạo full sysroot/build clone, archive logs rồi retire resolved failures.

Điều chỉnh từ evidence r5/r6: gateway cũ U3C3B4 QEMU thực dùng `-icount
shift=0,sleep=off`, còn signed runner mặc định wall clock. Cho phép cờ explicit
`--gateway-clock-model instruction` chỉ cùng running-gateway v2 để kiểm chức năng
nhất quán với bài trước. Default wall giữ nguyên; không đổi IPC500ms/health/Root
writer deadlines. Report phải nêu clock model và physical_timing_verified=false.
Wall-clock failures vẫn lưu, chưa coi virtual-clock pass là sửa được lỗi đó.

## C2B/C3 còn bắt buộc

Protected native boot/layout/ISA/rootfs facts nối main InstalledCatalog/admission;
fresh health gate/confirmation mỗi healthy boot kể cả fallback A và nhiều reboot
hơn counter, per-job cancel/lease tại first image/NOR write, actual v3 crash/
reply-loss/reconcile và data rollback pair. C4C2 SIGCONT reliability/corrupted-kernel
injection/CP2 full matrix/full RAM peak còn mở. C2A chạy four services không thay
cho admission hay health grant này. Production isolation/redundant NOR/powercut/
board/HIL/tunnel/commit/push không được tự suy ra từ LAB pass.
