# Nghiệm thu native P2 CLI runtime lab

Ngày kiểm chứng: 23/11/2026. Phạm vi P2/G0.2 bước 6 đã duyệt: executable lab, duration/signals, JSONL/exit code/output I/O, process regression và technical docs. Shutdown race RuntimeCore có [duyệt bổ sung riêng](../development/p2-shutdown-race-plan.md).

## 1 Phần đã triển khai

Executable development chạy --run-lab --hardware-config FILE [--duration-ms N]. Duration 1..86400000 ms dùng steady clock sau startup; bỏ duration để chờ signal/fault. ProcessSignalBridge nhận SIGINT/SIGTERM bằng sigtimedwait trên thread thường, chuyển token vào startup và runtime; không gọi engine từ async handler.

JSON Lines format_version 1 có starting/started/stopped hoặc failed; profile hash/epoch/generation/revision/counts lấy từ validated profile/current view. Cờ simulated=true, resources_verified=false và ready_for_control=false luôn giữ. Snapshot chưa publish trả registry/port_counts=null. Profile errors redacted, giới hạn text đúng biên UTF-8; output có payload/deadline bound trên pipe/socket, xử lý EPIPE/full pipe và cleanup.

Main không có SBK_EDGE_ENABLE_LAB_CLI compile được thành test-only validation binary không link lab, từ chối --run-lab. Production root configure vẫn bị chặn, không có production app/image. Validation contract cũ giữ nguyên; development CLI có checksum mới vì link engine. Xem [technical CLI/process](../development/runtime-lab-cli.md) và [core/variant](../development/runtime-core-variants.md).

## 2 Source và môi trường

Working tree chưa commit, base 3263f513723810cb0d7fa4d05fd4ade8fecb1de8. Manifest cục bộ build/evidence/p2-runtime-cli/manifest.json ghi 67 source/build/test/schema/fixture/dependency/workflow inputs; 6 input sửa và 5 mới so với snapshot P1. Markdown không nằm trong source aggregate. Không coi base commit hoặc CI G0.1 cũ là source P2 đã publish.

Source aggregate SHA-256 theo path + NUL + file SHA-256 hex thường + LF, trong thứ tự manifest:

```text
0ca5671550398811783e48c163613cc77be3cdb21efd0b86bf5f4d190425d6a2
```

Archive build/evidence/p2-runtime-cli/source-inputs.tar.gz chứa đúng 67 input, 72.326 byte, SHA-256:

```text
22adbf6d8df5fd8277a38ea75531ad518add2aeb322ceea3556ea58bae5946f0
```

Collector đọc và đối chiếu hash từng archive member trong memory, không extract. Manifest ghi collector/log/artifact hash cùng toolchain; source snapshot cuối được giữ cố định qua các build/test.

Ubuntu 24.04 WSL2, Linux x86_64, kernel 6.18.33.2-microsoft-standard-WSL2; GCC/G++ 13.3.0, CMake 3.28.3, Ninja 1.11.1, Python 3.12.3, OpenSSL 3.0.13. Package libssl-dev/libssl3t64/openssl 3.0.13-0ubuntu3.16. Không thêm dependency hoặc SDK; mục tiêu product OpenSSL 3.5 LTS không được thay bằng native distro library.

## 3 Kết quả cuối

| Preset | Build | CTest | Thời gian CTest |
| --- | --- | --- | ---: |
| linux-debug | Pass, -Werror | 218/218 pass | 29,25 giây |
| linux-release | Pass, -Werror | 218/218 pass | 26,25 giây |
| linux-asan | Pass, ASan/UBSan | 218/218 pass | 69,85 giây |

Giữ 215 mục P1, thêm hai core GTest và một nhóm runtime-lab-process gồm 13 Python unittest. Nhóm validation cũ có 8 case; build-variant-contract có 6 case. Các log LastTest chi tiết được lưu cùng manifest.

Process integration kiểm:

- Một binary chạy ba profile 1/1, 2/2, 3/4; số worker lấy theo inventory; profile 2/2 Degraded với năm optional unsupported, hai profile còn lại Running.
- Duration/terminal cleanup, profile byte hash, immutable registry identity/revision và epoch mới qua restart process.
- SIGINT/SIGTERM, signal ngay sau starting và signal lặp: clean stop/exit 0, cleanup và thoát trong budget lab 5 giây.
- File thiếu/malformed/FIFO, production profile và Linux RS485 adapter trong lab bị chặn; required Wi-Fi unsupported không fallback mock hoặc publish partial registry.
- Mode/duplicate/duration bounds, UTF-8/redaction, main không có lab handler, closed stdout và full pipe trả output error 8, không treo tại write.

