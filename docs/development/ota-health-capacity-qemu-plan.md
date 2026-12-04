# RL09 — QEMU integration cho preinstalled health capacity

Ngày04/12/2026. Bước tiếp theo của P0 tự triển khai đã duyệt, sau
[native mode5 CP1](native-health-capacity.md). Không tự commit/push, không ghi
block device host/board. QEMU ARM64 RAM256MiB, đúng hai NIC WAN/LAN; tunnel sau.

## Mục tiêu và phạm vi

Chạy actual native mode5 qua signed install, U-Boot boot, full gateway health
confirmation và cold boot. Dùng standard generation sequence5boot A0→B1→
B1cold/installA2→A2→A2cold, hai signed installs và bốn native confirmations;
không dùng fixture để thay Parent grant/readback hoặc sửa counters từ host.
Đây là CP2 health-storage component, không thay final COW/fallback/fault matrix.

Files dự kiến: tools/qemu/run-ota-signed-install-lab.py, ota_generation_lab.py
và helper/audit riêng nếu cần; tests/integration/gateway_rauc_health.py,
gateway_generation.py, unit observer/golden regressions; Bank/installer/native
health diagnostic getters/events khi cần chứng minh thứ tự preallocation trước
effect và actual storage mode. Technical/evidence/SESSION đi cùng source.

Thêm opt-in flag QEMU generation-health-capacity, chặn mode không phù hợp trước
package/boot. Signed image marker riêng bind actual staged Owner SHA; guest
chỉ chọn mode5 khi marker hợp lệ và generation mode. Default/R9 harness/image
vẫn giữ riêng, không sửa frozen source/images/evidence để nhận pass code mới.

Native installer emit preallocation-ready event trước disarm, chứa generation/
job/ledger SHA. Guest/native storage diagnostics và audit đối chiếu final
manifest↔preallocation SHA, original manifest/binding/intent/plan/receipt/good
inodes, op/gen/revision/boot và order of events. Sau cold boot phải reopen cùng
bank, dùng session tiếp theo, giữ config/identity/history pair. Không chỉ tin
counter trong report hoặc serialized inventory mà bỏ actual native evidence.

## Build và kiểm thử

Gom source/harness/observer regressions rồi CP1 Python tests và incremental
affected native actors; reuse cache/app package nếu exact inputs vẫn khớp.
CP2 gom memory/parser ASan subset cho C++ batch, ARM Release actors và actual
QEMU cohort. Không full Debug/Release/ASan/TSan matrix sau mỗi file. Cache/ELF/
source/profile/kernel/rootfs/dependency/checksum có evidence riêng theo target.

Preflight Windows C actual headroom; image gate6GiB giữ nguyên, native guard
3,75GiB. Không xóa R9/reader/current caches để lấy pass. Runner có bounded
disk growth/deadline, giữ original regular images/NOR/journal và frozen source.
Chỉ audit disposable copies và read-only quiescent disk, không ghi host devices.

Nếu positive QEMU lộ lỗi thì sửa cùng codebase +regression trực tiếp rồi chỉ
chạy lại affected checkpoint; không suy timer/driver/power-cut/eMMC/HIL từ QEMU.
Thiếu full global job metadata/source/readers/reset/cancellation/floor hoặc
fault/cold fallback evidence vẫn ghi mở; không gạch RL09 từ sequence này.
