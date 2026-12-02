# U3D1: boot thử, fallback và trạng thái qua QEMU restart

Ngày02/12/2026. Theo [plan](ota-qemu-uboot-plan.md)/[technical](ota-qemu-uboot.md),
checkpoint boot-only đã đạt. Evidence local ignored:
`build/evidence/ota-u3d1-uboot/r5/verification.json`, source-inputs.json,
firmware.json, report.json, inputs.json và UART/command logs. Source596 inputs
SHA733ba18e961fdbee5ae11c37ceaccc6b89693935b47a0e92871fd1fc3272c3c4,
HEAD7be91564e60e81596e955ad0841f7b60a1622ade, worktree chưa commit/push/CI mới.

## Kết quả thực chạy

| Quan sát | Kết quả |
| --- | --- |
| Host trực tiếp | Shell syntax và7 Python tests đạt, không skip |
| Firmware LAB | U-Boot2025.10 Ubuntu source pin,49 distro patches và1 local patch khóa SHA; GCC13.3 AArch64 |
| Firmware SHA256 | 2225b16da3423464ee0a504614ddf8f1f70e35074aa0b315fe1bfa9b24fe4c29 |
| Config delta so stock | Buffered CFI write y→n, ENV_SIZE256KiB→16KiB; sector256KiB giữ nguyên |
| QEMU | 8.2.2 Ubuntu1.18, cortex-a53/2vCPU, RAM256MiB, hai MAC WAN/LAN |
| First process | B/root vdc/SBKLAB-B, không confirm và Linux reboot; boot tiếp A/root vdb/SBKLAB-A |
| Restart process | Giữ cùng envstore và readonly images, boot A; tổng ba boot UUID khác nhau |
| Counters UART | B(A3/B0) → A(A2/B0) → A(A1/B0), khớp actual root |
| Raw NOR readback | CRC32 hợp lệ sau cả hai processes; BOOT_ORDER=B A, A_LEFT2→1/B_LEFT0; sentinel ngoài environment giữ nguyên |
| RAM thực đo bare guest | MemTotal209348KiB mỗi boot; không phải full gateway reservation |
| Readonly image checks | Boot disk và hai root disks giữ nguyên SHA256 |
| Thời gian | Firmware make43,458s (recipe tổng68,649s); QEMU/image/assertions28,495s |

Không `-kernel/-append`: U-Boot thật đọc boot.scr/Image trên ext4 và chọn Linux
root A/B khác nhau. Trial B có đúng một lượt; decrement/saveenv trước kernel jump.
Linux đối chiếu cmdline/marker/mount major:minor/sysfs serial/RAM/two NIC MACs;
host đối chiếu raw persistent NOR và CRC sau QEMU đã exit. Script/saveenv failure
không thành success. Bare A cũng chưa có health confirmation, còn tiêu hao tries.

## Lỗi được giữ và tối ưu đã kiểm

Stock buffered CFI saveenv fail, wall-clock control vẫn fail0,403s; upstream
QEMU2343 phù hợp actual8.2.2. Word-programmed256KiB và env16KiB riêng lẻ đều vượt
150s trước A: monitor counter tiến, không là bằng chứng warm-reset deadlock.
env/flash.c còn ghi trả phần dư sector, nên giảm ENV_SIZE riêng lẻ chưa giảm tổng
word writes. Failed r1/r3/r4 logs được giữ, không gộp thành pass.

Local patch chỉ trả OK sớm khi word đã bằng dữ liệu cần ghi theo đúng port width;
đường changed-word vẫn kiểm erase/program/status/timeout. Fresh NOR0xff và sentinel
có dữ liệu khác0xff kiểm việc giữ phần dư; raw CRC/counter đọc lại sau restart.
Bỏ saveenv bootstrap thừa, vẫn save trước mọi kernel jump. Patch LAB SHA
80f0554270d308f14ab1ace643a4cf2f48b349d7f35ac17937266f988203260b được snapshot/
hash/apply trong public builder; không sửa firmware/emulator cache hoặc host BSP.

## Gate tiếp theo

Đây là actual kernel slot selection/fallback, chưa là RAUC signed inactive install,
health grant/Mark/readback receipt, protected Linux boot-source, redundant/power-cut
environment, secure boot, installed dm-verity, antirollback counter, full services
hoặc board/HIL. UART/metadata LAB không cấp install authority; current catalog
target unknown/install=false giữ nguyên. Hai NIC presence chưa là routing/firewall
evidence. Không suy bare MemTotal thành ngân sách RAM của cả gateway.

Tiếp theo: Linux boot/environment/layout readback có provenance và one-owner
privileged effect gate; signed inactive install/trial/health/fallback và pairing
config/data trước chốt OTA. Kernel hiện có MTD/CFI dạng module, cần package tương
ứng; loop/squashfs builtin, dm-verity module. Không fallback caller JSON thành
actual source khi thiếu driver. Full application Debug/Release/sanitizer/ARM/QEMU
gom khi nối luồng CP2, không chạy trong checkpoint firmware-only này. C4C2 SIGCONT
reliability vẫn mở; không đóng bằng boot spike. Không board/tunnel/host block writes.
