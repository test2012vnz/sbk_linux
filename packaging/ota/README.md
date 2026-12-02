# OTA packaging

[Gateway startup C2A](../../docs/development/ota-gateway-startup.md) opt-in package
v2 chạy actual bốn services trong signed A/B images; polling/ZeroMQ/IEC104/live
catalog/config-data persistence qua bảy QEMU boots và independent audit đã đạt
ở instruction clock. Chưa main production admission/fresh RAUC health grant,
wall-clock/board timing hoặc repeated healthy-boot confirmation.

[Paired image U3D5C1](../../docs/development/ota-kernel-gateway-image.md) đã kiểm
kernel riêng từng slot cùng bốn installed service ELF/closure trong signed image,
actual install/boot/LAB confirm/natural fallback/cold restart trên QEMU256MiB/hai
NIC. Main production admission và health của các service đang chạy còn mở;
file hashes không thay health proof. [Checkpoint](../../docs/development/ota-kernel-gateway-image-checkpoint.md).

[Installed boot/trial U3D5B](../../docs/development/ota-installed-boot-trial.md) đã
kiểm actual signed install→activate B→boot B→LAB confirm→cold B và failed probation
→natural fallback A→cold A. Journal v3/new actions giữ reader v2/default A; native/
ARM/direct tests, two QEMU scenarios/independent debugfs và legacy compatibility
đạt. Đây chưa full-app health/kernel pairing hoặc production updater admission.

[Signed inactive install U3D5A](../../docs/development/ota-signed-install.md) đã chạy
actual RAUC verity install vào B disabled, A readonly trên QEMU256MiB/hai NIC.
18 C++/20 Python và independent journal/artifact audit sau phục hồi WSL đã đạt.
Không nhận pass này là production admission/trial/full-app health.
Private LAB keys không nằm trong image/evidence; [checkpoint](../../docs/development/ota-signed-install-checkpoint.md)
có artifact/source hashes và evidence resume chỉ đọc sau khôi phục môi trường.

[QEMU U-Boot lab U3D1](../../docs/development/ota-qemu-uboot.md) đã kiểm actual bare
Linux B→A→A với raw NOR CRC/counter/tail readback, RAM256MiB/hai NIC. Firmware LAB
pin source/distro/local patch/config/hash, fresh isolated images; không host install
hoặc flash board. [Checkpoint](../../docs/development/ota-qemu-uboot-checkpoint.md)
chưa bao gồm signed inactive install/health grant/full services/production OTA.

[Linux NOR source U3D2B](../../docs/development/ota-linux-boot-source.md) đã đọc
actual root/sysfs/MTD/MEMGETINFO/environment CRC từ native C++ trong ba guest boot,
chặn sai context/cancel/expiry. Probe/profile chỉ LAB, chưa Root effect grant/
RAUC writer hoặc protected production boot-source publication.

[Linux fw_env primitive U3D2C](../../docs/development/ota-uboot-env-tools.md) đã
build tool ARM64 từ cùng U-Boot pin và ghi/đọc một marker trên guest NOR qua reboot.
Chưa đổi boot counters/Mark/health grant; CLI tool không phải quyền cài OTA.

[RAUC target U3D3](../../docs/development/ota-rauc-target.md) đã build ARM64 và kiểm
private D-Bus status/Mark-denied qua ba guest boot. Templates readonly system/bus/
handler và canonical boot-source profile v2 chỉ LAB; deps/sysroot/ELF closure có
hash. [Checkpoint](../../docs/development/ota-rauc-target-checkpoint.md) giữ rõ
chưa signed install, Root effect grant, full-app health hoặc production layout.

[Guarded NOR U3D4A](../../docs/development/ota-boot-effect-gate.md) thêm hook v2/
private parent channel, original deadline và full-sector binding trong envtools
clone riêng. QEMU đã kiểm sáu denial, một batch order change và LAB intent/receipt
qua cold restart. Chỉ explicit LAB flags, không production package/RAUC grant.

Template RAUC, layout/bootloader mapping và release compatibility policy khi được triển khai. Lab/board có layout và trust riêng; kiểm software/profile/data hợp lệ khi rollback. Signing private key không đặt trong repository và không được cài lên gateway.

[Scoped confirmation C2B2A](../../docs/development/ota-scoped-rauc-confirmation.md)
bổ sung private writer API giữ original main window/requester và journal v4.
Native/ARM/subset sanitizer đạt; chưa Root engine/composition hoặc actual scoped
RAUC dispatch. Không tự bật production package hoặc hiểu reader2/3 là reader4.

[RAUC Mark U3D4B](../../docs/development/ota-rauc-effect.md) đã kiểm wire v3/
journal v2, Root broker theo operation và owner-crash recovery trên QEMU. Custom
client/launcher/broker chỉ đóng gói khi explicit LAB flags; slot images vẫn readonly,
chưa signed inactive install hoặc production admission. Không tái dùng pass A cho
hook/journal mới; [checkpoint B](../../docs/development/ota-rauc-effect-checkpoint.md)
khóa source/artifact và independent NOR/journal audit.

Đã có [release manifest/schema/core](../../docs/development/ota-release-manifest.md) và [RAUC host source/tool/bundle spike](../../docs/development/ota-rauc-bundle-spike.md). tools/ota chỉ build/sign/verify file lab, không production recipe hoặc install owner; actual daemon/A/B/target admission còn ở [U3 plan](../../docs/development/ota-release-admission-plan.md). RAUC info không thay full payload verification, đã có regression tamper thực chạy. Key LAB ở private root ngoài Git/evidence export, trust release phải provision riêng.

[Reader U3C1](../../docs/development/ota-release-reader.md) dùng pinned engine để kiểm toàn payload, rồi chỉ đọc manifest128KiB trên cùng FD; host35/35 đạt. Report không là install authority hoặc immutable staging; không unpack rootfs chỉ để đọc metadata.

[Staging native U3C2A](../../docs/development/ota-artifact-staging.md) đã có quota/headroom/owner lock, copy64KiB, durable readonly publication và shared pin lifetime. Native verifier đã nối ở C2B bên dưới; updater/download/resume còn mở. Expected checksum/index không là chữ ký hay quyền install; không dùng profile LAB provision staging/trust của board thật.

[Native verifier U3C2B](../../docs/development/ota-native-release-verifier.md) đã nối staged FD vào RAUC/full payload/parser và giữ signature-verified view có TTL/cancel/chain UTC interval. Sandbox development có fixed role signature/manifest và inherited staging lease; chưa là production sandbox/target provisioning hoặc installer. Actual target/catalog/maintenance/job admission còn theo [C2C plan](../../docs/development/ota-target-catalog-plan.md), không cấp install chỉ từ authenticity.
