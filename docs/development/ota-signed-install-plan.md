# U3D5 — cài signed inactive image và boot trial trên QEMU

Trạng thái02/12/2026: nhóm A đã build/test/actual QEMU install và independent
journal/artifact audit đạt sau phục hồi WSL. [Checkpoint](ota-signed-install-checkpoint.md)
giữ lỗi finalization cũ và evidence resume không rebuild. Trial/full-app/config-data
pair còn mở.

Ngày02/12/2026, tự duyệt theo quyền triển khai P0 active. Bắt đầu từ actual RAUC
Mark/recovery [U3D4B](ota-rauc-effect-checkpoint.md), không dùng LAB grant làm main
updater admission. Đích vẫn là signed install/trial/full-app health/config-data
pair; checkpoint cài image là bước thực hiện trong chuỗi đó, không thay toàn mục tiêu.

## Nhóm A trước sửa source

1. Thêm mode/runner signed-install LAB riêng, dùng chung prepare/probe/ELF closure,
   kernel/rootfs ARM64 và U-Boot đã pin. Boot A ổn định, B disabled. Chỉ disk B được
   guest ghi; A/boot/payload disks readonly, journal16MiB riêng. Host chỉ tạo file
   mới dưới private /var/tmp, không mount/loop/block/MTD host.
2. Pin thêm linux-modules package cùng kernel, lấy dm-verity/RTC cùng dependency
   closure và builtin list; RTC PL031 thật cấp UTC cho certificate verification.
   Không giả thời gian, bỏ verify hoặc dùng signing-time thay current UTC.
3. Build bundle verity chứa actual candidate B ext4 bằng pinned RAUC host, key LAB
   private ngoài source/evidence/guest. Public CA và bounded Root-owned LAB policy
   khóa candidate hash/size/compatible. Không chép production release fixture giả
   thành installed metadata hoặc nhận policy đó là full signed product admission.
4. Native C++ Root coordinator giữ owner lease, private D-Bus/RAUC instance SID và
   fixed-role launcher. Actual installer cần trusted Root/mount capability; khác
   với unprivileged Mark-only service B. Không tuyên bố đây là sandbox production.
   Root kiểm UID/GID/SID/pidfd/message credentials ở custom client. Chỉ cho
   set-state B bad khi native counter đã0; không mutation NOR hoặc auto activation.
5. Actual RAUC Install dùng dm-verity/signature/current UTC và raw image copy vào
   inactive B; activate-installed=false. Chạy wrong-CA và payload-tamper negatives,
   kiểm failure reason, active A hash/NOR unchanged và B vẫn disabled. Không giả
   định mọi payload fault bị chặn trước byte ghi đầu: slot failed vẫn disabled.
   Positive phải RAUC thành công, quiesce và hash readback toàn B bằng candidate,
   persisted receipt fsync; status alone không đủ. Đo memory samples tách peak.

## Phạm vi và kiểm thử

tools/qemu module packaging/new signed-install runner và helper; dependencies lock;
tests/lab native installer/launcher và CMake/process/policy regressions;
tests/qemu new init; technical/README/SESSION/evidence. Chưa đổi main update-agent
install authority, file config/schema của Manager, UI hoặc unrelated user files.
LAB policy mới version1, fresh images; không migration production data.

Gom code/tests/docs trước một nhóm native incremental + direct tests và ARM helper
build, reuse firmware/RAUC/hook khi source không đổi. Actual QEMU256MiB/two NIC
và independent raw image/read-only journal audit. Không full matrix mỗi sửa.
Sau A nối activation/actual trial/fallback, rồi full-app/catalog/config-data pair
và boundary sanitizers/CP2. Chưa commit/push/CI/board/tunnel. Single NOR powercut,
production runtime isolation và C4C2 SIGCONT reliability vẫn gate riêng.

## Nguồn thiết kế

Pinned RAUC1.15.2 source install.c: default installer gọi mark-bad trước copy,
activate-installed=false giữ target disabled sau copy. Current public docs chỉ
tham khảo [activation](https://rauc.readthedocs.io/en/latest/using.html) và
[reference](https://rauc.readthedocs.io/en/latest/reference.html); hành vi được kiểm
trên source/artifact pin, không lấy latest docs thay runtime evidence.
