# PL10 — chốt gate TSan trên Ubuntu VMware

Ngày 10/12/2026, người dùng cho tiếp tục xử lý TSan, tự kiểm native và cleanup,
chỉ báo cáo trong chat PL10. Scope HTTPS/auth đã được duyệt trước đó; lượt này
ưu tiên toolchain/build riêng, không đổi API, schema, dependency sản phẩm hay
source của OTA/OP02. [Biên bản phần mềm](pl10-software-native.md) giữ các kết quả
native/optimized/ASan/Firefox còn hợp lệ.

## Kế hoạch và điều kiện hoàn thành

1. Tái dùng Clang19.1.1 đã pin trong VM, bind read-only vào namespace riêng.
   Xác minh manifest tool root và source PL10. Chạy clean threaded smoke3/3,
   intentional-race control phải bị TSan phát hiện; không sửa kernel/sysctl,
   không suppression hay bỏ instrument module để lấy pass.
2. Tạo source/build PL10 riêng từ snapshot đã nghiệm thu. C/C++ cùng Clang19,
   TSan ON, ASan OFF, C++20 và Werror. Build hai target unit PL10 cùng closure
   IPC/codec/transport liên quan có instrumentation, thay cách link dependency
   Debug không instrument của lượt GCC trước. HTTP dependency chỉ configure
   khi không nằm trong closure target đang build, không nhận là HTTP full TSan.
3. Kiểm23 ca hiện có: session/expiry/role, JSON/private input, executor startup/
   queue/drain/stop, projection và immutable reader/read-stop. Nếu có finding,
   xác định đúng source/fixture hoặc runtime trước khi sửa trong scope PL10.
   Giữ các ca process/Firefox của source không đổi, không chạy lại full matrix.
4. Lưu compiler/flags/source/dependency/binary hash, log raw và oracle; cập nhật
   technical docs/SESSION, xác minh bản sao Windows rồi dọn scratch/fixture/
   transfer của checkpoint. Giữ toolchain/cache có tham chiếu và không đụng
   artifact của các scope khác.

Snapshot native PL10 cũ có initializer FIEMAP không tương thích strict Clang.
Nếu gặp, ghép đúng delta initializer đã được duyệt/kiểm ở OP02 vào bản source
test riêng: default-declare rồi memset zero, giữ size/alignment/ioctl/ABI và
logic. Không ghi đè file platform Windows hoặc phần sửa khác trong worktree;
pin hash trước/sau và ghi rõ đây là delta của test composition.

Không có migration persistent hoặc thay compiler Release/nghiệp vụ. Chỉ chốt
gate phần mềm sau khi TSan chạy thật và coverage/giới hạn instrumentation được
ghi rõ; board/HIL và deployment target vẫn là gate riêng của PL10 tổng.

## CP0 — runtime đạt

Clang19.1.1 (`1ubuntu1~24.04.2`) đã chạy clean3/3 và positive control phát hiện
đúng data race, exit66. Tool root414 tệp được đối chiếu với manifest đã pin;
baseline native1223 tệp và33 input PL10 Windows giữ hash. Không tải/cài gói,
không thay ASLR/kernel/sysctl. Tool root khác scope chỉ được bind read-only.

Build riêng dùng `CMAKE_CXX_SCAN_FOR_MODULES=OFF` vì code không dùng named
modules và tool root không có clang-scan-deps; không đổi compiler policy của
repo. Delta FIEMAP chỉ trong snapshot test, SHA trước
`2626586e2456f9bc7aa97ceb9b16d159c6abf10825d89660cee236c9c5b1a6b0`, sau
`8c8b2b9ae4b776a07f7febb2ac49ea9854cca19362bd278929431fdb902ca27a`.
Public source/contract của PL10 chưa đổi trong lượt này.

Evidence [CP0/runtime](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/runtime-gate.json)
và recipe namespace/build riêng nằm cùng thư mục. Build/test ứng dụng còn đang
chạy ở mốc CP0, chưa công bố TSan ứng dụng pass.

## CP1 — unit TSan đạt; chốt tiếp ranh giới HTTP ở CP2

Hai nhóm CTest đạt23/23 ca trong6,46s. Audit xác nhận387 translation unit của
closure C++/ZeroMQ và compiler/flags C của libsodium có TSan; sáu TU PL10,
1.862 input compile và1.223 tệp source được pin. Không có report ứng dụng,
không suppression. Tool root dùng lại giữ hash sau test; Windows source PL10
chưa đổi. Kết quả23 unit chưa instrument executable HTTPS/framework.

Để chốt đầy đủ ranh giới service, CP2 build thêm executable Manager HTTPS,
Drogon/Trantor/JsonCpp và Runtime IPC lab bằng cùng Clang19/TSan. Chạy đúng
process fixture HTTPS hiện có, giữ report của mọi process con ngoài TMPDIR;
positive control phải chứng minh capture hoạt động. Tái dùng Debug/optimized/
ASan/Firefox trước, không lặp full matrix hoặc QEMU. Không nhận HTTP TSan pass
trước khi process test và audit closure thực đạt.

## Finding CP2 và bản vá lifecycle

Sau khi sửa bind hosts của namespace, process fixture đi qua cả bốn profile
và expiry nhưng TSan phát hiện race khi shutdown: `EventLoop::quit()` gọi
`wakeup/write` đồng thời với `EventLoop` destructor đóng eventfd. Report raw
`http-tsan/report.130` được giữ, không coi fixture đó pass.

