# C2B3 — checkpoint recovery/retention trên QEMU đã đạt

Ngày02/12/2026, theo [plan](ota-native-health-recovery-plan.md),
[technical](ota-native-health-recovery.md), quyền tự triển khai P0; chưa commit/push.
Evidence cuối build/evidence/ota-u3d5c2b3-native-recovery/r2/, source667 SHA
6696fa3f31994412b86c09c625e6aed96f49e0f05bdbd4e98d0a7d7b0bf066cb.
`checkpoint.json` khóa source/artifact/audit và jobs terminal/reaped.

R1 native incremental44,660s/ARM65,899s đạt. 9 retention cases đạt9,595s, 5 CTest
groups trực tiếp đạt7,014s. ASan/UBSan riêng helper bị ảnh hưởng: build24,946s,
9 cases đạt38,848s với leak detection; không full matrix hoặc TSan không liên quan.
Gồm241 entries catch-up vượt quota cũ128, pending/pins, unsafe metadata/lease và
cut points staging/rename/fsync/unlink cùng standalone-admission transaction.
Đây là native process/IO-cut model, chưa powercut eMMC/HIL.

Actual QEMU256MiB/hai NIC đã qua A owner _exit86 sau raw readback trước receipt,
và B mất reply sau durable receipt. Owner/main mới cùng boot giữ job/op, new main
confirm_calls0 và NOR SHA không đổi qua restart; A có reconciled receipt với
observed_exit=null, B dùng receipt có sẵn. R1 terminal1
ở cold3 trước Root owner: history đạt quota512, archive_ready=false đúng policy.
Replay journal chỉ trên private copy xác nhận đúng boot lỗi và DB512 records,
quick_check ok, image gốc SHA không đổi. Fixture recovery được cấp1024 records
cho6 boots; default512/page/cache và health gate giữ nguyên. R2 reuse9+9 native/
ASan qua delta chỉ gateway_image_boot.py và binary pins; native/ARM no-work
0,871/0,820s, packaging2,725s, runtime/composition2 CTest groups đạt10,246s.

R2 actual QEMU đạt995,015s: A crash/resume, B lost-reply/resume và4 cold B boots.
Tổng6 boot,8 owner instances,6 physical health operations; hai main resume giữ
job/op, confirm_calls0 và không thay NOR SHA qua restart. Sáu v4 snapshot đọc trực
tiếp từ protected files trước GC khớp canonical raw hash và final stored records.
GC retire12 files, tối đa7 entry sau GC (trước admission/intent/receipt của boot
mới); final journal giữ2 cặp v4 cho boot trước đang pin và boot vừa confirmed.

Independent read-only audit đạt: final NOR CRC/sector SHA và marker khớp receipt;
kernel/4 apps/Root helper trong A/B khớp artifact, readonly disk và journal image
không đổi bởi audit. Config/identity/archive branch khớp, SQLite quick_check đạt,
671 samples được giữ. 222 RAM samples: minimum MemAvailable127932KiB và maximum
all-process PSS79209KiB, không peak/reservation/swap/OOM gate. Clock instruction,
không physical timing. Không build/test lại sau các chỉnh sửa chỉ Markdown.

Root settings version1 giữ defaults, version2/fault chỉ với thêm marker QEMU LAB.
Wire1/guard3/records4 không đổi; metadata GC format1 mới và reader compatibility
khác version chưa được nghiệm thu. Reconcile hiện exact sector trong same boot;
không suy powercut/reboot đã đổi counter tương đương cùng boot. Production install
admission, cancel-after-grant/first erase, reciprocal update/data-reader rollback,
full matrix, board/HIL và tunnel còn mở. Không CI/commit/push mới.
