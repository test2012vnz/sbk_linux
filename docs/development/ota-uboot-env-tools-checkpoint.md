# U3D2C — marker qua Linux NOR và reboot

Ngày02/12/2026. [Plan](ota-uboot-env-tools-plan.md)/[technical](ota-uboot-env-tools.md),
checkpoint primitive đã đạt. Chưa signed install/health confirmation/privileged
effect grant. Evidence ignored `build/evidence/ota-u3d2-env-tools/r2/verification.json`,
inputs/report/UART/commands, reused-unit-native.json và Python CTest log.

Source604 inputs SHA1a914df4077aa4eb0cec8127ea97e8e13e0f91d8d01b09ca05682de1c2275311,
base7be91564e60e81596e955ad0841f7b60a1622ade, worktree chưa commit/push/CI mới.
Job32896 terminal0/reaped, source/binary/library hashes không đổi qua checkpoint.

| Phần | Kết quả |
| --- | --- |
| Envtools cross build |4,376s, ELF ARM64,68208 bytes, SHAbe70e7dbd17fd07f793d953dc2fa07f0c2bc725343789e5d1100359a5b4ddaf9 |
| Firmware/C++ |Không rebuild; exact firmware/probe hashes giữ từ U3D1/U3D2B |
| Native9 units |Reuse B source/flags/CMake liên quan không đổi, baseline JSON và artifact hash được đối chiếu |
| Python |2 CTests/12 cases đạt,0,721s wall; gồm regression packaging mới |
| QEMU |35,006s,256MiB/hai NIC, ba boot B→A→A qua hai processes |
| Linux write |B ghi một lần SBK_LAB_MARKER=boot UUID bằng fw_setenv batch vào MTD0/offset64MiB |
| Đọc lại |fw_printenv và native source sau write đạt; A/cold restart đọc đúng cùng marker, không ghi marker lần nữa |
| Boot fields |BOOT_ORDER/counters không bị writer marker sửa, B(A3/B0)→A(A2/B0)→A(A1/B0) đúng |
| Host oracle |Raw NOR CRC/marker/tries và sentinel phần dư sector đúng sau hai QEMU exits; readonly disks giữ hash |

R1 bị chặn trước VM bởi shared-stage collision: dependency loop variable che tên
executable, hai chương trình cùng destination. Regression positive staging tái hiện
đúng lỗi, conflict-preserves-bytes kiểm guard riêng; sau sửa cả12 Python cases và
actual ARM loader/fw tools/native reader đều đạt. Failed/red logs giữ riêng, không
gộp thành positive. Các test synthetic ELF chỉ kiểm path/ownership, actual QEMU mới
chứng minh ABI/loader/MTD I/O.

Host chỉ build/đọc/copy regular files; fw_env chỉ thực thi trong guest. /run tmpfs1MiB
chứa lock/transaction, fixed readonly profile từ LAB và native CRC proof trước/
sau writer. Không xuất raw environment hoặc thay bằng default khi đọc lỗi. Marker
là biến thử, không đổi BOOT_ORDER/LEFT, không tạo accepted/confirmed OTA receipt.

Chưa RAUC daemon/InstallBundle/Mark, lease ngay trước effect, lost-ACK reconcile,
single-owner grant, canonical-slot↔bootname map, subset order khi mark-bad, redundant
environment/power-cut/secure boot/counter/dm-verity/full apps hoặc board/HIL. Target
catalog/install_authority=false vẫn giữ. C4C2 reliability vẫn mở. Full Debug/Release/
ASan/TSan và full gateway target gom CP2 khi nối privileged flow; không chạy lại
trong primitive này. MemTotal bare guest không là full gateway RAM reservation.
