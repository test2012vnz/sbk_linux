# Nghiệm thu native P1 RuntimeCore và build variant

Ngày kiểm chứng: 23/11/2026. Phạm vi được duyệt: tách core/facade, variant development/production, regression/dependency gate và technical docs. Không bao gồm CLI lab/process signals, real I/O, cross-build hoặc deploy board.

## 1 Thay đổi đã triển khai

RuntimeCore sở hữu lifecycle, loader/registry/store, owner/worker, first-progress gate, heartbeat và cleanup. Core nhận RuntimeBackend preparation, epoch provider và worker factory qua interface; không include/link lab/mock/Linux backend. LabRuntime giữ API facade và chọn catalog/resolver/factory/probe mock, Linux epoch mặc định. LabRuntimePolicy alias RuntimePolicy; consumer C++ cần rebuild, chưa có cam kết ABI binary ổn định.

CMake thêm SBK_EDGE_BUILD_VARIANT enum development/production. Mock/lab/validation executable chỉ nằm trong nhánh module development; core là target chung. Root production configure kiểm test/sanitizer OFF rồi fail trước fetch vì chưa có real backend/production bootstrap. Preset linux-production-check là configure check có chủ đích thất bại, không có artifact production hoặc tùy chọn bypass.

Schema/fixture, logical ID, registry lab-only contract, dependency lock và main validation không đổi. Diagnostics vẫn simulated=true, resources_verified=false và ready_for_control=false. Xem [technical core/variant](../development/runtime-core-variants.md), [runtime lab](../development/runtime-lab-engine.md) và [kế hoạch](../development/production-build-plan.md).

## 2 Source snapshot và môi trường

Working tree chưa commit, base 3263f513723810cb0d7fa4d05fd4ade8fecb1de8. Manifest cục bộ build/evidence/p1-runtime-core/manifest.json ghi 62 source/build/test/schema/fixture/dependency/workflow inputs; 7 input sửa và 4 input mới so với source snapshot bước 5. Markdown không nằm trong source aggregate. Không coi base commit hoặc GitHub CI cũ là bằng chứng source P1 đã publish.

Source aggregate SHA-256 theo record path + NUL + file SHA-256 hex thường + LF, trong thứ tự manifest:

```text
2ce012a2708ca25b8e5349832e88e1a6ed654ca7c8ad54bb0f46f4f96c17f82d
```

Archive build/evidence/p1-runtime-core/source-inputs.tar.gz chứa đúng 62 input, đã đối chiếu hash từng member bằng đọc memory, không extract. Dung lượng 63.256 byte, SHA-256:

```text
6ab11cde0e730854551a8106eb7ac932cc213b395a96f1c508c0189ac91901d2
```

Ubuntu 24.04 WSL2, Linux x86_64; kernel 6.18.33.2-microsoft-standard-WSL2, GCC/G++ 13.3.0, CMake 3.28.3, Ninja 1.11.1 và Python 3.12.3. OpenSSL 3.0.13; package libssl-dev/libssl3t64/openssl 3.0.13-0ubuntu3.16. Không thêm dependency hoặc SDK target trong P1; mục tiêu OpenSSL product 3.5 LTS thuộc recipe target tương lai.

## 3 Build và kiểm thử cuối

| Preset | Build | CTest | Thời gian CTest |
| --- | --- | --- | ---: |
| linux-debug | Pass, -Werror | 215/215 pass | 26,27 giây |
| linux-release | Pass, -Werror | 215/215 pass | 22,78 giây |
| linux-asan | Pass, ASan/UBSan | 215/215 pass | 63,39 giây |

Giữ 203 mục regression cũ; thêm 11 core GTest và một nhóm build-variant-contract gồm 6 case Python unittest. Ba profile lab cùng 11 core tests còn pass Release bằng UID/GID 65534, không có supplementary groups. Đây là execution trên host native, không phải cấu hình UID/sandbox production đã được tích hợp.

Core tests chạy worker thật qua backend/owner/probe/epoch test doubles trên public contracts; executable không link mock/lab/Linux epoch library. Kiểm immutable view, dependency lifetime, cleanup, missing dependency, backend rejection/exception, cancellation và invalid report trước acquire. Registry vẫn yêu cầu identity mô phỏng, không suy test double là tài nguyên thật.

