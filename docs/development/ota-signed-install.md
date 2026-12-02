# U3D5A — actual signed inactive install LAB

Ngày02/12/2026, source theo [plan](ota-signed-install-plan.md) đã build native/ARM,
đạt18 C++/20 Python cases và actual signed inactive install QEMU. [Checkpoint](ota-signed-install-checkpoint.md)
đã chốt independent journal/artifact audit sau phục hồi dung lượng/WSL cùng ngày;
lỗi finalization ban đầu vẫn được giữ trong evidence.
Wire/journal Mark B giữ evidence riêng. Main install=false.

Runner `tools/qemu/run-ota-signed-install-lab.py` tạo fresh private output/keys dưới
/var/tmp; chỉ tạo/rebuild exact regular files của output. Không mount/loop/block
host. U-Boot/Linux/kernel/sysroot/RAUC và public CA có provenance; private signing
keys không stage vào image/evidence. Bundle dùng verity và current UTC certificate
verification, RTC PL031 thật; kernel dm-verity/builtin closure pin cùng release.

A/boot/payload disks readonly, B guest-write-only, journal ext4 guest16MiB. Native
source kiểm actual root/sysfs/NOR. Root coordinator giữ owner lease; RAUC instance
Root/SID riêng/mount namespace private cần SYS_ADMIN/MKNOD và quyền file hạn chế
để mount verity bundle/copy B. Đây là trusted installer LAB, chưa seccomp/LSM/devices
production confinement; không coi nó như service unprivileged/cap0 Mark-only B.
Service kế thừa lease tới khi quiesce, private D-Bus chỉ Root. Không generic exec.

Custom client dùng grammar/UID+GID+SID+pidfd/message credentials. Chỉ read native
state và nhận set-state B bad khi B đã disabled; mọi activation bị chặn. Root LAB
policy v1 closed/bounded chứa expected image hash/size/compatible, không phải
protected full release/catalog/job/maintenance admission. RAUC xác minh signature/
dm-verity và copy image thật; không thay backend bằng raw copy của harness.

Wrong CA cần signature-specific failure/B unchanged. Payload hỏng phải thất bại
và target còn disabled; không giả mọi payload fault xảy ra trước byte ghi đầu.
Positive yêu cầu installer success, group quiesce, full B readback đúng candidate,
active A/NOR unchanged và fsynced receipt. Host kiểm độc lập disk SHA/raw CRC/tail.
Hash readback dùng O_DIRECT/buffer64KiB aligned4KiB: đọc device bytes, tránh nhận
buffer-cache metadata của ext4 đang mount là persisted disk và tránh nạp64MiB mỗi
lần scan vào page cache. Không đổi image để làm host/guest hashes khớp.
R3 QEMU41,514s/RAM256MiB/hai NIC đạt wrong CA/payload tamper denial và actual valid
RAUC install; B full SHA khớp candidate, A/boot/payload disks unchanged. UTC lấy RTC
thật. Max sampled RAUC PSS7908KiB/min MemAvailable159156KiB là mẫu của bare installer,
không install/full-gateway peak hoặc reservation. O_DIRECT đã làm guest/host A SHA
khớp; R2 buffered hash không được dùng làm final pass. Receipt fsync trong guest đã
đạt. Independent debugfs/recheck artifact sau phục hồi WSL đã đạt: source639,
staged ELF closure/modules, protected receipt và disk hashes khớp, journal SHA
`c72e3598f939dce32c4323559dc6a41b495dd7737a3f9c143411b8e17f4ff11c`.

Chưa actual trial/health/fallback mới, full-app/config-data pairing/peak RAM hoặc
powercut-safe env. Không board/tunnel/commit/push/CI mới. Audit sau dọn output cũ
cũng đạt, không rebuild/QEMU lại vì source/artifact không đổi. Giữ current run r3
và bốn active build trees; xem [maintenance](../operations/build-artifact-cleanup-2026-12-02.md).