Release còn pass bằng UID/GID 65534, không supplementary groups: ba profile lab, toàn bộ 13 core tests và 13 process unittest. Đây là execution không đặc quyền trên host, không là service permission/sandbox production đã tích hợp.

Core test link command không có lab/mock/Linux backend; không thêm OS signal hoặc output dependency vào core. Source registry/profile/schema và dependency lock giữ nguyên.

## 4 Lỗi phát hiện và sửa

Duration 20 ms đã tái hiện terminal worker_failed/Failed sau clean stop. Race xảy ra khi stop tới giữa loop stop check và health observation; worker đã Stopped hợp lệ bị xem như required failure. Regression phát stop ngay trong observation cho kết quả clean-stop case fail trước sửa, genuine-fault case vẫn Failed; cả hai pass sau sửa. Log shutdown-regression-red/green và short-duration-investigation được giữ.

Sau duyệt bổ sung, core chỉ bỏ qua trạng thái Stopped/cancelled hợp lệ khi shutdown đã được yêu cầu; required fault thật tiếp tục Failed ở monitor/stopping/terminal và giữ primary/cleanup failure. Không sửa exit code CLI để che Failed hoặc tăng timeout cho test pass. Không đổi public API/schema/dependency hoặc fail-safe.

Một assertion ban đầu giả định mọi SigBlk đều giữ hai bit trong lúc sigtimedwait. Linux tạm điều chỉnh riêng mask của synchronous waiter; test đã sửa để kiểm main/worker/coordinator cùng signal behavior thực tế, có đối chiếu kernel source trong technical doc. Lượt regression cuối dùng source đã sửa; log lượt đầu được giữ để truy vết.

Sau rà soát, signal-infrastructure failure làm startup cancelled được phân loại exit 5, đồng thời giữ ưu tiên cleanup failure 7. Bộ ba preset đã được rebuild/test đầy đủ trên snapshot cuối; log pre-signal-refinement là lịch sử, không thay kết quả bảng trên.

## 5 Artifact và staging development

| Artifact Release | Dung lượng | SHA-256 |
| --- | ---: | --- |
| sbk-edge-runtime development | 1.879.056 byte | 8e506a16bbcdd7f3abe742858bcdbb0aabe7294efd3390d8e4ca521f4071b975 |
| libsbk_edge_runtime_core.a | 151.822 byte | e95b0af9d797557690f4a19a1e7e6514ec38fa4563ad9faea251936093ed7449 |
| Test-only validation CLI | 1.373.496 byte | f7c2e1089da3e78b43ab5ddaf67876c07b20d1d9befaeb76d0c0fcca034afeba |
| Staging sbk-edge-runtime sau strip | 1.486.360 byte | eff2855bb3b6a16f227638f71c012a186cfba646892efa4683b058c2d26126a2 |

Test-only validation artifact có hash trùng CLI validation bước 4–P1, cùng bộ validation regression pass; artifact này không install. Manifest còn ghi hash facade, Linux library, core tests và log.

Staging build/p2-native-stage/ đúng bốn file: development executable và ba dependency license notices. Không chứa source, .git, test executables hoặc static libraries. Binary development có lab/mock code theo variant; không gọi nó là production package chỉ vì đã strip. ELF cần libcrypto.so.3 và runtime C/C++; staging không bundle host OpenSSL hoặc tạo rootfs tự chứa.

Collector smoke-test staging chạy duration 20 ms, nhận starting/started/stopped và exit 0; JSONL được lưu. Không deploy artifact x86_64 lên board ARM64 hoặc đóng bundle OTA trong đợt này.

## 6 Giới hạn và bước tiếp theo

P2/G0.2 bước 6 hoàn thành native/lab. Chưa commit/push hoặc có hosted CI P2, QEMU/board/HIL, driver thật, protocol polling/control, network/IPsec, OTA hay production daemon/image. Path genuine runtime fault được kiểm qua core unit tests; chưa có process hook giả lập thiết bị lỗi sau Running. Không dùng mock/host pass để nhận nghiệm thu phần cứng hoặc quyền control.

Bước tiếp theo của roadmap chung là lập kế hoạch G0.3 IPC local status/query với ZeroMQ/cppzmq và Protobuf. P3–P5 production tiếp tục sau khi chốt adapter/target capability và có duyệt riêng; không tự flash/OTA board từ kết quả native này.
