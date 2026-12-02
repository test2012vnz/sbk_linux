# Native health recovery và retention trong QEMU

Triển khai theo [plan](ota-native-health-recovery-plan.md); kết quả native hoặc
fault model không thay actual QEMU proof. C2B2B đã có actual grant/confirm/fallback;
checkpoint C2B3 đã đạt actual QEMU crash/reply-loss/4 cold boots và raw audit,
chưa nhận là production admission hoặc powercut.
Kết quả thực tế trong [checkpoint](ota-native-health-recovery-checkpoint.md).

## Metadata và quota

Root owner giữ lease và preflight native image/config/boot trước GC. Helper
rauc_health_retention scan tối đa256 file regular, private0700 directory và0600
file, đúng uid/gid/nlink, không symlink/hardlink hoặc tên/schema lạ. V4 pairs và
saved admission phải khớp; legacy install/activation giữ lại. Giữ current boot,
boot/op của actual SBK_HEALTH marker và mọi pending; không dùng UTC hoặc mtime
để suy tuổi dữ liệu. Marker phải còn có matching intent/admission trong journal.

Sau GC tối đa124 entries, dành4 entry cho admission/intent/receipt và transaction
tiếp. Mỗi batch tối đa12 file, terminal pair cùng batch; admission chỉ dọn khi hết
refs. `health-gc.next.json` ghi/fsync, rename NOREPLACE thành `health-gc.json`,
fsync directory trước unlink. Manifest format sbk.edge.native-health-gc/version1
ghi name/SHA/boot/op, toàn bộ batch được kiểm trước unlink đầu. Sau unlink fsync
directory rồi bỏ manifest và fsync tiếp. Restart bỏ staging chưa commit hoặc
hoàn tất manifest committed sau recheck pins/hash. Unknown/conflict/quota pending
không giải được vẫn fail closed. Header uid/gid option phục vụ unit fixture;
actual Root owner luôn truyền uid/gid0, không nhận giá trị đó từ client JSON.

Native CP1 có9 cases, gồm catch-up241 entries, pending/scan limits, lease, metadata
không an toàn và8 cut points/standalone-admission transaction. Native và ASan/UBSan
đạt; đây là process/IO-cut model trên file temp, không powercut thật. Source/binary
pins, actual QEMU và raw audit được khóa trong checkpoint liên kết phía trên.

R1 extended boot scenario đã phát hiện fixture history512 đủ cho4 boots nhưng đầy
ở cold3 của bài6 boots. Journal image gốc giữ nguyên SHA; replay trên bản sao riêng
xác nhận đúng boot lỗi, SQLite quick_check ok/count512 và connector.archive_ready
false. Recovery marker nay chọn max_records1024 riêng fixture, default512 và
max_db_pages/cache giữ nguyên. Không ACK giả, xóa lịch sử hoặc coi pressure là GOOD.
Probation timeout ghi bounded health checks và archive counters. Production boot
policy khi archive pressure và production install admission chưa được giải quyết
chỉ bằng điều chỉnh fixture này.

## Fault và same-boot resume

Default Root settings version1 giữ nguyên. Chỉ image có protected LAB marker
`/etc/sbk-health-recovery` mới nhận settings version2 với field fault closed-set
after_readback/lost_reply. Mọi role vẫn bị chặn ngoài QEMU LAB trước native state
hoặc device access; không mở chế độ fault qua Web/IPC của sản phẩm.

after_readback dùng điểm cut sau effect child đã quiesce và exact raw readback,
trước receipt; owner _exit86, main chịu parent-death SIGKILL. lost_reply shutdown
channel sau durable receipt, không dùng ACK làm receipt. Coordinator chờ main
pidfd death và probe lease, kiểm original intent/NOR/Core confirm-intent rồi mới
restart owner. Root config fault được bỏ cho owner mới; native digest không đổi,
admission/job/operation giữ nguyên, main có PID/channel mới và resume Core journal
RAM cũ. Root reconcile chỉ được thêm receipt từ exact readback, không grant lại.

Root phát health_resume event sau actual receipt/readback với original requester,
new main PID và physical_dispatches_this_process0. Main mới phải confirmed với
confirm_calls0; NOR SHA không đổi qua restart. Journal Core chỉ giữ qua restart
cùng boot; cold boot có fresh job/op và original request window riêng.

Runner opt-in --health-recovery cần --health-owner, running gateway package và
confirm trial; không thay defaults. A thử cut sau readback, B thử lost reply,
sau đó4 cold B boots để vượt attempt counter3. Fault đã thực hiện được ghi vào
hai file riêng dưới /state/health-recovery để cold boots kiểm luồng bình thường.
Coordinator đọc v4 records/NOR thực tế và xuất snapshot public qua serial trước
khi retention của boot sau dọn chúng; snapshot không có secret/control replay.

## Giới hạn

GC/recovery trong fixture cùng reader current/fallback; chưa cross-version GC
compatibility. Reconcile hiện chỉ exact same-boot sector; bootloader đã đổi counter
sau reboot không được mặc định suy ra một receipt cũ. Real powercut, cancel sau
grant/first erase, reciprocal update/data-reader rollback, install admission,
full matrix và board/tunnel còn là gate riêng. Không ghi block device host.
[C3A](ota-writer-commit-checkpoint.md) đã kiểm sáu primitive ca ở hai phía logical
commit, gồm owner chết khi writer giữ lease. Đây chưa là recovery của durable v4
intent không có effect; không thay bằng chứng actual Main500ms của C2B2B/C2B3.