Finding trùng root cause được mô tả trong
[upstream PR420](https://github.com/an-tao/trantor/pull/420), hiện chưa merge.
Backport hai file từ commit `ca320ced840bf4150904be531bf6561aa2e5739c`
vào Trantor commit đang pin, giữ BSD-3-Clause. Counter atomic đăng ký trước
quit flag, giảm sau wakeup; destructor chờ mọi quit đang chạy kết thúc trước
close. Không hỗ trợ caller dùng pointer sau khi object đã bị hủy.

Phạm vi source bổ sung trong PL10: `apps/manager/web/cmake` áp patch trên bản
copy riêng ở build tree; patch/manifest trong `apps/manager/web/patches` và
metadata trantor trong dependency lock; `tests/pl10/trantor_shutdown_test.cpp`
và entry test riêng. Không đổi commit/archive gốc, cache nguồn hoặc API/wire.
Pin SHA của manifest, patch và hai file trước/sau; cấu hình sai hash phải dừng.
Vì layout private EventLoop đổi, CMake rebuild Trantor và các consumer HTTP
từ cùng header đã patch, không trộn object cũ. Cần tool build `patch`.

Checkpoint kế tiếp: regression foreign quit500 vòng, unit cũ và actual HTTPS
process dưới Clang19 TSan; GCC native chạy regression/HTTPS với cùng patch.
Giữ Debug/ASan cũ của code PL10 không đổi, không nhận là ASan toàn framework
đã patch. Lưu evidence và dọn source-copy/probe/transfer không còn dùng.

## CP3 — TSan và phần mềm lab/native đã chốt

| Gate cuối | Kết quả thực tế |
| --- | --- |
| Runtime Clang 19.1.1 | Clean 3/3; positive control phát hiện race và kiểm được capture ngoài fixture |
| Unit TSan | 3/3 CTest, 24/24 ca, 7,58 giây; regression foreign quit 500 vòng đạt |
| Actual HTTPS dưới TSan | Ba profile standard 1/1, 2/2, 3/4 và low-memory 2/2 trên cùng artifact; role/cookie/rate/logout/expiry/TLS/config/private route và graceful stop đạt; 0 report process con |
| Kiểm chéo GCC 13.3 native | Shutdown/HTTPS 2/2 nhóm, 46,64 giây; sau chỉnh capture của fixture, shutdown 500 vòng đạt lại trong 0,26 giây |
| Instrumentation | 499 TU trong closure, 8 TU PL10; compiler/flags C libsodium và symbol TSan của transport đã kiểm; 2.216 input compile giữ hash |
| Pin patch | Một ca hợp lệ và bốn ca sai manifest/patch/base/output đều cho kết quả đúng |

Thay đổi cuối chỉ giữ pointer `loop` bằng value trong callback regression để
lifetime đúng cả khi fixture timeout. Đã build/test lại target bị ảnh hưởng;
ELF service và Runtime giữ nguyên hash, dùng lại kết quả HTTPS đã đạt.
Không suppression, không ignore module chưa instrument, không thay cấu hình
kernel/ASLR/sysctl của VM. Các thư viện hệ thống như OpenSSL/libc/libstdc++ là
đầu vào SDK/native, không công bố đã instrument toàn bộ distro.

Code PL10 về API/IPC/schema giữ nguyên. Kết quả Debug/optimized/ASan/Firefox
trước đây được giữ cho phần logic không đổi; bản backport framework mới có
kiểm GCC native và TSan ở trên, không nhận là đã chạy lại full Release/ASan
matrix của toàn framework hoặc toàn repo. Không boot QEMU hoặc tác động board.

Source nghiệm thu gồm 1.227 tệp, pin baseline và bảy tệp overlay của đợt này,
cùng delta FIEMAP chỉ trong composition test. Trong lúc chạy, worktree Windows
có thay đổi MX05 ở chín input Web/auth/schema/test/UI dùng chung, gồm đăng ký
test CMake có guard. Giữ nguyên các thay đổi đó; không nhận đã test MX05 hoặc
toàn bộ worktree mới bằng snapshot PL10. Sáu input trực tiếp của bản sửa khớp
Windows; input thứ bảy là CMake test có hunk MX05 mới ngoài snapshot. Danh sách
hash đầy đủ tại [windows-verification.json](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/windows-verification.json),
ranh giới CMake tại `source-parity-boundary.json`. Root CMake của snapshot giữ
baseline đã nêu trong biên bản phần mềm. Gate dưới đây gắn với source archive
đã nghiệm thu, không tự chuyển sang source khác.

[Summary nghiệm thu](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/summary.json),
[receipt archive](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/final-receipt.json)
và archive source/binary/evidence giữ raw finding trước bản vá, log pass sau
bản vá, flags, source/dependency/toolchain hash. Chưa commit/push/CI.

Gate TSan của **phần mềm PL10 lab/native đã đóng**. PL10 tổng còn board/HIL,
ABI và deployment target; giữ ID roadmap chưa gạch. Cleanup và xác minh bản
sao được ghi trong receipt riêng cùng evidence.

Đã xác minh ba archive, toàn bộ 1.227 source member và bảy ELF member trên
Windows. Sau đó dọn 1.832.265.833 byte bản GCC build tạm, probe, fixture patch,
transfer và archive trùng trên VM (khoảng 1,7 GiB); giữ cache TSan khoảng
827 MiB cho incremental, raw source/evidence và toolchain/cache gốc. Windows
đã dọn các batch/transfer đã dùng. Receipt: [VM cleanup](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/cleanup-final.json),
[Windows cleanup](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/cleanup-windows.json).
