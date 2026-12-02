# C2B3 — phục hồi receipt v4 và quota metadata của native health owner

Kế hoạch tiếp theo theo quyền tự triển khai P0. Chỉ bắt đầu source sau checkpoint
actual main→Root→RAUC confirm/fallback C2B2B; nội dung này chưa là tính năng hoặc
bằng chứng nghiệm thu. Môi trường vẫn QEMU ARM64 256 MiB, hai Ethernet WAN/LAN,
không board/tunnel, không ghi block device host, không commit/push tự động.

## Mục tiêu và phạm vi

Không để giới hạn 128 entry làm gateway ngừng xác nhận boot sau nhiều lần khởi
động; không xóa pending hoặc receipt còn được NOR tham chiếu. Khi owner chết hoặc
mất reply sau ghi, main mới phải xác nhận từ readback/receipt thực tế, không gửi
lại một lệnh ghi mới. Giữ nguyên wire1, guard3 và format intent/receipt4; mọi
metadata GC mới có format/version riêng và được bảo vệ như Root journal.

Files dự kiến: tests/lab/rauc_health_owner_lab.cpp, rauc_effect_instance.hpp,
boot_effect_recovery.hpp khi cần; helper retention và unit riêng trong tests;
coordinator/runner/verifier QEMU opt-in, technical docs và SESSION. Không thay
DurableFiles hoặc service config/schema để phục vụ fixture.

## Thứ tự thực hiện

1. **Retention trước startup.** Giữ owner lease suốt scan/GC; scan bounded và
   validate file regular, owner/quyền/link, closed schema/version, tên/operation/
   boot và cặp intent/receipt. Pin current boot/admission, operation mà SBK_HEALTH
   đang trỏ tới, mọi intent chưa resolve và metadata install/activation khác.
   Chỉ retire cặp health terminal thuộc boot cũ, không được pin, cùng admission
   đã hết tham chiếu. Không dùng UTC/mtime/UUID để suy ra "mới nhất"; policy này
   giữ record đang cần cho recovery, không hứa một kho audit lịch sử vô hạn.
2. **GC có recovery.** Tạo manifest GC Root durable với version, danh sách tên và
   SHA trước unlink; batch có giới hạn và fsync thư mục. Sau crash, chỉ tiếp tục
   đúng deletion đã ghi, recheck NOR pins và checksum file còn lại; không biến
   orphan do GC thành pending operation rồi grant lại. Chưa có durable GC intent
   thì không xóa. Quota/entry lạ hoặc conflict không giải được vẫn fail closed.
3. **Actual owner crash.** Fault opt-in chỉ trong image LAB, sau writer đã quiesce
   và raw readback nhưng trước receipt. Reap owner/main, giành lại lease, reconcile
   cùng boot/admission/operation; fresh main dùng Core journal cũ qua resume.
   Giữ native image/config/executable proof; PID main mới không thay job cũ và
   không tạo physical grant thứ hai. Hash NOR và số intent phải chứng minh điều đó.
4. **Lost reply.** Ngắt response sau durable receipt, chờ main/owner dừng, restart
   cùng boot. Main phải đi tới confirmed từ inspect/readback, confirm_calls của
   main mới bằng 0; không coi ACK hoặc một status JSON là receipt vật lý.
5. **Repeated cold boots.** Chạy nhiều boot khỏe hơn boot-attempt counter, kiểm
   fresh job/op từng boot, counter được reset bởi đúng health owner, quota vẫn
   hữu hạn và các owner config/archive/identity không đổi. Negative Runtime health
   vẫn không có intent/physical confirmation, fallback giữ nguyên.

## Tương thích và kiểm thử

GC/recovery mới trước mắt chỉ được nghiệm thu trong fixture current/fallback cùng
reader đã hỗ trợ. Chưa chứng minh reader cũ hiểu GC manifest hoặc orphan sau GC;
không nhận đây là cross-version rollback. Release admission/reader compatibility,
reciprocal A→B→A, cancel-after-grant/first erase và powercut vẫn là gate riêng.

CP0: incremental targets và test retention/recovery trực tiếp, gồm pending/pins,
metadata lạ, symlink/hardlink, full quota và các cut point unlink/fsync. CP1: unit
và process contract bị ảnh hưởng; sanitizer theo boundary/race thực sự thay đổi.
CP2: actual QEMU crash/reply loss/repeated boots, audit read-only raw disk/NOR/v4
records/config/SQLite độc lập. CP3 mới chạy full matrix phù hợp khi đóng nhóm OTA.
Không lặp lại matrix sau từng sửa nhỏ; reuse bằng source/fixture/binary pins.

## Chi tiết triển khai retention trước source

Scan tối đa256 file, quota sau GC tối đa124 để dành4 entry cho admission/intent/
receipt và transaction kế tiếp. Mỗi batch tối đa12 file. Current boot và marker
SBK_HEALTH_BOOT/OP lấy từ kernel/NOR đã validate dưới owner lease; không lấy từ
JSON của main. Admission còn được bất kỳ health record tham chiếu đều giữ. Một
cặp terminal được xóa cùng batch; admission chỉ dọn ở lượt scan sau khi hết refs.

Manifest `health-gc.json` format1 ghi tên/SHA/boot/op của từng file, không đổi
record4. Ghi qua `health-gc.next.json`, fsync file, rename NOREPLACE, fsync directory
rồi mới unlink. Sau xóa các file phải fsync directory, bỏ manifest và fsync lần
nữa. Startup xóa staging chưa commit; manifest đã commit được kiểm pins/hash rồi
hoàn tất trước khi phân loại pending. Mọi cut point giữ được khả năng resume hoặc
fail closed; không tự suy receipt vắng do GC là một operation được phép ghi lại.
Các test cut point là process/IO-cut model, không được nhận là powercut eMMC/HIL.

R1 actual owner-crash/lost-reply và hai cold boots đã qua, cold3 dừng trước Root
owner vì IEC104 archive đầy đúng512 records. Publication đúng boot sau replay
journal trên bản sao riêng cho thấy connector.archive_ready=false; production
quota/health gate xử lý đúng contract hiện hành. Bài6 boots dài hơn fixture4 boots.
Sửa riêng tests/integration/gateway_image_boot.py: recovery marker dùng quota1024,
default512/page/cache giữ nguyên, không xóa/ACK giả lịch sử hoặc nới health gate.
Thêm diagnostic bounded khi probation fail, gồm health checks và archive stats.
Reuse native/ASan/ARM nếu source closure/binary pins không đổi; chạy lại runtime
packaging/native composition bị ảnh hưởng rồi QEMU recovery mới. Production boot
policy khi history pressure và install admission vẫn cần chốt ở gate riêng;
không coi fixture quota lớn hơn là đã giải quyết vấn đề đó.
