# Build và kiểm thử Linux G0.1

## Môi trường

Môi trường đã chuẩn bị là Ubuntu 24.04 LTS trên WSL2. Source giữ trong repo Windows; các lệnh build dùng đường dẫn Linux tương ứng. CMake host MSYS/Windows không phải môi trường build được hỗ trợ trong đợt này.

Toolchain của lần triển khai G0.1: GCC/G++ 13.3.0, CMake 3.28.3, Ninja 1.11.1, Python 3.12.3, Linux x86_64. Phiên bản toolchain cụ thể phải được ghi lại khi chạy ở máy/CI khác.

Trên Ubuntu có sẵn, các package tối thiểu:

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends build-essential cmake ninja-build ca-certificates git python3
```

WSL lab mới được cài và công cụ build được chuẩn bị bằng root. Đây không phải policy tài khoản production; UID/sandbox thật của các service chưa được triển khai.

## Build và test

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

Mỗi build preset dùng hai job để giới hạn tài nguyên. Điều chỉnh ở build command khi cần; không thay đổi source để đổi số cổng. Build ngoài source module tại `build/<preset>/`, đã được ignore.

Trong PowerShell có thể vào môi trường đã cài bằng:

```powershell
wsl -d Ubuntu-24.04 --cd /mnt/d/Project/code_linux_v2
```

Đây là đường dẫn ví dụ của workspace hiện tại, không hard-code trong build config hoặc source runtime.

## Dependency và generated files

[dependencies.lock.json](../../dependencies.lock.json) là nguồn version, URL và SHA-256 của nlohmann/json 3.12.0, json-schema-validator 2.4.0, spdlog 1.17.0 và GoogleTest 1.18.0. CMake tải ở configure time và xác minh hash. GoogleTest chỉ cần khi bật BUILD_TESTING.

Có thể chuẩn bị trước archive với tên `<name>-<version>.tar.gz` vào `.cache/dependencies/`; CMake dùng file đó và vẫn kiểm SHA-256. Cache/build bị loại khỏi Git. Máy mới cần HTTPS tới upstream nếu chưa có cache; runtime validation không tải dependency/schema.

Schema được nhúng qua generated header trong build directory. Không sửa header generated; sửa [schema nguồn](../../schemas/hardware.schema.json) rồi build lại.

Các thư viện nghiệp vụ có dependency tường minh. `sbk_edge_domain` là INTERFACE target thuần C++ trong G0.1; `sbk_edge_config` chứa loader/validator. Chỉ các module có implementation mới được đưa vào CMake.

## Dùng CLI

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime \
  --validate-hardware \
  --hardware-config configs/lab/lab-3rs485-4eth.hardware.json
```

Xem [hardware config v1](hardware-config-v1.md) cho scope, adapter/giới hạn và exit code. CLI chưa phải daemon runtime và chưa chạy field IO/control.

Unit tests dùng GoogleTest/CTest; `tests/config_cli_test.py` dùng Python standard library để kiểm process/JSON output/exit code thực tế. Không cần pytest cho nhóm smoke CLI này; pytest vẫn là lựa chọn integration/QEMU về sau.

## Staging native và giới hạn deploy

CMake có install component tối thiểu cho CLI và license notices của dependency runtime trực tiếp:

```sh
cmake --install build/linux-release --prefix "$PWD/build/sbk-edge-native-stage" --component Runtime --strip
```

Staging này phục vụ kiểm tra native artifact, chưa là rootfs/image production hoặc gói RAUC. Không chứa source nghiệp vụ; giữ debug symbols trong build gốc để chẩn đoán. Dependency/OS runtime cần thiết và nghĩa vụ license của image hoàn chỉnh còn thuộc packaging target.

Artifact hiện là Linux x86_64. Không copy binary này lên board ARM64 rồi coi là deploy đúng; target cần ABI/toolchain/sysroot và các gate riêng.

Sau đợt đổi tên, executable là `sbk-edge-runtime`; staging mới ở `build/sbk-edge-native-stage/`. Native staging/binary tên cũ được giữ trong build directory để đối chiếu evidence trước đổi tên, không thuộc install allowlist hiện tại. Các public include dùng `sbk_edge/`, namespace `sbk::edge`, CMake option dùng prefix `SBK_EDGE_`.

## CI và evidence

Workflow [native.yml](../../.github/workflows/native.yml) chạy Debug/Release trên runner Ubuntu 24.04, pin checkout bằng commit và chỉ có quyền đọc contents. Không đưa credential vào source hoặc cache. [Run G0.1](https://github.com/test2012vnz/sbk_linux/actions/runs/45102295770) đã pass cả hai job tại commit source `c69af50`; xem [báo cáo GitHub](../releases/g0.1-github.md). Kết quả hosted CI và ASan local được ghi riêng.

[Xem baseline ESP32](aster-baseline.md) và báo cáo nghiệm thu trong `docs/releases/` cho trạng thái thực tế. Native pass không thay thế QEMU/HIL, physical IO, network/IPsec hoặc boot/OTA security gate.

[Báo cáo đổi tên sang sbk-edge-linux](../releases/g0.1-rename.md) ghi kết quả và checksum sau đổi tên; [báo cáo G0.1 gốc](../releases/g0.1-native.md) giữ nguyên tên/artifact tại thời điểm nghiệm thu trước đó.

Điều chỉnh mới nhất dùng public include `sbk_edge/` và namespace `sbk::edge`: [evidence include layout](../releases/include-layout.md). Snapshot artifact trước điều chỉnh ở `build/evidence/pre-include-layout/`.
