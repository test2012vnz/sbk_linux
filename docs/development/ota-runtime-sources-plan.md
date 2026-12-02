# C4D3 — Linux system facts và persisted startup files

Ngày01/12/2026, tự duyệt theo quyền active. C4D2 đã terminal/reaped, source574
SHA1c1983b42c8b7f2c4cee983891edc401705932024a7c69d7afc2d5c20f6cbaa1 có70 unit
và12 actual-signed LAB cases; lượt trước là progress. Không build/test live.

## Mục tiêu và scope trước source

Gom hai nguồn thật vào updater storage collector: facts Linux/self ELF/libc/RAM/
boot/time-namespace, và protected startup files match đúng raw digests đã apply
trong Supervisor receipts. Sau đó kiểm cùng original500ms window với actual
owner IPC/journal/backend. Không lấy platform labels từ policy làm measured fact.
Running PID/executable proof phải do Supervisor owner đo, không thêm quyền
ptrace vào updater; phần đó và protected producer channel/boot còn bước kế tiếp.

Files dự kiến: public runtime_sources.hpp và Linux implementation trong platform;
private update_file_support.hpp tách FD/clock guard hiện hữu để dùng chung, không
đổi guard semantics; release_files.cpp thêm bounded protected startup reader và
CMake; app source_catalog.hpp/.cpp/lab_main.cpp để nối capture/report; unit tests
runtime sources/source catalog, integration gateway_update cùng provisioning config;
schema/fixture catalog settings và reader declaration khi cần; technical/SESSION.
Đọc fixtures/build graph trước sửa từng phần. Không commit/push/board/tunnel.

## Thiết kế và tương thích

1. Native system view private-constructed: LinuxHostClock actual boot/time ns,
   mount namespace, uname, ELF64 little-endian machine của /proc/self/exe, loaded
   libc version khi supported và MemTotal/MemAvailable KiB từ bounded proc input.
   Không suy uname.machine là compiler ABI hoặc coi MemAvailable là reservation.
   Probe thực, không policy JSON→observed facts; check original clock/window và
   actual boot/ns/self-exe/immutable system identity trước/sau. Memory available
   biến động hợp lệ, không đưa vào CAS identity. TTL≤500ms, fenced, serial owner.
   Rootfs digest/verity/layout/bootloader/A-B capabilities vẫn unknown.
2. Protected startup view giữ actual root/parent/leaf FDs, tối đa8 files16KiB,
   expected raw SHA từ applied receipts. IDs/paths/hash unique/canonical, no
   symlink/FIFO/hardlink/unsafe owner/mode; window trước/sau/mỗi read, same root
   checks đã có. Không giữ raw config/secrets trong output/view. File mismatch
   không tự đổi applied metadata hoặc retry với hash khác.
3. Settings v1 giữ byte/API behavior. V2 opt-in thêm protected startup root và
   component→relative paths cho manager/runtime/connector; trusted authority UID0
   do bootstrap chọn, không nhận UID từ document/bundle. Old readers reject v2;
   signed startup reader declarations phải phản ánh supported1..2 và compatibility
   gate không tự coi old1 là reader2. Schema/fixture/tests/docs đồng bộ.
4. Collector v2 lấy system/startup before, remote/local owners theo flow có sẵn,
   recheck before return và clamp valid_until. Chỉ báo startup_files_match_receipts
   khi actual files khớp; persisted_startup_verified/catalog_complete/install_authority
   vẫn false do producer/PID/boot/installed composition chưa đủ. V1 giữ legacy
   behavior. Không thêm context/listener/thread hoặc owner persistent mới.
5. Runtime PID source tiếp tục dùng receipt từ Supervisor hiện hữu; không gọi
   unprivileged /proc peer read rồi giảm quyền kiểm để đạt. Đợt sau bổ sung actual
   PID/starttime/executable binding qua protected Supervisor evidence và signed
   current tree; không nhận parsed PID hay applied digest là proof running image.

## Checkpoint nhóm

Viết native views + updater wiring + tests/fixtures/technical trước một incremental
Debug build nhóm targets. Unit parser/source lifetime/file tamper/CAS và process
updater + gateway actual v2 dưới UID21005/groups[21001]/cap0/NNP. C4C2 recovery
issue phải giữ nguyên diagnostic/gate, nếu lặp thì điều tra cause, không nới timeout.
CP2 mới gom sanitizer/Release/ARM/full Debug/QEMU256MiB hai Ethernet WAN/LAN sau
khi actual target/startup luồng nối xong; không build variant từng helper.

Checkpoint native đã chốt [technical/evidence](ota-runtime-sources.md): source580
SHAdd52edf017a504349f1601d43f523ec7765a0cad61f6d5d5c5b36c5225266fc5,18 inputs
đổi so C4D2. Một group build51,567s,97 unit mới/legacy updater12,189s/gateway101,835s/
signed12cases2,373s đều đạt. Collector xác nhận v2 actual facts và startup tamper/
restore thực, không skip/gắn native memory thành guest256MiB. Job85624 terminal
exit0, freeze nhả; không sanitizer/full/ARM/guest/CI/commit/push. PID/producer/
current-rootfs/boot authority và target assembly chưa xong, C4C2 reliability vẫn mở.
