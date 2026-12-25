# Phục hồi phiên đọc giờ của Connector

Triển khai04/12/2026 theo [kế hoạch](ota-time-client-recovery-plan.md), native
checkpoint đã đạt; sanitizer/ARM/QEMU còn mở. Đây là lifecycle của consumer trong cùng process; không
đổi time DTO, IPC wire/feature/role, validity1500ms, bracket1ms, discontinuity5ms
hoặc deadline6s của QEMU health observer.

## Ownership và ràng buộc

TimeClient main owner giữ Client bằng unique_ptr. Chỉ consumer này gọi time
read/archive catalog; không enqueue hoặc replay control. Khi ClockFailure là
sample_unavailable/bracket_too_wide, xóa published view, stop/join và hủy socket
owner cũ, rồi tạo Client mới sau250/500/1000/2000ms. Tối đa4restart liên tiếp;
chỉ TimeStatus mới được chấp nhận reset ngân sách. Không reset latest snapshot
anti-replay: equal sequence không cấp lại view sau lỗi, older sequence/
generation/sample trong cùng epoch bị từ chối. Epoch mới vẫn theo contract cũ.

TimeClock tồn tại suốt lifetime TimeClient, chung cho IPC và ArchivePublisher.
Nó giữ boot ID/time namespace và ClockGuard baseline qua các lần thay Client;
missing/overwide sample không xóa baseline. Identity, invalid sample hoặc
discontinuity latch vĩnh viễn; lỗi thật trong cửa sổ backoff cũng không được
phục hồi bằng phiên mới. Getter view/utc từ chối khi guard đã latch. Source
injection chỉ constructor C++ cho test/adapter, không có runtime setting để
bỏ kiểm clock. Mutex chỉ bảo vệ guard; source sample thực hiện ngoài mutex.

ArchivePublisher phân loại lỗi clock; transient failure có thể retire cả
publisher/client. Binding worker/hardware giữ tới detach, tạo publisher mới
trên cùng worker, không mở thêm DB hoặc physical transport. Future cũ bị bỏ,
archive catalog chỉ là metadata; worker vẫn sở hữu I/O. detach và stop hủy
binding; caller phải giữ worker sống đến detach như lifecycle trước đó.

## Chẩn đoán và xử lý lỗi

IPC manager-config Client/Server cung cấp readonly `clock_failure()` đọc chính
atomic latch đã có; enum/name local không là wire field. TimeClient status có
current/last clock cause, optional numeric CodecError, reply_received, restart
count/pending/exhausted/stopped, sequence/view/sample age. CLI LAB Connector
mode `time_status`, Manager `time-status` thêm ipc_clock_failure. Không trả key,
secret hoặc nội dung config.

Từ B6, Connector thoát với mã lỗi nếu phiên UTC hết ngân sách khôi phục
hoặc gặp lỗi clock đã latch. Khi IPC trả `clock_unavailable` mà chưa có
lỗi continuity, TimeClient dùng cùng ngân sách phục hồi hiện hành để
thay phiên đọc. Archive giữ cùng worker và cơ sở dữ liệu qua các lần
thay phiên.

Post-confirm InstalledHealth ra quyết định failure trước callback probe. Hai
CLI probe Manager/Connector mỗi lệnh timeout2s, lỗi chỉ ghi exception type;
probe không được cứu failure, nới cutoff hoặc thay exception gốc. Không đổi
startup/production admission bằng diagnostics. QEMU R1 đã thất bại vì time_ready;
chưa đủ log để khẳng định clock sampling là nguyên nhân.

## Kiểm chứng dự kiến

Target `sbk-edge-connector-time-tests`: missing/overwide recovery, fresh sequence,
fatal latch/suspend trong recovery, backoff/quota4, stop, same archive worker.
Manager IPC transport và time process tests kiểm tương thích; observer unit
giữ failure/cutoff khi probe thành công hoặc lỗi. Incremental build chung nhóm
affected targets, ASan subset cho lifetime, ARM/package và fresh QEMU R2 sau
native checkpoint. Kết quả thực tế sẽ bổ sung sau khi chạy; không nhận R1 là pass.

## CP1 native đã chạy

`build/evidence/time-client-recovery/native4/`:9/9consumer clock/recovery,
16/16ManagerConfigTransport/Lifetime,49/49Python generation/health observer,
2/2CTest archive-catalog-process và gateway-time-service-process đạt. Build
incremental cuối19,667s; time tests6,088s,IPC9,265s,Python0,479s,process tests
95,01s (archive12,28s/time81,11s). Source inputs trong checkpoint giữ nguyên;
manifest theo dõi apps/libs/platform/tests/tools/packaging/cmake và CMake root,
không tuyên bố toàn bộ external dependency closure. Cache Debug/development
960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
Time ELF943debc66a124079d39ff72d028aafc04c7db9dabed2ffda8e8f72569cafc464,
IPC ELFce1c088d27fee331afe1ee88fcc26c28aee8a18bcfd90009423cc37e19f77989.
797local source inputs được theo dõi ở native4.

