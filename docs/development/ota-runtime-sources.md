# C4D3 — actual Linux facts và startup file equality

Đã triển khai và kiểm native checkpoint theo [kế hoạch](ota-runtime-sources-plan.md).
[Installed pair](ota-installed-pair.md), owner inventory và file backend giữ
nguyên giới hạn; không có production install/actual A-B proof mới.

## Native system boundary

`capture_linux_system` tạo private immutable ObservedLinuxSystem từ native syscalls:
actual LinuxHostClock boot/time namespace và MONOTONIC/BOOTTIME bracket≤5ms,
mount namespace, uname, ELF64 little-endian header của /proc/self/exe, loaded GNU
libc version khi supported, MemTotal/MemAvailable KiB. ELF machine và libc của
chính process chứng minh ABI self cho AArch64/x86-64 GNU; không suy ABI từ uname.
Các machine/libc khác giữ ABI rỗng, không giả định compatible.

Meminfo chỉ đọc fixed procfs path, kiểm filesystem PROC_SUPER_MAGIC, cap16KiB;
parser không chấp nhận duplicate/overflow/zero total/sai đơn vị hoặc available
lớn hơn total. MemAvailable optional và biến động hợp lệ, không thuộc CAS identity.
Đây là số kernel hiện báo, không là cgroup limit, reservation hoặc chứng minh toàn
OS/apps đủ RAM256MiB. Native host memory không thay phép đo guest/board.

View giữ self executable FD/stat và original Guard; check lại actual boot/ns/
kernel/ELF/libc/total memory/self-exe identity, TTL≤500ms, lỗi làm fenced, không renew.
Clock object sống lâu hơn view, capture/check cùng serial owner; không thread,
listener, write kernel/sysfs/device. /proc/self/exe và namespace magic links là
nguồn kernel cố định có chủ đích, không pathname từ bundle hoặc API. Guard/FD
được tách private header dùng chung với release files, semantics không đổi.

Compatible board/CPU instruction conformance, rootfs digest/dm-verity/layout/
bootloader/active/fallback slot/A-B capabilities vẫn chưa được chứng minh bằng
nguồn này; platform declarations không tự chuyển thành actual facts.

## Protected startup files

`capture_startup_files(root,authority_uid,bindings,window)` nhận root/UID từ trusted
bootstrap và expected raw SHA từ applied receipts; không tự thay expected digest
bằng nội dung file. Tối đa8 bindings, mỗi file16KiB, IDs/paths/digests hợp lệ và
unique. Dùng đúng protected root/parent/leaf pins, no symlink/FIFO/hardlink/unsafe
owner/mode và streaming hash từ single-tree boundary. Không giữ raw config/secrets
trong view/report. Metadata/path đổi sau capture làm fenced, không rehash heartbeat.

Result chỉ chứng minh raw file bytes khớp stated receipt hashes. Producer identity,
schema validation và PID/executable conformance vẫn thuộc owner/Supervisor/target
composition. Không nhận parsed PID/hash hoặc developer stdout là proof running
release. Đo peer process phải ở Supervisor đang quản lý process; không thêm quyền
ptrace cho updater để đi vòng phân quyền.

## Catalog settings và collector

[Schema](../../schemas/update-catalog-settings.schema.json) giữ settings v1 bốn
fields schema_version/hardware/endpoint/keys. V2 opt-in thêm startup.root và exact
startup.files mapping manager/runtime/connector sang canonical relative paths;
không nhận UID/path traversal/duplicate paths. Provisioner authority UID0 được
chọn trong bootstrap code, không từ settings hoặc bundle. Root/dirs/files phải
cho updater UID đọc/traverse theo quyền đã provision, vẫn không group/other write.
Fixture [v2](../../tests/fixtures/update/catalog-settings-v2.json) là cấu hình ví dụ.
Schema chỉ kiểm cấu trúc; C++ còn kiểm canonical paths/numeric types/raw size8192.

StorageSourceCollector chỉ bật native sources khi settings metadata v2 có paths.
Thu system/startup trước local/remote owners, kiểm boot/time namespace khớp IPC,
recheck trước return và clamp valid_until cùng original total window≤500ms. Không
đổi một Manager client/four remote requests, queue/pool8 hoặc quota/cap4 stores.
V1 giữ behavior/output cũ và không làm thêm native I/O; old reader reject v2,
signed startup support fixture cập nhật read1..2 cho sbk.update.catalog-config.

V2 diagnostic thêm linux_system và startup_files_match_receipts:true khi đủ nguồn.
**persisted_startup_verified/catalog_complete/install_authority vẫn false**:
protected producer/PID/installed-current/actual boot assembly chưa đủ. Raw facts
hoặc diagnostic không deserialize thành grant. Source errors chặn cả capture,
không trả config-only ready; restored bytes cần fresh capture, view cũ vẫn fenced.

## Checkpoint và việc tiếp theo

[Verification](../../build/evidence/ota-c4d3-runtime-sources/verification.json)
khóa580 source inputs SHAdd52edf017a504349f1601d43f523ec7765a0cad61f6d5d5c5b36c5225266fc5,
18 inputs đổi so C4D2; base7be91564e60e81596e955ad0841f7b60a1622ade/worktree chưa commit.
Một incremental Debug build chung đạt51,567s. **97 unit chạy mới đều đạt**:
runtime11/files39/sources15/readers32. Legacy ota-update-process đạt12,189s;
gateway-update-process đạt101,835s wall, một CTest không skip. Cả12 actual signed
LAB cases đạt2,373s với fixture reader1..2 mới; không build variant hoặc chạy full
CTest cho từng helper.

[Gateway report](../../build/evidence/ota-c4d3-runtime-sources/native-gateway-report.json)
và collector xác nhận actual settings v2 ở enrolled/process_resumed, boot/time/mount
namespace và self ELF62/ABI x86_64-linux-gnu/libc glibc-2.39/kernel/memory đối chiếu
oracle độc lập. Thay raw manager startup file trong lúc service đang chạy bị chặn;
restore đúng bytes chỉ được nhận qua fresh capture. UID21005/groups[21001], cap0/
NNP theo fixture, cùng client, denials7; lost ACK86/resume zero confirm dispatch,
Manager/Connector stall recovery và archivefault0/quota=false giữ gate cũ. Mọi
authority/completeness flags vẫn false. Report native MemTotal8054420KiB và sampled
updater PSS12460KiB không là guest256MiB hoặc board reservation/performance claim.

Job85624 và collector terminal/reaped exit0, source freeze nhả. Technical cuối chỉ
kiểm nội dung/link/diff; không build/test lại sau Markdown. C4C2 recovery unavailable
trước đó vẫn chưa có root cause/fix, lượt pass này không tự đóng reliability issue.

ASan/TSan/full Debug/Release/ARM/QEMU256MiB hai NIC gom CP2 sau target composition;
không board/tunnel/host block-device/commit/push trong đợt này. Tiếp tục actual
Supervisor PID/starttime/executable và protected producer channel, persisted
startup authority, signed installed-pair/owner/platform aggregate, maintenance/
pins/prepare và U3D inactive install/trial/rollback.

## Bổ sung C4D4

[Protected Supervisor source](ota-supervisor-process.md) bổ sung settings v3,
actual process birth/pidfd/executable metadata và protected receipt producer.
Kết quả C4D3 ở trên là snapshot lịch sử; v1/v2 giữ behavior, full installed/
platform/boot assembly và install authority vẫn chưa hoàn tất.
