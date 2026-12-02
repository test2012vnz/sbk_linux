# Checkpoint C2B2B — native main tới Root RAUC health owner

Ngày 02/12/2026, theo [plan](ota-native-health-owner-plan.md) và
[technical](ota-native-health-owner.md), chưa commit/push. Source663 SHA
bf843b81f07a08d91a9300e8bacded86bd9713c3b010213325cab201a89fd9ad.
Evidence: build/evidence/ota-u3d5c2b2b-native-owner/r4/.

## Đã kiểm chứng

- Native incremental 21,516s, ARM 28,081s; 22 source/storage cases và 5 nhóm CTest
  đạt. Channel process gồm regression ancestor 0711 bị từ chối và layout 0755
  bootstrap được bằng UID/GID21005; journal0700/lock0600. Không full matrix.
- QEMU confirm 558,451s đạt ba boot A→B→cold B, RAM256MiB và hai Ethernet WAN/LAN.
  Mỗi boot có fresh job/operation, actual updater qua inherited authenticated
  channel tới Root owner, hai health gates và scoped RAUC Mark-good trong original
  request500ms; actual child quiescence/readback và protected intent/receipt v4.
  Không dùng file-backend updater để thay authority vật lý; catalog trước handoff
  và main install admission vẫn tách rõ.
- Audit read-only độc lập trên disk đã dừng: CRC/final NOR sector SHA khớp receipt,
  ba cặp v4 đúng job/boot/operation/requester/binding/deadline/native digest và
  saved admission; actual kernel, bốn app và Root helper trong cả A/B khớp artifact.
  Disk readonly không đổi. Identity, primary/polling/time stores và archive branch
  khớp owner references; SQLite quick_check đạt, 365 sample tại thời điểm audit.
- 121 RAM samples của ba boot: MemTotal209348KiB, minimum MemAvailable127896KiB,
  maximum all-process PSS79132KiB. Đây là số đo scenario, không peak/reservation,
  swap/OOM gate hoặc cam kết phần mềm production chạy mọi tải trong256MiB.

## Kết quả fallback và phần còn mở

QEMU fallback r4 đạt 699,415s với bốn boot A→B lỗi→fallback A→cold A. SIGSTOP actual
Runtime trên B: boot lỗi không có physical confirmation/intent; hai boot A sau đó
có fresh job/op và reset đúng counter qua actual main/Root/RAUC. Independent raw
audit đạt: ba cặp v4, final NOR CRC/SHA và marker khớp receipt; B counter giữ 0,
A counter3, BOOT_ORDER vẫn B A. Kernel/4ELF/Root helper/config/identity/archive
khớp; SQLite quick_check đạt, 419 sample tại thời điểm audit.

Nhánh fallback có 155 RAM samples, minimum MemAvailable127668KiB và maximum
all-process PSS81001KiB. Tổng hai nhánh276 samples, 7 boot và 6 physical health
confirmations; không có confirmation cho B lỗi. `checkpoint.json` chốt source/
artifact hashes, hai raw audit và tất cả jobs terminal/reaped. Không còn QEMU hoặc
compiler của checkpoint chạy ngầm; không chạy lại build/test sau cập nhật Markdown.

[C2B3 recovery/retention](ota-native-health-recovery-plan.md) là kế hoạch, chưa
triển khai. Hard quota128 hiện có thể làm startup fail closed sau nhiều boot;
terminal GC, actual v4 owner-crash/lost-reply recovery và repeated boots hơn counter
chưa nghiệm thu. Cancel-after-grant/first erase, reciprocal update/data reader
compatibility, production install admission, full matrix và board/powercut vẫn mở.

Đoạn trên là trạng thái tại source/checkpoint C2B2B. Sau đó
[checkpoint C2B3](ota-native-health-recovery-checkpoint.md) đã đạt GC, actual
same-boot crash/lost-reply recovery và4 cold boots; các gate C3 còn mở được ghi
trong checkpoint mới, không suy từ kết quả này thành production readiness.

Clock của scenario là instruction clock, không physical timing. Không nghiệm thu
board/HIL hoặc tunnel, không OTA/flash host block device, không CI mới/commit/push.