Giữ các failed attempts: native1 lỗi namespace ErrorCode trong test;
native2 thiếu fixture umask cho protected socket; native3 đặt umask trước
mkdtemp làm thư mục mất execute bit. Native4 tạo roots0700 trước, sau đó áp
umask0177 cho socket, giống fixture IPC hiện có. Không nới endpoint/clock policy
để lấy pass. Native4 chưa là ARM/package mới/QEMU R2 hoặc kết luận root cause R1;
kết quả sanitizer tiếp theo ghi bên dưới.

ASan/UBSan `asan1/` đã đạt9/9/no skip/no diagnostic, build12steps89,122s,
XMLtest6,244s. Actual compile command có -fsanitize=address,undefined;
ASANdetect_leaks/halt_on_error và UBSANhalt_on_error/print_stacktrace đã bật.
ELF465269e485a1f8e12a6e5d5d11fae74105391f6e85bc50f41175c17b5c001a7e,
cache9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9.
Observed inputs mở rộng config/schema/dependency lock giữ SHA trước/sau;
không tính là full matrix, ARM/guest/HIL hoặc root cause R1.

Headroom:44,389s copy/hash/verify rồi retire2.270.391.592byte idle ASan test
executables, archive riêng trên D. Không xóa source/.o/.a/dependency/LAB actor
hoặc root-reader/manager-config/current-time tests. Có manifest exact path/SHA,
có thể restore hoặc relink từ object; không làm symlink đổi execution identity.
C actual trước/sau ASan9.665.220.608→9.665.114.112B; giữ floor6GiB/growth1GiB.
Giải phóng ext4 không là Windows compact/reclaim. ARM/package/QEMU R2 còn mở.

ARM `arm1/` đã terminal đạt439,574s/61Ninja steps;16/16actual AArch64 ELF,
baseline16ELFs đã copy/verify sang D trước overwrite cache, observed source
inputs giữ nguyên. Actual Release/development flags trong compile-commands;
cache4dbda332ab5f9c870c2d3b16fac49a6d8838e792a79ad8236153890ae6cd367d.
C9.656.823.808→9.655.795.712B. Bốn app và ba runtime tools cùng chín image
actors đã rebuild bằng dependency graph. Đây chưa là production hoặc boot pass.
Package mới và QEMU health-capacity R2 chuẩn bị riêng; không sửa/resume R1.

Package fresh `sbk-edge-time-recovery-package-r2` đạt3,293s; actual stripped
4app tổng25.390.320byte, package metadata SHA
86e0cc7791444d8b2ece0410308d59f69e58ca4ca9a9fcce32eb08d1a9c6a8f4.
Runtime462fa0b8…,Manager6bfc9890…,Connector93e70230…,Updaterfdcb3468…;
full hashes và closure trong prepare1/gateway-package.json. R7 giữ metadata SHA.

Image prepare38,826s, sources/artifacts giữ nguyên, fresh private R2/frozen
source: manifest2ab2fb2533a6d495b5ef0cc8a0b4adf5cee5459f46e711540bb29e14cf89cad2,
ZIP5fa613786f22a991362bae3243eaaa1be94c341abea56be637e4f848b45a7d05,
inputs498cbbec92d41b8b8bd85699d340a796ab95e2670de9d4d221a71912a9b71afa.
C9.652.097.024→9.651.818.496B; ext4 reused space, không compact thêm. Image
prepare floor6GiB/budget2,5GiB như plan; actual run floor6GiB/budget2GiB.
R2 đã terminal đạt1097,199s (driver1087,671s),5/5boot/hai installs/bốn native
confirmations, RAM256MiB/2WAN-LAN/instruction clock. Không forced cleanup/orphan,
source seal và R1 raw hashes giữ nguyên; actual report giữ COW/fallback/retention/
power-cut/production/boardfalse. Sau terminal13raw image hashes giữ nguyên;
raw journal sạch, bốn original-inode sessions/empty allocated outcomes đúng,
không cần journal replay. Chi tiết tại [QEMU technical](health-capacity-qemu-integration.md).

R2 vượt điểm R1 lỗi time_ready nhưng không đủ log từ R1 để khẳng định nguyên
nhân. Native injected faults chứng minh chính xác cơ chế recovery/anti-replay;
QEMU positive là integrated functional evidence, không chứng minh actual R1
clock cause hoặc timing/driver/eMMC/board. Không thêm reconnect tương tự cho
control/activation clients: các client đó giữ authorization/proof lifetime riêng
và phải được coordinator revalidate, không được hồi lease bằng phiên mới.