Nhóm CMake kiểm variant sai không fallback; production có test/sanitizer bị chặn; production thiếu backend và preset production-check bị từ chối trước _deps/build.ninja. Harness import module platform/runtime thật với domain/config/build-options stub, kiểm nhánh production không tạo lab/mock/executable. Harness chỉ chứng minh module graph, không là production build pass.

Link command Release trong core-test.commands.log chỉ có core, config/schema-validator/OpenSSL, platform/domain, GoogleTest và thư viện hệ thống tương ứng; không có platform_mock, platform_linux hoặc lab_runtime. core.undefined-symbols.log không có tham chiếu MockResource/LabRuntime/LinuxRuntimeEpochProvider. Kiểm source include và link command là bằng chứng boundary; symbol scan chỉ bổ sung.

## 4 Lỗi phát hiện và xử lý

Lượt ASan ban đầu ở bộ 214 test phát hiện test startup cancellation trả initialization_failed/Failed. Stop có thể tới giữa lần kiểm đầu vòng chờ và worker observation đã cancelled. Core hiện kiểm lại startup interruption trước phân loại required failure tại first-progress/status gate; cleanup hoàn tất đưa cancellation về cancelled/Stopped. Thêm CancellingWorker phát stop ngay trong observation để tái hiện theo thứ tự xác định, không tăng timeout hoặc nới assertion. Sau sửa, cả ba preset chạy đầy đủ đạt bảng trên; log trước sửa được giữ với tên pre-cancel-fix.

Một lần điều phối shell mất biến khi đi qua PowerShell/WSL tạo nhầm CMake cache tại source root. Chỉ các file/directory generated vừa tạo được dọn bằng đường dẫn đã kiểm trong workspace, đối chiếu 62 source input không đổi; các lượt cuối dùng lệnh preset tường minh và build directory riêng. Log failed-shell-loop được giữ; không dùng lượt thất bại đó làm evidence build/test.

## 5 Artifact và staging native

| Artifact Release | Dung lượng | SHA-256 |
| --- | ---: | --- |
| libsbk_edge_runtime_core.a | 149.788 byte | b8f2d49d6c6f455158cd71c4375b9d95028a4f372641437b5ca644355f9db889 |
| libsbk_edge_lab_runtime.a | 56.208 byte | 1327d672d7da17dc9e793190aeb879ad799ca1cf9badd0097244aca33a6dac5f |
| sbk-edge-runtime-core-tests | 1.687.760 byte | 5b34d8f62a2cf66530ce4b86cb1157c4fe3016fed7d91be92f39ba598d92f8a8 |
| sbk-edge-runtime validation CLI | 1.373.496 byte | f7c2e1089da3e78b43ab5ddaf67876c07b20d1d9befaeb76d0c0fcca034afeba |

Manifest còn ghi runtime facade test binary, từng log, collector script, archive và toolchain. CLI giữ checksum bước 4–5 vì main/dependency/behavior validation không đổi.

Staging development native tại build/p1-native-stage/ chỉ có CLI và ba dependency license notices, không cài core/lab/mock static library, source hoặc test executable. CLI sau strip 1.048.072 byte, SHA-256 7c4db68cad0735c705eb72051b6a4e650978a1bf81a9eff2e54dabce947c9574. ELF vẫn cần libcrypto.so.3 cùng runtime C/C++; không bundle host OpenSSL hoặc tạo image tự chứa.

Staging này không là sản phẩm production, rootfs hoặc bundle OTA. Không copy binary x86_64 sang board ARM64 để thay kiểm target ABI/runtime.

## 6 Trạng thái bàn giao

P1 hoàn thành trong phạm vi library/native/build boundary. Chưa commit/push, chưa có hosted CI P1, QEMU/board/HIL, production daemon/field I/O, packaging target hoặc OTA/security gate. CLI --run-lab, duration và SIGINT/SIGTERM vẫn thuộc P2/G0.2 bước 6, chờ duyệt riêng. Hardware config/schema, network policy và board thật không bị thay đổi trong P1.
