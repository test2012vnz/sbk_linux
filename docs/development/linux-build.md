# Build và kiểm thử Linux

Để cross-build bốn binary LAB cho Horus R1, dùng preset
`horus-r1-lab-release` với SDK Buildroot và rootfs R1 cùng manifest. Lệnh
build, biến môi trường và phạm vi artifact được ghi trong
[hướng dẫn toolchain Horus R1](../../cmake/toolchains/README.md#horus-r1-arm64-lab).

## Môi trường

Môi trường hiện tại là Ubuntu 22.04 VMware dùng Noble rootfs qua bwrap
để giữ compiler/dependency hiện có; xem [checkpoint chuyển VM](ubuntu-vm-migration.md)
cho địa chỉ, đường dẫn và kết quả kiểm thực tế. Source chính ở workspace Windows,
build mirror Linux tại `/home/fancy/work/sbk_linux`; build không chạy trực tiếp
trên HGFS/NTFS. Môi trường Ubuntu 24.04 LTS WSL2 bên dưới là cấu hình cũ dùng
ở G0.1. CMake host MSYS/Windows không phải môi trường build được hỗ trợ.

Cache Debug VMware hiện có bật RTU/TCP LAB và trỏ dependency đã khóa tới
`/var/tmp/qemu/native-gateway-deps/root`. Recipe bwrap phải bind prefix
`/home/fancy/work/sbk-qemu-arm64` chỉ đọc tại `/var/tmp/qemu` khi configure/
regenerate hoặc chạy các service test. Tên thư mục cache này không có nghĩa
là đang chạy emulator. Thiếu mount làm CMake dừng ở kiểm header libmodbus;
không sửa dependency root hoặc tải bản mới để vượt kiểm này.

Toolchain của lần triển khai G0.1: GCC/G++ 13.3.0, CMake 3.28.3, Ninja 1.11.1, Python 3.12.3, Linux x86_64. Phiên bản toolchain cụ thể phải được ghi lại khi chạy ở máy/CI khác.

Trên Ubuntu có sẵn, các package tối thiểu:

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends build-essential cmake ninja-build ca-certificates git python3 libssl-dev autoconf automake libtool pkg-config
```

WSL lab mới được cài và công cụ build được chuẩn bị bằng root. Đây không phải policy tài khoản production; UID/sandbox thật của các service chưa được triển khai.

## Build và test

Chọn mức chạy theo [checkpoint kiểm thử](testing-checkpoints.md). Các lệnh full preset dưới đây dành cho mốc tích hợp/nghiệm thu; vòng phát triển nhỏ chỉ incremental build target và focused regression. Không chạy lại ma trận khi chỉ sửa tài liệu hoặc source input vẫn khớp evidence đã có.

Chạy ở root repository trong Linux:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug

cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release
```

ASan/UBSan cho code dự án:

```sh
cmake --preset linux-asan
cmake --build --preset linux-asan
ctest --preset linux-asan
```

ThreadSanitizer dùng build riêng với Clang 19:

```sh
sudo apt-get install --no-install-recommends clang-19 libclang-rt-19-dev
cmake --preset linux-tsan
cmake --build --preset linux-tsan
ctest --preset linux-tsan
```

Preset đặt SBK_EDGE_ENABLE_THREAD_SANITIZER=ON, ASan/UBSan OFF, compiler clang++-19 theo PATH. Project targets nhận -fsanitize=thread khi compile/link, -g và frame pointer; không gộp với ASan. Clang TSan tạo PIE theo yêu cầu runtime. CTest chọn label concurrency trên registry/status/store/epoch, core, worker/lab-runtime và query IPC. G0.3.3 kiểm inventory để bảo đảm đủ cả hai label query; TSAN_OPTIONS=halt_on_error=1, không suppression hoặc skip lỗi runtime. Những process/signal/CLI tests vẫn chạy ở ma trận native thông thường. Production từ chối cả hai loại sanitizer; bật đồng thời trả SBK_EDGE_SANITIZER_CONFLICT trước fetch dependency.

TSan cần kiểm tương thích compiler/runtime/kernel. Smoke GCC 13 ở WSL hiện tại lỗi unexpected memory mapping trước main; Clang 19.1.1 đã chạy sạch cùng smoke 3/3 lần. Đây là chọn toolchain cho test, không đổi compiler/dependency nghiệp vụ của Release. Không sửa ASLR/kernel để làm test pass; kết quả subset thực được ghi riêng trong nghiệm thu T1–T8.

Trong lab VMware OP02, Clang 19.1.1 cũng được chạy trong tool root riêng với
Noble userspace, không cài vào host hoặc thay root build dùng chung. Cần cả
compiler C/C++, resource headers và compiler-rt TSan cùng version, giữ PIE
mặc định và instrument ABI dependencies theo option repo. Kiểm clean-threaded
smoke và intentional-race control trước khi build nhóm test thật. Có thể dùng
`external_symbolizer_path=/usr/bin/addr2line:allow_addr2line=1` để in file/line
với binutils có sẵn; đây là chọn symbolizer, không bỏ qua finding.

Linux FIEMAP UAPI có phần tử đuôi kích thước0. Với Clang strict, dùng default
declaration rồi `std::memset` cho header trước cùng phép gán length/count,
thay cho aggregate `{}` bị `-Wzero-length-array`. Size/alignment, byte zero,
giới hạn extent, ioctl và xử lý lỗi không đổi. Xem
[kế hoạch và evidence OP02](op02-manager-observability-plan.md) để phân biệt
runtime smoke, component/process TSan và kết quả Release/ASan/QEMU.

Nghiệm thu OP02 ngày 08/12/2026: Clang19 runtime smoke3/3 và control bắt race
đạt; 15/15 ca Manager theo hai nhóm11 +4 không có finding. Process fixtures
được kiểm thêm bằng `log_path` ngoài scratch để giữ báo cáo từ child qua
teardown. Durable-files đạt58/58 trên Clang TSan và58/58 GCC13 Release sau
hunk initializer FIEMAP. [Summary có hash và cleanup](../../build/evidence/op02-tsan-20261208-r1/summary.json)
ghi riêng kết quả được dùng lại; không suy ra toàn repo đã chạy TSan.

Mỗi build preset dùng hai job để giới hạn tài nguyên. Điều chỉnh ở build command khi cần; không thay đổi source để đổi số cổng. Build ngoài source module tại `build/<preset>/`, đã được ignore.

Trong PowerShell có thể vào môi trường đã cài bằng:

```powershell
wsl -d Ubuntu-24.04 --cd /mnt/d/Project/code_linux_v2
```

Đây là đường dẫn ví dụ của workspace hiện tại, không hard-code trong build config hoặc source runtime.

## Dependency và generated files

[dependencies.lock.json](../../dependencies.lock.json) là nguồn version, URL và SHA-256 của nlohmann/json 3.12.0, json-schema-validator 2.4.0, spdlog 1.17.0 và GoogleTest 1.18.0. CMake tải ở configure time và xác minh hash. GoogleTest chỉ cần khi bật BUILD_TESTING.

Có thể chuẩn bị trước archive với tên `<name>-<version>.tar.gz` vào `.cache/dependencies/`; CMake dùng file đó và vẫn kiểm SHA-256. Cache/build bị loại khỏi Git. Máy mới cần HTTPS tới upstream nếu chưa có cache; runtime validation không tải dependency/schema.

G0.3.2B/G0.3.3 thêm Protobuf/Abseil, cppzmq và source-build static libzmq/libsodium theo cùng lock; xem [codec](ipc-codec.md) và [query transport](ipc-query-transport.md). Configure/build đầu cần C compiler và Autotools như danh sách package trên; compiler C được ghép cùng family với Clang C++. Lần build dependency đầu có thể dài hơn nhiều so với chạy test component, không phải lý do chạy lại full matrix sau mỗi chỉnh sửa. Giữ build/cache theo preset; nếu dùng `FETCHCONTENT_BASE_DIR` trên filesystem Linux để tránh I/O chậm của mounted drive, chọn directory cache persistent theo user/preset. Cache `/tmp` có thể mất object giữa các phiên; CMake/Ninja sẽ phải build lại dù source không đổi. Không dùng chung binary dependency build giữa sanitizer và Release.

Native có thể dùng bản copy protoc từ đúng locked source với `SBK_EDGE_HOST_PROTOC` và SHA-256. Override phải trỏ tới binary do build riêng tạo từ phiên bản đã khóa. ASan mode phải nhất quán giữa Protobuf/Abseil/runtime/generated code. Workaround GCC upstream UBSan và hash/version gate được ghi ở technical codec.

Cross-build query transport cho QEMU ARM64 được bật bằng `SBK_EDGE_ENABLE_QEMU_ARM64=ON`, `BUILD_TESTING=ON` và toolchain lab Linux x86_64 → Linux aarch64. Libsodium nhận build/host triplet, compiler, binutils và sysroot đích. Libzmq dùng cùng toolchain, link libsodium đã khóa và giữ CURVE. Toolchain giới hạn tra cứu thư viện, header và pkg-config trong sysroot. Runner kiểm ELF và chạy CLI preflight qua `qemu-aarch64` với loader và thư viện trong rootfs đã dựng. Gate `SBK_EDGE_QUERY_TRANSPORT_NATIVE_ONLY` tiếp tục chặn các cross-build ngoài cấu hình lab này. [Cách build và chạy](../../tools/qemu/README.md#wanlan-trên-qemu-arm64-256-mib).

Schema được nhúng qua generated header trong build directory. Không sửa header generated; sửa [schema nguồn](../../schemas/hardware.schema.json) rồi build lại.

Các thư viện có dependency tường minh. Bước 4 chuyển `sbk::edge::domain` và `sbk::edge::platform` thành STATIC cho registry/status/store, giữ public include/alias; `platform_mock` và `platform_linux` cung cấp backend mock/OS epoch. `sbk_edge_config` chứa loader/validator và profile hash OpenSSL Crypto. Minimum API OpenSSL 3.0 lấy từ dependency lock; version package/library native ghi trong evidence. Domain không link JSON/OpenSSL hoặc SDK.

## Dùng CLI

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime \
  --validate-hardware \
  --hardware-config configs/lab/lab-3rs485-4eth.hardware.json
```

Xem [hardware config v1](hardware-config-v1.md) cho validation scope, adapter/giới hạn và exit code. P2 đã thêm runtime lab mô phỏng; chưa chạy field IO/control hoặc production daemon.

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime \
  --run-lab \
  --hardware-config configs/lab/lab-3rs485-4eth.hardware.json \
  --duration-ms 1000
```

Duration 1..86400000 ms sau startup; bỏ duration để chờ SIGINT/SIGTERM. Lab dùng JSON Lines version 1 và exit 0/2/3/4/5/6/7/8 theo [CLI/process contract](runtime-lab-cli.md). Parser/validation giữ output cũ. Không dùng raw signal handler để gọi request_stop.

Unit tests dùng GoogleTest/CTest; `tests/config_cli_test.py` dùng Python standard library để kiểm process/JSON output/exit code thực tế. Không cần pytest cho nhóm smoke CLI này; pytest vẫn là lựa chọn integration/QEMU về sau.

Bộ bước 3 có 90 mục CTest; bước 4 thêm 76 test profile/registry/status/store/epoch, tổng 166 mục. Xem [backend mock](mock-resource-backend.md), [registry](hardware-registry.md) và hồ sơ nghiệm thu trong docs/releases để phân biệt kết quả từng đợt. CLI lab được bổ sung sau đó ở P2.

[Nghiệm thu bước 4](../releases/g0.2-step4-native.md) ghi 166/166 pass cả ba preset, source input archive và checksum artifact/dependency; kết quả này chỉ là native Linux.

Bước 5 thêm target `sbk::edge::lab_runtime` và 37 test, tại mốc đó đạt 203/203 pass Debug/Release/ASan; ba case profile Release pass UID 65534. Xem [runtime lifecycle](runtime-lab-engine.md) và [nghiệm thu bước 5](../releases/g0.2-step5-native.md). Executable tại mốc đó chưa link engine; P2 đã đổi executable để chạy lab và có checksum riêng.

P1 tách `sbk::edge::runtime_core` cùng facade lab, thêm 11 core tests và một nhóm kiểm build variant gồm 6 case Python. Cả ba preset đạt 215/215 CTest; ba profile lab và 11 core tests pass Release UID 65534. Link command của core test không có lab/mock/Linux backend; xem [technical core/variant](runtime-core-variants.md) và [nghiệm thu P1](../releases/p1-runtime-core-native.md).

## Staging native và giới hạn deploy

P2/G0.2 bước 6 đạt 218/218 CTest trên ba preset; ba profile lab, 13 core tests và 13 process unittest pass Release UID 65534. Có hai regression phân biệt clean shutdown/genuine fault sau loop stop check, cùng guard compile main không có lab handler. Xem [nghiệm thu P2](../releases/p2-runtime-cli-native.md). Các kết quả 203/215 bên trên là mốc lịch sử, không phải tổng hiện tại.

Mốc review R1–R4 đạt 227/227 CTest trên Debug/Release/ASan. Stage ở build/g0.2-review-native-stage; checksum/log và nonroot results tại [nghiệm thu review](../releases/g0.2-review-native.md). Linux file input cần O_PATH/fstat và procfs descriptor access; target platform chung chọn adapter này, config private-link platform, core không link concrete resource backend. Không cần SDK/BSP để chạy native; thiếu file-input capability trả I/O failure. Xem [technical file input/error/optimization](file-input-and-review-fixes.md).

Tại mốc S1–S4, bộ test đạt 252/252 ba preset; stage build/g0.2-review2-native-stage và source/artifact evidence tại [nghiệm thu lần hai](../releases/g0.2-second-review-native.md). Dùng các lệnh preset như trên; thêm target test nội bộ sbk-edge-lab-exit-policy-tests. CI của 603bb32 không đại diện cho source mới.

T1–T8 hiện đạt 280/280 Debug/Release/ASan và 159/159 TSan concurrency. Stage riêng build/g0.2-review3-native-stage, source snapshot 73 input và evidence ở [nghiệm thu lần ba](../releases/g0.2-third-review-native.md). Thêm sbk-edge-process-output-tests để kiểm payload bound/restore; main không có lab define cũng dùng writer Linux nhưng core-test vẫn không link concrete resource backend. Source/workflow đã push bee60bf và [hosted CI](../releases/g0.2-review3-github.md) pass cả bốn job.

[Kế hoạch build production](production-build-plan.md) thiết kế variant/target, cross-build, staging allowlist, debug symbols riêng và release/OTA gate. P1 đã tách [RuntimeCore và build variant](runtime-core-variants.md); chưa có production daemon hoặc real I/O backend. BUILD_TESTING=OFF trong development vẫn build lab/mock; production loại nhánh lab/mock ở module CMake nhưng root configure chủ động bị chặn trước dependency fetch vì backend thật chưa có.

Preset configure `linux-production-check` kiểm gate này: `cmake --preset linux-production-check` phải kết thúc lỗi có marker `SBK_EDGE_PRODUCTION_UNAVAILABLE`. Đây không phải build preset phát hành. Không có tùy chọn bypass để ship validation CLI thành production; các lệnh cross-build production trong kế hoạch vẫn là minh họa tương lai.

CMake có install component tối thiểu cho CLI và license notices của dependency runtime trực tiếp:

```sh
cmake --install build/linux-release --prefix "$PWD/build/sbk-edge-native-stage" --component Runtime --strip
```

Staging này phục vụ kiểm tra native artifact, chưa là rootfs/image production hoặc gói RAUC. Không chứa source nghiệp vụ; giữ debug symbols trong build gốc để chẩn đoán. Dependency/OS runtime cần thiết và nghĩa vụ license của image hoàn chỉnh còn thuộc packaging target.

Bước 4 kiểm bản staging riêng ở `build/g0.2-step4-native-stage/`, giữ staging G0.1 trước đó. Binary hiện cần `libcrypto.so.3` của OS ngoài các thư viện C/C++ thông thường; native staging không bundle thư viện OpenSSL. SDK/rootfs target cần package thư viện và nghĩa vụ license tương ứng. Kiểm dependency bằng readelf/ldd trước khi deploy đúng ABI; install component hiện tại chưa là image tự chứa.

Artifact hiện là Linux x86_64. Không copy binary này lên board ARM64 rồi coi là deploy đúng; target cần ABI/toolchain/sysroot và các gate riêng.

Sau đợt đổi tên, executable là `sbk-edge-runtime`; staging mới ở `build/sbk-edge-native-stage/`. Native staging/binary tên cũ được giữ trong build directory để đối chiếu evidence trước đổi tên, không thuộc install allowlist hiện tại. Các public include dùng `sbk_edge/`, namespace `sbk::edge`, CMake option dùng prefix `SBK_EDGE_`.

## CI và evidence

G0.3.5 R4 chọn C/C++ trước FetchContent qua `cmake/CompilerPolicy.cmake`; preset linux-tsan khai báo cả clang-19/clang++-19. TSan từ chối compiler khác family/major, giữ lựa chọn explicit kể cả CC environment thay vì ghi đè cache đã enable. Cache TSan cũ C=GCC/C++=Clang cần directory mới; không sửa/xóa evidence cũ. `ipc-toolchain-contract` probe preset, inferred Clang, mixed CLI và mixed environment trong project nhỏ không fetch dependency. Host chỉ GCC thiếu optional Clang19/GCC pair trả skip 77 rõ ràng; preset TSan vẫn cần compiler thật. Các lượt [CP3 G0.3](../releases/g0.3-native.md) có đủ tool, toàn bộ compiler probes đạt và không skip.

Workflow [native.yml](../../.github/workflows/native.yml) được T7–T8 mở rộng thành Debug/Release/ASan và một job TSan riêng trên Ubuntu 24.04, pin checkout bằng commit và chỉ có quyền đọc contents. Job TSan cài Clang 19/runtime rồi configure/build/test preset concurrency. Không đưa credential vào source hoặc cache. [Run 45175546186](https://github.com/test2012vnz/sbk_linux/actions/runs/45175546186) đã pass Debug/Release/ASan 280/280 mỗi job và TSan 159/159 tại source bee60bf; xem [báo cáo checkpoint Git/CI](../releases/g0.2-review3-github.md). [R1–R4](../releases/g0.2-github.md) và [G0.1](../releases/g0.1-github.md) là mốc lịch sử; kết quả hosted và local được ghi riêng.

[Xem baseline ESP32](aster-baseline.md) và báo cáo nghiệm thu trong `docs/releases/` cho trạng thái thực tế. Native pass không thay thế QEMU/HIL, physical IO, network/IPsec hoặc boot/OTA security gate.

Job `ipsec-lab` của [native.yml](../../.github/workflows/native.yml) bật `SBK_EDGE_ENABLE_IPSEC_LAB` trên Debug, build net-agent VP02, Manager lab, VICI version và executable unit. Job chạy nhóm `NetAgentIpsec` và `NetAgentIpsecParticipant`. Fixture kernel thật tiếp tục chạy ở checkpoint QEMU riêng. Kết quả hosted cần đối chiếu với commit chứa job này.

[Báo cáo đổi tên sang sbk-edge-linux](../releases/g0.1-rename.md) ghi kết quả và checksum sau đổi tên; [báo cáo G0.1 gốc](../releases/g0.1-native.md) giữ nguyên tên/artifact tại thời điểm nghiệm thu trước đó.

Điều chỉnh mới nhất dùng public include `sbk_edge/` và namespace `sbk::edge`: [evidence include layout](../releases/include-layout.md). Snapshot artifact trước điều chỉnh ở `build/evidence/pre-include-layout/`.
