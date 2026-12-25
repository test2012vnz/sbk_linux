# Kế hoạch tách lab/mock và build production

P1–P2 đã hoàn thành native. P3 đã kiểm quan sát cổng PL10 và production
bootstrap Ethernet x86_64 trên VMware ngày 11/12/2026. P4 và P5 còn các
gate cross-build, đóng gói và board/HIL.

Tài liệu này mô tả cách giữ lab/mock trong repository, dùng chung RuntimeCore
và tạo artifact production theo capability được hỗ trợ. P1, P2 và bootstrap
Ethernet native P3 được mô tả trong [tài liệu kỹ thuật](runtime-core-variants.md).
Cross-build, đóng gói và phát hành sản phẩm nằm ở P4–P5.

## 1 Mục tiêu và baseline trước P1

Đầu ra mong muốn là một codebase cho host, QEMU và nhiều board thật. Số cổng vẫn lấy từ hardware config; board khác phần cứng tương thích không cần sao chép firmware hoặc sửa business logic. Lab/mock phục vụ phát triển và regression; production dùng backend Linux đã kiểm chứng trên target.

| Nội dung | Hiện trạng G0.2 bước 5 | Đầu ra cần bổ sung |
| --- | --- | --- |
| Runtime engine | LabRuntime có lifecycle, worker, heartbeat và cleanup; tạo mock trực tiếp | Tách phần điều phối chung khỏi bootstrap chọn backend |
| Registry/binding | Builder chỉ nhận environment lab, physical ID có prefix mock và SimulationProvenance | Contract xác thực binding theo backend, giữ kiểm required/conflict/ownership |
| Backend Linux | Có runtime epoch từ getrandom | Resolver, owner, probe và transport thật theo từng capability |
| CMake | Mock và lab runtime được add vô điều kiện | Variant production loại chúng khỏi build graph và link graph |
| Executable | Chỉ validation; chưa link LabRuntime | CLI lab riêng trong development; production chỉ chạy backend thật |
| Install | CLI cùng ba notice dependency trực tiếp | Allowlist, dependency runtime, manifest/SBOM, debug riêng và package theo target |
| Kiểm chứng | 203/203 CTest native trên Debug/Release/ASan; ba profile Release pass UID 65534 | Gate variant/package, QEMU, board/HIL và release tương ứng |

Ở baseline bước 5, tắt BUILD_TESTING chỉ bỏ tests và lab/mock còn được add vô điều kiện. P1 đã thêm variant: development vẫn có lab/mock khi tắt tests; module production loại nhánh lab/mock nhưng root configure bị chặn vì chưa có backend thật. P2 đã nối lab vào executable development; staging chỉ có executable và notices, chưa là production image. Không suy từ tên file hoặc từ việc build Release rằng đã có ứng dụng production.

Tham chiếu hành vi hiện tại: [runtime lab](runtime-lab-engine.md), [registry](hardware-registry.md), [build native](linux-build.md), [nghiệm thu bước 5](../releases/g0.2-step5-native.md).

## 2 Hai chiều cấu hình độc lập

Build variant xác định khả năng có trong chương trình; target xác định chương trình chạy trên ABI/phần cứng nào. Hardware profile chỉ chọn và ánh xạ các khả năng đã được build, không tự bổ sung driver còn thiếu.

| Chiều | Lựa chọn dự kiến | Ý nghĩa |
| --- | --- | --- |
| Variant | development | Cho phép lab/mock và công cụ test có khai báo; có thể dùng backend thật sau khi được tích hợp |
| Variant | production | Chỉ backend thật được hỗ trợ; không chứa lab bootstrap, mock hoặc fault injection |
| Target | Native Linux x86_64 | Phát triển, kiểm build/package và adapter Linux trong môi trường host cách ly |
| Target | QEMU ARM64 | Kernel/rootfs, ABI và hardware profile dành cho board ảo |
| Target | Board cụ thể | Toolchain/sysroot, profile và compatibility của board đã nghiệm thu |
| Chế độ kiểm thử | HIL | Test trên phần cứng thật bằng artifact được ghi rõ variant/target; không là một ABI mới |

Board thật có thể chạy development build với mock để thử lifecycle. Muốn kiểm I/O thật phải chọn real backend và profile phù hợp. QEMU chạy production variant cũng chỉ chứng minh những tài nguyên ảo/thật được đưa vào máy ảo; không chứng minh RS485 điện, modem/RF, watchdog hay storage của board sản phẩm.

P1 triển khai CMake cache enum **SBK_EDGE_BUILD_VARIANT=development|production**.
Development là mặc định. Production bootstrap Ethernet hiện configure trên
native Linux x86_64 với BUILD_TESTING và cả hai sanitizer OFF. Gate từ
chối các target khác và yêu cầu thành phần ngoài phạm vi. Suite mock
chạy ở build directory development riêng.

Không thêm nhiều cờ enable-mock/enable-lab có thể mâu thuẫn. Target cần backend hoặc runtime production chưa có thì build target đó bị từ chối rõ nguyên nhân; không thay bằng validation CLI rồi đóng nhãn production.

## 3 Kiến trúc tách component

Giữ phần điều phối runtime tại apps/runtime để phù hợp ownership hiện tại. Tách **RuntimeCore** không include/link mock; **LabRuntime** giữ API làm facade cho lab, còn **ProductionRuntime** là bootstrap cho backend thật. Không nhân đôi vòng đời start/stop, registry store, heartbeat và queue.

```mermaid
flowchart TD
    D[Domain và config dùng chung] --> C[RuntimeCore]
    P[Platform contracts và worker] --> C
    C --> L[LabRuntime bootstrap]
    C --> R[ProductionRuntime bootstrap]
    M[Mock catalog resolver owner probe] --> L
    X[Linux resolver owner probe transport] --> R
    L --> DEV[Executable development có chế độ lab]
    R --> DEV
    R --> PROD[Executable production chỉ backend thật]
```

Mũi tên thể hiện thành phần cung cấp cho lớp phía dưới. Nhánh ProductionRuntime chỉ được nối ở P3 sau khi có backend thật; P1 chưa tạo production daemon giả.

| Component/file dự kiến | Trách nhiệm |
| --- | --- |
| apps/runtime/include/sbk_edge/runtime/runtime_core.hpp, apps/runtime/runtime_core.cpp | Vòng đời, owner/worker collection, first-progress gate, publication, heartbeat, cancellation và cleanup |
| apps/runtime/include/sbk_edge/runtime/lab_runtime.hpp, apps/runtime/lab_runtime.cpp | Giữ facade hiện có; tạo mock từ profile/catalog lab tường minh rồi đưa dependency vào core |
| apps/runtime/include/sbk_edge/runtime/production_runtime.hpp, apps/runtime/production_runtime.cpp | Nạp policy/profile production, chọn backend thật được build và thực thi gate tương thích |
| apps/runtime/main.cpp | Parse chế độ; chọn bootstrap đúng variant; bridge signal sang thread context an toàn |
| platform/include/sbk_edge/platform/ | Contract resolve/acquire/probe, identity và deadline; không lộ kiểu mock vào core |
| platform/linux/include/sbk_edge/platform/linux/, platform/linux/src/ | Adapter tài nguyên thật; kiểm identity và quyền; không tự đổi route/firewall |
| platform/mock/ | Catalog, lease, simulated probe và fault injection chỉ development/test |
| libs/domain/include/sbk_edge/domain/resource_resolution.hpp, libs/domain/src/hardware_registry.cpp | Phân biệt binding mô phỏng/thật; policy hợp lệ, uniqueness, required/optional và identity consistency |

RuntimeCore nhận dependency do composition root tin cậy tạo ra; config không được tải arbitrary shared library, shell command hoặc tự chọn implementation ngoài allowlist. Kiểm backend/environment phải ở bootstrap và registry contract; chỉ ẩn option trên help là chưa đủ.

Builder hiện có lab guard và mock prefix. Khi thêm binding thật phải đặc tả provenance/identity tương ứng, phân biệt model mô phỏng với tài nguyên OS đã xác minh. Không chỉ xóa guard, đổi prefix hoặc đặt resources_verified=true. Kiểm selector/identity phải được nối tới owner thực sự acquire, tránh việc resolve một tài nguyên rồi mở nhầm tài nguyên khác.

Mỗi physical RS485 vẫn có đúng một owner/context. Probe và protocol dùng cùng owner/scheduler, không mở UART thứ hai để health-check. Ethernet observer chỉ quan sát; net-agent sở hữu policy mạng. Shared core không cấp quyền control chỉ vì resource mở thành công.

## 4 Flow khởi động và dừng

```mermaid
flowchart TD
    A[Process start: variant và mode] --> B{Mode được build cho phép?}
    B -- Không --> E[Từ chối có reason và exit code]
    B -- Có --> C[Load và validate profile cùng policy]
    C --> V{Environment backend và target tương thích?}
    V -- Không --> E
    V -- Có --> D[Resolve identity tài nguyên thực hoặc catalog lab tường minh]
    D --> G{Required và conflict gate đạt?}
    G -- Không --> F[Cancel và cleanup owner đã tạo]
    G -- Có --> H[Acquire owner và tạo context theo logical ID]
    H --> I{Required first progress đạt deadline?}
    I -- Không --> F
    I -- Có --> J[Publish registry và status nguyên khối]
    J --> K[Running hoặc Degraded: monitor và chức năng được phép]
    K --> S{Stop hoặc lỗi required?}
    S -- Có --> T[Ngừng nhận việc, cancel, join và release]
    T --> U[Stopped hoặc Failed, báo cleanup riêng]
    F --> U
```

- Production từ chối lab profile và mọi mock adapter; development lab từ chối production profile như hiện tại. Validation-only có thể kiểm file thuộc môi trường khác nhưng không acquire tài nguyên và không báo readiness.
- Required thiếu/sai/quyền không đủ chặn startup theo contract hiện tại; optional lỗi làm Degraded, chặn chức năng phụ thuộc và giữ nguyên topology. Không mặc định đổi port hoặc chuyển mock.
- View chỉ được publish sau gate; giữ epoch/generation/revision, lifetime immutable và freshness. Mất resource required sau startup đi qua fail-safe/cleanup đã chốt.
- resources_verified chỉ phản ánh phạm vi tài nguyên đã xác minh; capability chưa kiểm phải giữ unavailable/unknown. ready_for_control còn phụ thuộc executor, device profile, arbitration, input quality và policy; các bước tách/build không được bật cờ này.
- SIGINT/SIGTERM đi qua sigwait/signalfd hoặc bridge tương đương rồi mới gọi request_stop; API hiện tại không async-signal-safe. Process supervisor chỉ restart theo policy có backoff, không replay control cũ.
- Manager chỉ publish config sau commit; hardware topology đổi cần maintenance/restart. Profile hash của buffer đã validate tiếp tục dùng để truy vết, không phải chữ ký hay quyền tự đổi hardware.

## 5 Ranh giới build, link và install

| Target/nhóm | Development | Production |
| --- | --- | --- |
| Domain/config/platform contracts/RuntimeCore | Có | Có |
| Linux epoch và backend thật được target hỗ trợ | Có khi tích hợp | Có theo capability công bố |
| sbk::edge::lab_runtime, sbk::edge::platform_mock | Có | Không tạo target, không compile hoặc link |
| Test runner/GoogleTest/simulator/fault injection | Theo BUILD_TESTING | Không trong release build/package |
| CLI --run-lab và duration phục vụ lab | Có sau G0.2 bước 6 | Không biên dịch handler; truyền vào phải bị reject |
| CLI validation | Có | Giữ để kiểm config; không tự khởi động I/O |
| Production bootstrap/daemon | Sau P3 | Chỉ sau P3 và gate target |

Gate cần có bốn lớp: configure kiểm variant/capability; build/link graph kiểm dependency bắc cầu; install/package kiểm allowlist; runtime test từ chối mode/profile/backend sai. Giữ link map/CMake dependency metadata trước strip. nm/strings chỉ hỗ trợ khảo sát, không đủ chứng minh code mock đã được loại, nhất là sau strip/LTO.

Production package không lấy toàn bộ build directory hoặc repository. Chỉ cài runtime binaries/libraries cần thiết, Web dist khi có, service template, public trust material và notices/license được quản lý. Không cài mock/lab libraries, test executables, configs/lab, fixture, source nghiệp vụ, .git, build cache, compiler, debug symbols, public source map hoặc credential/signing private key.

Ứng dụng không chứa source không có nghĩa binary không thể bị phân tích. Quyền OS, boot integrity và bảo vệ key là các lớp riêng theo [thiết kế bảo mật](../architecture/production-security.md). Phân phối thành phần bên thứ ba vẫn phải có hồ sơ license/source phù hợp; không áp dụng quy tắc loại source để bỏ nghĩa vụ đó.

## 6 Quy trình build ứng dụng production dự kiến

### 6.1 Chốt input trước khi build

1. Chọn commit đã review/duyệt, khóa dependency và build từ checkout sạch trong CI/release workspace riêng. Working tree hiện có chưa commit không là input phát hành production.
2. Chọn target descriptor: CPU/instruction baseline, endianness, ABI, libc, dynamic loader, compiler/libstdc++, kernel baseline, init/service manager và phiên bản SDK/sysroot. Không dùng -march=native trong cross-build.
3. Ghi SDK/toolchain/sysroot digest, build recipe/version và dependency runtime của target. SDK/BSP cần ở bước tích hợp này; không bắt buộc build lại kernel cho mỗi thay đổi ứng dụng nếu ABI/runtime không đổi.
4. Chốt danh sách capability/backend được release hỗ trợ, hardware profile version và update-platform compatible/layout/schema. WAN/LAN bind logical Ethernet ID trong site config; mẫu hai cổng một WAN, một LAN.
5. Chuẩn bị archive dependency đúng hash hoặc mirror có kiểm soát. Compiler/header/library target lấy từ SDK/sysroot; công cụ chạy trên build host được tìm riêng, tránh link nhầm host library.

QEMU có descriptor/profile/kernel/rootfs riêng. Một app artifact có thể dùng trên nhiều board nếu cùng ABI/runtime/instruction baseline và capability đã kiểm chứng; số cổng khác nhau chỉ đổi profile. Board khác ABI hoặc dependency cần artifact khác từ cùng codebase.

OpenSSL Crypto native hiện là distro 3.0.13, minimum API 3.0; mục tiêu product đã chọn là OpenSSL 3.5 LTS. Release recipe phải khóa package target và evidence tương ứng, không copy libcrypto từ máy phát triển để lấp dependency thiếu.

### 6.2 Luồng CI và artifact

```mermaid
flowchart TD
    A[Commit sạch và dependency lock] --> B[Development build: unit integration sanitizer]
    A --> C[Target SDK và production configure]
    C --> D[Cross-build và link graph audit]
    D --> E[Install vào staging rỗng]
    E --> F[Tách debug riêng và kiểm package allowlist]
    F --> G[Manifest SBOM checksum và compatibility]
    B --> H{Các gate release đạt?}
    G --> H
    H -- Chưa --> X[Giữ candidate và báo gate còn thiếu]
    H -- Có --> I[Test artifact trên QEMU hoặc board phù hợp]
    I --> J{Gate target HIL và recovery đạt?}
    J -- Chưa --> X
    J -- Có --> K[Ký artifact cuối và lưu kho release]
    K --> L[Deploy hoặc OTA trong phạm vi được ủy quyền]
    L --> M[Health confirm, theo dõi và rollback theo policy]
```

QEMU và board có báo cáo riêng; QEMU không thay HIL. Candidate OTA cần chữ ký test để thử quy trình trước khi ký release bằng khóa production ở môi trường được kiểm soát. Artifact đã ký release cần verify/smoke ở môi trường phù hợp; không chỉnh bytes sau khi ký.

### 6.3 Lệnh minh họa sau khi P1–P4 hoàn thành

**Chưa chạy được như quy trình production ở repository hiện tại.** SBK_EDGE_BUILD_VARIANT đã có ở P1; real backend, toolchain target, release audit và package recipe trong phần này chưa được triển khai. Các preset linux-debug/linux-release/linux-asan vẫn dùng theo [hướng dẫn native](linux-build.md); linux-production-check chỉ kiểm configure bị chặn, không tạo artifact production.

Trong Linux CI, job cấp các biến SBK_EDGE_TOOLCHAIN_FILE, SBK_EDGE_BUILD_DIR và SBK_EDGE_STAGE_DIR trỏ tới toolchain đã khóa và thư mục build/staging mới, tách theo target/version. Không dùng chung CMake cache giữa ABI/SDK/variant khác nhau; không install thẳng vào /usr của build host.

```sh
cmake -S . -B "$SBK_EDGE_BUILD_DIR" -G Ninja \
  --toolchain "$SBK_EDGE_TOOLCHAIN_FILE" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DSBK_EDGE_BUILD_VARIANT=production \
  -DBUILD_TESTING=OFF \
  -DSBK_EDGE_ENABLE_SANITIZERS=OFF \
  -DCMAKE_INSTALL_PREFIX=/usr

cmake --build "$SBK_EDGE_BUILD_DIR" --parallel 2

DESTDIR="$SBK_EDGE_STAGE_DIR" \
  cmake --install "$SBK_EDGE_BUILD_DIR" --component Runtime
```

Toolchain file chọn compiler/sysroot và quy tắc tìm package target. [CMake toolchains](https://cmake.org/cmake/help/latest/manual/cmake-toolchains.7.html) mô tả cơ chế cross-build này; [DESTDIR](https://cmake.org/cmake/help/latest/envvar/DESTDIR.html) thêm staging root trước install prefix, nên binary dự kiến ở $SBK_EDGE_STAGE_DIR/usr/bin/sbk-edge-runtime. Buildroot recipe cũng phải ép cùng variant/dependency policy khi tích hợp, không duy trì quy tắc production thứ hai khác CMake.

RelWithDebInfo được chọn để giữ thông tin chẩn đoán trong build/kho kín; bản ship được tách debug và strip bằng công cụ đúng target. Ví dụ cho một binary, sau install và trước checksum/ký:

```sh
"$SBK_EDGE_OBJCOPY" --only-keep-debug \
  "$SBK_EDGE_STAGE_DIR/usr/bin/sbk-edge-runtime" \
  "$SBK_EDGE_DEBUG_DIR/sbk-edge-runtime.debug"

"$SBK_EDGE_STRIP" --strip-unneeded \
  "$SBK_EDGE_STAGE_DIR/usr/bin/sbk-edge-runtime"

"$SBK_EDGE_OBJCOPY" \
  --add-gnu-debuglink="$SBK_EDGE_DEBUG_DIR/sbk-edge-runtime.debug" \
  "$SBK_EDGE_STAGE_DIR/usr/bin/sbk-edge-runtime"
```

CI phải tạo debug directory riêng ngoài staging, kiểm biến/path hợp lệ và dùng objcopy/strip trong SDK tương ứng; chưa có script tự động các bước này. Debug artifacts liên kết qua build ID/checksum và quyền truy cập riêng. Cơ chế only-keep-debug/debuglink được mô tả trong [GNU objcopy](https://sourceware.org/binutils/docs/binutils/objcopy.html); strip không mã hóa code.

Sau đó job release phải audit CMake/link metadata, ELF machine/interpreter/NEEDED và symbol-version requirements; đối chiếu thư viện thực trong target rootfs. Dùng readelf của toolchain hoặc công cụ hỗ trợ đúng định dạng; smoke test trong target tương thích. Không coi ldd trên host x86_64 là bằng chứng chạy được binary ARM hoặc dùng CTest native để nhận nghiệm thu target.

### 6.4 Đóng gói và hồ sơ release

| Artifact | Nội dung/điều kiện |
| --- | --- |
| Application payload | Nội dung staging đã allowlist, owner/mode cố định, binary/library theo target; có thể đưa vào recipe image hoặc updater |
| Debug package riêng | Debug symbols/build ID, không nằm trong gói ship, rootfs hoặc diagnostic export công khai |
| Manifest | Commit/source digest, variant, target tuple, SDK/compiler/sysroot digest, flags, dependency lock, profile/schema compatibility, file list/hash/size/mode và build ID |
| SBOM/license | Thành phần trực tiếp/bắc cầu và OS runtime cần thiết, version/source/hash/license/notices; công cụ/format được chốt trong P4 |
| Evidence | Kết quả host/CI/QEMU/board/HIL tách riêng, log redacted, artifact checksum và các gate chưa đạt |
| Package/bundle cuối | Version, compatibility, checksum và chữ ký xác minh được; signing private key không nằm trong payload hoặc gateway |

Theo [thiết kế mở rộng service/OTA](../architecture/service-evolution-ota.md), manifest release tương lai còn ghi provide/require contract và feature của từng service, activation group, config/data schema read/write ranges, migration/data generation binding, allowed source/rollback release và trial health policy. Metadata compatibility phải nằm trong phạm vi chữ ký hoặc được bind bằng digest đã ký. Đây là yêu cầu P4/OTA, chưa thêm schema/generated manifest hoặc sửa build pipeline.

Đường dẫn đề xuất: executable /usr/bin/sbk-edge-*, static assets/trust/notices trong vùng /usr/share/sbk-edge/ có phân nhóm; active config /etc/sbk-edge/, IPC/lock /run/sbk-edge/, state /var/lib/sbk-edge/ hoặc data mount do layout quy định. Recipe P4 phải chốt chính xác allowlist và quyền, không dựa vào tên folder để cấp quyền.

Không nhúng cấu hình công trình, private identity/VPN/TLS key hoặc release signing key vào binary/ảnh dùng chung fleet. Hardware profile được chọn qua provisioning có version/compatible, có thể nằm trong image/profile package nếu thiết kế target quy định; app update không tự ghi đè active hardware profile/config/state/credential. Public CA/trust anchor được phép đóng gói theo policy version/rotation.

Frontend Vue/Vite khi triển khai được build từ lock riêng, chỉ cài dist đã audit; Node/npm, TypeScript source và source map không được ship theo mặc định. Hiện chưa có frontend production để nghiệm thu.

## 7 Deploy ứng dụng, image hệ thống và OTA

| Luồng | Phạm vi và trách nhiệm |
| --- | --- |
| Deploy development lên board | Artifact đúng ABI trong môi trường thử có ủy quyền; ghi rõ mock hay real; có đường quay lại bản trước |
| Deploy application production | Gói app đã ký/xác minh qua cơ chế cài đặt có transaction/rollback; không ghi đè từng binary đang chạy bằng thao tác copy thủ công |
| Build rootfs/image | Recipe target tích hợp app payload, runtime libraries, init/service permissions, network/IPsec, updater và layout; thay đổi kernel/BSP khi cần |
| Provision thiết bị | Identity/credential/hardware mapping riêng từng thiết bị; quy trình riêng, không phải một bước compile ứng dụng |
| OTA hệ thống | UpdateBackend/RAUC kiểm chữ ký/hash/compatible, maintenance, inactive slot, trial boot, health confirm và rollback/recovery |

Mặc định release product đầu tiên đi qua rootfs A/B đã thiết kế; application payload là input của recipe image. Chưa mặc định có cơ chế app-only A/B riêng. Nếu cần app-only update phải thiết kế atomic switch, stop/start, health và rollback software/config/data thành kế hoạch riêng. Cài app thành công không đồng nghĩa boot A/B hoặc OTA đã pass.

Theo [RAUC Basics](https://rauc.readthedocs.io/en/latest/basic.html), bundle chứa payload/manifest và yêu cầu chữ ký; tích hợp boot/health/layout vẫn là trách nhiệm của thiết kế target. Web/MQTT/Cloud chỉ tạo update job qua cùng UpdateBackend; một install owner. Rollback phải giữ tổ hợp software, hardware profile, data schema và security policy hợp lệ, không phá schema dùng chung trước khi xác nhận phiên bản mới.

Đối với OTA thường xuyên, [service evolution](../architecture/service-evolution-ota.md) bổ sung gate: kiểm tập service/IPC sau activation trước cài; Manager và từng persistent owner prepare/migrate dữ liệu trong maintenance; giữ cặp software/data generation rollback hợp lệ. Trial mặc định chưa mở config write API. Sau confirm chỉ mở lại write khi policy rollback sau-confirm không âm thầm mất config mới; telemetry/credential/security counter có policy riêng. Không coi rootfs rollback tự sửa được data schema trên phân vùng dùng chung.

Boot health phải kiểm required service graph, schema/IPC admission và local I/O progress theo target; không chỉ process/socket alive hoặc Cloud online. Application-only update là transaction riêng cả dependency group, có recovery/health/rollback; rootfs A/B tiếp tục là default đầu tiên. Giảm download bằng component selection/adaptive transfer là tối ưu sau correctness, vẫn xác minh artifact cuối. Flow và các gate power-cut/migration/old-new matrix ở tài liệu trên; chưa có updater hoặc board OTA evidence mới.

Runtime dùng UID/device permission tối thiểu. net-agent sở hữu WAN/LAN, route/firewall/IPsec; update-agent/backend sở hữu ghi slot. Không chạy toàn bộ ứng dụng bằng root để tránh cấu hình quyền. systemd template chỉ áp dụng trên image có systemd; Buildroot/init khác cần LifecycleBackend tương ứng.

Chỉ bật northbound Modbus TCP/IEC104, Web/MQTT theo zone/ACL/capability của release. Tunnel IPsec bắt buộc mất thì chặn lưu lượng thuộc policy, không chuyển plaintext; điều khiển local tiếp tục theo fail-safe đã chốt. Các service/giao thức này chưa nằm trong engine bước 5, phải nghiệm thu cùng phần triển khai tương ứng trước khi công bố tính năng.

## 8 Các bước triển khai để duyệt

P1–P2 dưới đây **đã được duyệt và hoàn thành native**; P3–P5 **chưa được duyệt/chưa triển khai**. Mỗi bước có đầu ra độc lập; duyệt P1 không đồng thời cho phép driver, thay mạng host, flash board hoặc OTA thật.

### P1 — Tách runtime core và rào build development/production

- Mục tiêu: giữ lab chạy như hiện tại, core không phụ thuộc mock, production configure không âm thầm tạo bản lab hoặc validation-only gắn nhãn production.
- Phạm vi: root CMakeLists.txt/CMakePresets.json, platform/CMakeLists.txt, apps/runtime/CMakeLists.txt; thêm runtime_core.hpp/.cpp, chuyển phần điều phối từ lab_runtime.cpp và giữ lab_runtime.hpp facade; điều chỉnh tests/CMakeLists.txt và tests/unit/runtime/; cập nhật technical docs/evidence. Main/CLI validation giữ contract hiện tại.
- Cách làm: thêm enum variant; target sbk::edge::runtime_core chỉ phụ thuộc domain/config/platform contracts cần thiết; LabRuntime tạo resolver/factory/probe mock và truyền qua interface. Mock/lab target chỉ tồn tại trong development. Production runtime chưa có backend thì configure/build entrypoint production bị chặn bằng lỗi có nguyên nhân; không tạo implementation placeholder rồi báo ready.
- Tương thích: giữ schema/config v1, logical ID, CLI/exit code, LabRuntime public behavior và cờ diagnostics false; không có persistent migration. Registry vẫn giữ lab-only binding policy tới P3, không tuyên bố core đã xử lý binding thật.
- Kiểm thử: bộ 203 hiện tại cộng regression cho facade/lifetime và dependency graph; Debug/Release/ASan development; gate production chưa hỗ trợ phải fail đúng lý do; kiểm không tạo target mock/lab trong nhánh production bằng configure harness phù hợp. Không đòi một production binary ở bước này.
- Hoàn thành khi: core tách được, lab không đổi hành vi, dependency không vòng và docs mô tả đúng phần production còn thiếu.

Kết quả P1: core/facade và variant đã có; 215/215 CTest trên Debug/Release/ASan, 11 core tests cùng ba profile lab pass Release UID 65534. Sửa race startup cancellation phát hiện trong ASan và thêm regression tường minh. Registry/schema/dependency/CLI giữ contract cũ; production configure bị chặn trước fetch. Xem [technical docs](runtime-core-variants.md) và [evidence](../releases/p1-runtime-core-native.md).

### P2 — CLI lab và process integration G0.2 bước 6

- Mục tiêu: chạy engine lab từ development executable, duration bounded, SIGINT/SIGTERM và exit code có contract.
- Phạm vi: apps/runtime/main.cpp, bootstrap lab nếu cần, platform/linux/ cho signal bridge; tests/integration/runtime_lab_test.py, test CMake và technical docs. Không thêm production I/O hoặc driver.
- Tương thích: validation mode giữ nguyên; --run-lab tường minh, từ chối production profile và mode mâu thuẫn; không bật resources_verified/ready_for_control.
- Kiểm thử/hoàn thành: ba profile cùng binary, optional degraded, lỗi required/timeout, process cancellation và cleanup trong budget lab; signal đi qua context an toàn. Gate build bảo đảm handler lab không thể đi vào variant production sau khi production entrypoint có ở P3.

P2 phía trên đã hoàn thành native: run-lab/JSONL/duration/signals, bounded stdout, guard main không có lab handler; 218/218 CTest Debug/Release/ASan. Ba profile lab, 13 core tests và 13 process case pass Release UID 65534. Phần sửa shutdown race core đã có duyệt bổ sung và regression clean-stop/genuine-fault. Xem [technical CLI](runtime-lab-cli.md) và [nghiệm thu P2](../releases/p2-runtime-cli-native.md).

### P3 — Backend Linux thật và production bootstrap

Nhánh quan sát cổng phục vụ PL10 đã chạy native trong Ubuntu VMware với
profile lab, veth và PTY. Theo dõi riêng các mục production bootstrap,
board/HIL và quyền điều khiển target. [Quan sát cổng Linux trên VMware](p3-linux-ports-vmware.md).

- Mục tiêu: chuyển contract từ lab-only sang backend thật mà vẫn giữ toàn bộ invariant; hoàn thành production runtime tối thiểu theo capability được công bố.
- Phạm vi: resource_resolution.hpp/hardware_registry.cpp và test contract; platform/linux/ resolver/owner/probe/transport; production_runtime.hpp/.cpp, main/CMake; board_profiles/<target>/, schema chỉ khi contract mới bắt buộc; tests/integration và tests/hil, docs.
- Cách làm: đặc tả real identity/provenance/adapter allowlist; verify selector với tài nguyên được acquire; hỗ trợ Linux serial và Ethernet observation trước, rồi peripheral theo profile. Serial operating/site config và direction-control RS485 phải được chốt; backend chưa có không được khai báo required có thể dùng. Không sửa route/firewall trong resolver.
- Tương thích: giữ lab fixtures và logical IDs; nếu đổi schema phải version/migration rõ, không nới silent default. Hardware khác count dùng config; khác driver dùng adapter có contract. Thay C++ binding contract yêu cầu rebuild consumer, chưa cam kết ABI cũ.
- Kiểm thử: negative fake/mixed binding, duplicate physical resource, permission/identity race và cleanup; PTY/virtual NIC trong môi trường thử cách ly chỉ chứng minh OS boundary; direction/timing/half-duplex, Ethernet và resource thật cần board/HIL. Không gọi probe thành công là thiết bị đã trả lời Modbus hoặc áp dụng control.
- Hoàn thành khi: variant production chạy được capability thật đã khai báo, từ chối profile/mock sai, status/readiness trung thực và dependency graph không có mock/lab. Trước khi sửa code P3 cần chốt adapter contract và target capability cụ thể; chưa có board không cản P1/P2.

Các risk/debt cụ thể cần đóng ở P3, đã đối chiếu trong [nhận xét A–E](g0.2-review-a-e.md):

- Epoch early boot. LinuxRuntimeEpochProvider dùng GRND_NONBLOCK. Lab fail-fast
  khi EAGAIN, production retry với backoff, deadline và cancellation. Unit
  trên VMware đã kiểm retry, timeout và cancel. Boot lạnh và boot-health
  trên board thuộc đợt sau. [getrandom(2)](https://man7.org/linux/man-pages/man2/getrandom.2.html).
- Domain lab coupling: hardware_registry.cpp đang kiểm mock_ethernet/mock_rs485, prefix mock physical ID và SimulationProvenance. Production phải chuyển phần xác thực cụ thể sang adapter/binding contract được tin cậy, để generic domain giữ invariants về key/version/required/conflict/lifetime. Gate kiểm cả literal/source dependency và negative fake/mixed binding; không chỉ bỏ các guard hiện có rồi nhận binding tùy ý.
- OS file input target: R1 hiện chọn Linux file_input.cpp trong platform chung để config không link concrete resource backend. Nếu cần tách OS/host khác, tạo leaf target file-input theo public contract và chọn implementation, thay vì đưa dependency config qua toàn bộ platform_linux chứa resource/process/epoch adapters. Root build vẫn Linux-only; ghi chú này không triển khai hoặc công bố Windows support.

#### Đợt production bootstrap trên Ubuntu VMware

Đã duyệt ngày 10/12/2026 và kiểm CP0–CP3 native ngày 11/12/2026. Đầu ra là daemon Runtime
**Linux x86_64 native** dùng `RuntimeCore` và backend Ethernet chỉ đọc.
Daemon chạy từ artifact `production` cài vào thư mục staging, nạp
`hardware.json` v1 với `"environment": "production"`, tự chạy vòng đời và
dừng sạch. VMware dùng cùng daemon với veth do fixture tạo trong network
namespace riêng. Nó kiểm đường Linux thật tới kernel, còn carrier vật
lý, serial RS485, boot lạnh, ARM64 và triển khai sản phẩm thuộc đợt board.

**Baseline trước triển khai.** `SBK_EDGE_PRODUCTION_UNAVAILABLE` chặn root configure.
`sbk-edge-runtime-service` trong `apps/runtime/managed_main.cpp` gắn
`LabRuntime` và dùng event readiness của supervisor hiện có. Observer
PL10 v2 là composition lab riêng. Daemon đợt này có entrypoint và trạng
thái bootstrap riêng. Supervisor/OTA tiếp tục dùng contract readiness hiện hành. Phần
quan sát Ethernet có thể tách phần đọc rtnetlink dùng chung từ P3 lab,
giữ điều kiện veth/PTY và namespace riêng của composition cũ.

**Hợp đồng startup.**

- Registry nhận kiểu binding Linux do composition tin cậy tạo. Binding
  giữ danh tính theo namespace, ifindex và MAC đã xác minh. Chỉ khớp tên
  hoặc MAC cho đợt này. Kiểm lại danh tính lúc acquire/probe, bắt đích
  trùng khi hai selector cùng trỏ một link, kể cả khai báo tùy chọn.
  Worker chỉ đọc metadata, với timeout và giới hạn nhận Netlink. Net-agent
  tiếp tục sở hữu thay đổi interface, route và firewall.
- Profile có ít nhất một Ethernet required được hỗ trợ để tránh startup
  rỗng. Thiếu required, profile lab, mock hoặc required dùng capability
  chưa hỗ trợ phải bị từ chối trước khi publish. Optional thiếu hoặc
  unsupported giữ nguyên ID, reason và trạng thái unavailable/degraded.
  Không tự gán lại logical ID khi thiết bị biến mất rồi xuất hiện lại.
- Startup xác minh đường đọc config do owner cấp, đọc một bản nội dung
  có giới hạn để validate và hash. Từ chối symlink/thay file hoặc nguồn
  có quyền ghi sai theo contract đã chốt. Epoch dùng getrandom. Production
  retry EAGAIN với backoff và cancellation trong deadline startup, giữ
  behavior lab. Bắt đầu với timeout 2 giây cho startup và 2 giây cho
  shutdown theo policy mặc định của core, đo và ghi kết quả trên VM.
- Publish snapshot sau first probe thực của tất cả required. Tách chất
  lượng probe khỏi admin up và carrier. Carrier down có thể là quan sát
  hợp lệ trên cùng binding. Mất binding required, mất đảm bảo identity
  do Netlink hoặc quá hạn heartbeat làm mất readiness, cancel, join và
  release theo core. SIGINT/SIGTERM dùng `ProcessSignalBridge`. Restart
  có epoch mới, không phục hồi lệnh cũ.
- Trạng thái bootstrap chỉ mô tả lifecycle, profile/revision/hash,
  epoch/generation, kết quả và reason theo ID logic. Lúc bootstrap thành
  công vẫn giữ `ready_for_control=false`. IPC hiện phân biệt lab v1 và
  Linux observer lab v2. Đợt này nghiệm thu từ trạng thái bootstrap và
  snapshot của RuntimeCore. Đưa trạng thái production sang IPC/PL10 là
  một phạm vi contract tiếp theo.

| Checkpoint | Tệp/thành phần dự kiến | Kiểm thử và tiêu chí qua trên Ubuntu VMware |
| --- | --- | --- |
| **CP0 · Đặc tả** | Chốt quyền đọc, provenance, identity, trạng thái, lỗi/exit code, profile production Ethernet và ngân sách startup/shutdown. Kiểm cache/toolchain, UID thường và khả năng tạo netns. | Pin source/flags và profile. Có oracle độc lập `ip -j link`, kế hoạch kiểm network trước/sau và danh sách artifact cài đặt. Rà hunk chung CMake và boundary supervisor đang có. |
| **CP1 · Backend và core** | `libs/domain/` cho binding/registry/status, `platform/linux/` cho Netlink resolver/factory/probe và epoch, `apps/runtime/` cho composition. Tái dùng loader, store và worker của RuntimeCore. | Một incremental build Debug cho nhóm thay đổi. Unit kiểm giả mạo/trộn provenance, trùng identity, thiếu required/optional, đổi identity giữa resolve và acquire, EAGAIN/EINTR/timeout/cancel, first progress, heartbeat và cleanup. Root production vẫn chặn trong giai đoạn này. |
| **CP2 · Daemon và build gate** | Thêm `production_runtime.hpp/.cpp`, entrypoint riêng và wiring tại `apps/runtime/CMakeLists.txt`, `CMakeLists.txt`, `CMakePresets.json`, cập nhật `tests/unit/runtime/build_variant_test.py` và thêm process fixture. | Sau khi backend thật và daemon nối đủ, thay gate toàn cục bằng điều kiện hỗ trợ cụ thể cho native Linux x86_64. Build Release với `BUILD_TESTING=OFF` và sanitizer OFF, cài Runtime vào staging riêng. Chạy binary đã cài với 1 và 2 Ethernet, admin up/carrier down, thiếu optional, lỗi required, sai profile/quyền/CLI, xóa rồi tạo lại veth cùng tên, SIGINT/SIGTERM và restart epoch mới. Phải từ chối target ngoài phạm vi và tùy chọn lab/test/sanitizer. |
| **CP3 · Chốt native** | Báo cáo kỹ thuật, manifest, log, graph dependencies và danh sách file cài. | Full Debug một lượt theo phạm vi, Release smoke của artifact production, ASan/UBSan cho parser/owner/lifetime và TSan cho heartbeat/cancel/stop bằng composition tương đương trong build development. Kiểm graph configure/compile/link và staging để xác nhận không có mock, lab, fixture hay credential. Giữ kết quả còn hợp lệ của CP2. |

Nhóm hồi quy có sẵn gồm `build-variant-contract`, `runtime-lab-process`
và `sbk-edge-runtime-core-tests`. Khi thêm test, kiểm discovery rồi dùng
filter riêng cho nhóm bootstrap. Bài production chạy bằng UID thường với
capability set rỗng. Fixture mới được đổi link trong namespace và sẽ so
hash interface, route, rule bên ngoài trước/sau. Dùng build riêng và cache
dependency chỉ đọc. Ca production chạy trên x86_64 native, phân biệt với
ARM, HIL và giới hạn RAM của board.

Giữ schema hardware v1, ID logic, behavior lab và các format PL10 v1/v2
đã phát hành. Consumer C++ được rebuild nếu kiểu binding nội bộ đổi.
Phạm vi này chưa cần migration dữ liệu. Đóng checkpoint native khi build,
install, chạy và dừng daemon thật trong staging, kiểm được mọi gate trên.
P4 cross-build/package, integration theo supervisor sản phẩm, board/HIL
và deployment vẫn được theo dõi riêng.

Sau mỗi checkpoint, lưu lệnh, kết quả, source/profile/binary hash và
toolchain. Khi mọi process đã dừng, xác minh đường dẫn và dọn namespace,
veth, log tạm, bản chuyển nguồn và staging dùng một lần trên VM/Windows.
Giữ log đã chọn và cache phục vụ incremental. Cập nhật [SESSION.md](../../SESSION.md)
và báo cáo trong chat hiện tại.

Release production đã cài một daemon x86_64 và ba tệp giấy phép vào staging.
Đã kiểm 1 và 2 Ethernet, thay binding ở giữa resolve/acquire và khi đang chạy,
quyền config, startup lỗi, SIGINT/SIGTERM và restart. Debug hồi quy 306 unit
và 5 nhóm CTest liên quan. ASan/UBSan và TSan mỗi loại đạt 2/2 nhóm P3.
[Contract daemon đã triển khai](runtime-core-variants.md#5-production-bootstrap-ethernet)
· [Bằng chứng Ubuntu VMware](../../build/evidence/p3-production-bootstrap-vmware-20261211-r1/report.md).

#### Đợt đưa trạng thái cổng production qua IPC lên PL10

Đã duyệt và nghiệm thu native CP0–CP3 ngày 11/12/2026. Đầu ra là luồng chỉ đọc
**Runtime production x86_64 → Unix IPC → Manager HTTPS → PL10**, chạy và
kiểm trên Ubuntu VMware. Nguồn thật là snapshot bất biến của
`RuntimeCore`. Bài kiểm dùng daemon từ bản cài Release production,
Manager HTTPS từ build kiểm riêng và Firefox xác minh CA trên loopback.
Board thật, ARM64, RS485 vật lý, Web qua LAN và đóng gói Manager production
thuộc đợt sau.

**Điểm nối hiện tại.** Daemon production đã có trạng thái Ethernet từ worker
và sự kiện stdout cho bootstrap. Query hiện có nguồn registry lab v1 và
observer Linux lab v2. Nối production trực tiếp từ
`HardwareViewEnvelope`, qua projection của IPC. Stdout tiếp tục phục vụ
log lifecycle. Dùng lại transport CURVE/ZAP, worker đọc và phiên HTTPS
hiện có. [Runtime production](runtime-core-variants.md#5-production-bootstrap-ethernet)
· [Manager HTTPS](pl10-manager-https.md).

**Hợp đồng đề xuất.**

- **IPC.** Giữ wire major 1. Thêm nguồn production vào các tag chưa
  dùng, chỉ thương lượng `production.ports.read` cùng `snapshot.full`
  từ minor 3. Dùng `GetSnapshot` và `query.sock` có giới hạn.
  Đây là capability chỉ đọc cổng, với allowlist public key riêng của
  Manager. Server pin identity và kiểm clock/session/deadline như tuyến
  cũ. Peer v1/v2 hoặc nguồn không khớp bị từ chối rõ. Giữ digest
  descriptor theo bản mới và golden bytes của v1/v2. Giữ nguyên các hợp
  đồng service status, status feed và telemetry hiện có.
- **Lifecycle và độ mới.** Đề xuất startup option
  `--ipc-config /đường/dẫn/runtime-ipc.json` cho endpoint, khóa và
  allowlist ngoài repo. Khi có option, lỗi endpoint/key chặn startup.
  Trong lúc chưa đạt first probe required, bootstrap bị lỗi hoặc đang
  dừng, query chỉ trả unavailable. Pin cùng registry/status revision
  cho một reply. Kiểm gate trạng thái trước khi dùng cache và trước khi
  gửi reply còn xếp hàng; mất binding required, thay config hoặc shutdown
  thu hồi quyền xuất snapshot và dừng listener trước khi giải phóng
  nguồn. Callback chỉ đọc bộ nhớ. Tuổi từng cổng dựa trên lần probe
  thành công thực tế, snapshot dùng timestamp của Runtime, giữ 600 ms
  cho resource và 1 giây cho snapshot. Không làm mới tuổi khi đọc cache.
- **Dữ liệu.** Giữ ID logic, required, lifecycle, profile/revision/hash,
  epoch/generation, status revision, sequence và tuổi. Ethernet có
  admin up, carrier `up/down/unknown` và `identity_verified` khi
  binding còn mới. Carrier down trên binding hợp lệ vẫn giữ admin up
  và trạng thái xác minh. Optional thiếu hoặc khai báo RS485 chưa hỗ trợ
  hiện unavailable cùng reason. Reader làm rỗng trạng thái live của
  từng cổng hết hạn. `ready_for_control=false` toàn luồng. Giới hạn
  IPC theo resource profile hiện có và HTTP 32/128 KiB. Chỉ công bố
  ID logic, không xuất MAC, ifindex, selector, path hoặc key.
- **HTTPS/Web.** Manager chọn rõ
  `runtime.capabilities_source="production_runtime"`. Thêm GET
  `/api/v3/hardware/capabilities` và schema response riêng. Dùng quyền
  `hardware.read`, TLS, no-store, deadline và giới hạn hiện có. Thiếu
  phiên nhận 401, thiếu quyền nhận 403, không có nguồn hoặc mẫu hết hạn
  nhận 503. Khi Runtime trả unavailable, Manager xóa mẫu cũ. Khi mất kết
  nối, UI ẩn dữ liệu muộn nhất lúc hết tuổi và chỉ nhận lại từ epoch
  hoặc phiên IPC đã xác minh. PL10 thêm mục **Ethernet · Runtime production**
  để chọn tường minh và hiển thị admin, carrier, chất lượng quan sát, tuổi.
- **Tương thích.** Lệnh production chỉ có `--hardware-config` tiếp tục
  khởi động như hiện tại. Cấu hình Manager thiếu trường source giữ nguồn
  cũ. API v1/v2, JSONL import, khóa IPC hiện có và hardware schema v1 giữ
  contract, không yêu cầu migration dữ liệu. Build production vẫn chỉ
  cài Runtime, không gắn Manager Web production. Tách phần tạo khóa lab
  đang cùng translation unit với transport trước khi đưa IPC vào binary
  production; test provision khóa tạm ngoài gói cài.

| Mốc | Tệp/thành phần dự kiến | Tiêu chí nghiệm thu trên Ubuntu VMware |
| --- | --- | --- |
| **CP0 · Chốt contract** | Đối chiếu observer v2, production snapshot, giới hạn và IPC host. Chốt tag/minor, schema config/API, lý do lỗi, lifecycle và layout credential. | Pin baseline, toolchain, manifest và lệnh kiểm. Chốt mode socket private 0700/0600 cho fixture, xác minh khả năng kiểm riêng UID/group với mode 0750/0660 và thư mục key riêng. Đo khả năng chạy veth cách ly và Firefox tin CA. Lưu mẫu hợp lệ/sai theo từng version. |
| **CP1 · Runtime và IPC** | `apps/runtime/production_main.cpp`, read source và CMake leaf; `libs/ipc/`, `schemas/ipc/runtime_read/v1/`, tests codec/transport và tách helper sinh khóa lab. | Query native thật với daemon production. Đạt không có snapshot trước ready, thiếu required, sai peer/pin, từ chối nguồn cũ, replay/cursor lùi và giới hạn frame. Mất required/hardware config thu hồi snapshot đã cache và reply đang chờ. Kiểm resource stale khi snapshot còn hiệu lực, shutdown và vòng đời socket. Kiểm lại build variant và graph production. |
| **CP2 · Manager HTTPS và PL10** | `apps/manager/web/`, schema config Manager, `schemas/api/`, `web_ui/web.html`, fixture nội bộ `tests/pl10/`. | Từ bản cài production qua HTTPS thật đến Firefox, đọc 1 và 2 Ethernet trong namespace riêng. So với `ip -j link`, hạ peer để admin up/carrier down, restart đổi epoch, xóa/tạo lại cổng, optional thiếu, lỗi nguồn, quyền 401/403 và CA sai bị từ chối. Kiểm deadline, no-store, hai trần kích thước, Web đổi nguồn/rời trang, v1/v2 và JSONL. |
| **CP3 · Chốt native** | Báo cáo và manifest theo hai build tree. | Release của Runtime production chạy từ staging. Gom hồi quy Debug theo phạm vi, ASan/UBSan đồng bộ codec/Protobuf và TSan cho cache/revocation/shutdown. Kiểm graph, stage và symbol để loại lab key helper, fixture và credential. Đối chiếu SHA-256 link/route/rule ngoài namespace. Ghi riêng kết quả kiểm UID/group và các gate board. |

Tái dùng `p3-production-bootstrap-unit/process`, `build-variant-contract`,
`ipc-schema-contract`, `p3-linux-ports-process`, `pl10-capabilities-unit`
và `pl10-https-auth-process` làm hồi quy. Thêm nhóm production IPC/HTTPS,
chạy CTest discovery trước khi lọc. Firefox kiểm với CA lab có xác minh;
nguồn Runtime và Manager ở cùng clock domain của VM. Runtime/Manager chạy
UID thường, chỉ fixture tạo veth. Bài kiểm khởi động lại ghi thời gian
phục hồi theo backoff hiện có; mục tiêu carrier tới Web trong 3 giây
và phục hồi trong 8 giây khi pipeline sẵn sàng.

Cuối mỗi checkpoint, lưu log đã làm sạch, source/profile/binary checksum,
toolchain, kết quả và đầu ra được giữ. Sau khi process đóng, xác minh trước
khi dọn socket, namespace, CA/khóa tạm, Firefox profile, tệp chuyển và
staging bỏ dở trên VM/Windows. Giữ cache incremental còn cần. Dùng
[SESSION.md](../../SESSION.md) để ghi checkpoint và chỉ báo cáo trong
chat hiện tại.

Bản cài Runtime Release đã chạy đủ một Ethernet standard và hai Ethernet
low-memory qua IPC minor 3, HTTPS v3 và Firefox xác minh CA. Dữ liệu
carrier đổi tới browser sau 1,010 giây. Đã qua kiểm thu hồi phản hồi đã
chuẩn bị, ASan/UBSan và TSan. Kiểm mode directory/socket riêng và theo
group chạy cùng UID 1000. Mốc phân tách service UID được theo dõi riêng.
[Kết quả, SHA-256 và dọn checkpoint](../../build/evidence/p3-production-pl10-vmware-20261211-r1/report.md).

#### Đợt kiểm Runtime và Manager bằng hai UID trên Ubuntu VMware

CP0–CP3 đã đạt trên Ubuntu VMware ngày 11/12/2026. Đợt trước đã kiểm
IPC minor 3 → Manager HTTPS v3 → Firefox với hai mode socket, cùng
UID 1000. Đợt này đã kiểm kernel thực thi quyền giữa Runtime UID 23101
và Manager UID 23102, đồng thời xác nhận HTTPS v3 và Firefox đọc PL10.
Runtime Release production đã cài thử, Manager native và HTTPS loopback
được kiểm theo checksum. Board/HIL, ARM64 và Web qua LAN để sau.
[Kết quả CP0–CP3](../../build/evidence/p3-split-uid-vmware-20261211-r1/report.md).

##### Danh tính và layout thử

Dùng numeric UID/GID tạm trong fixture. Root launcher tạo cây riêng và
đặt quyền, sau đó hạ quyền trước khi exec service. Kiểm qua
`/proc/<pid>/status` rằng real/effective/saved/fs UID khớp UID được cấp,
hai UID khác nhau và đều khác 0. Kiểm GID/nhóm phụ, capability rỗng,
`NoNewPrivs=1` và cùng clock domain. Dùng UID Runtime làm server owner,
primary GID bằng nhóm IPC. Manager có UID/GID riêng và chỉ thêm nhóm IPC.
Chỉ launcher điều khiển veth trong network namespace thử.

| Tài nguyên | Quyền và owner dự kiến |
| --- | --- |
| Cây gốc fixture và binary thử | Do launcher sở hữu. Ancestor cho service traverse và binary chỉ đọc/chạy. Quyền ghi của từng service nằm trong subtree được cấp. |
| Endpoint và lock | Directory 0750 thuộc Runtime và nhóm IPC. `query.sock` 0660 cùng owner/group. `.query.lock` 0600 thuộc Runtime. Manager có quyền traverse/kết nối. Ghi, đổi tên hoặc xóa directory entry bị kernel từ chối. |
| Vault Runtime | Directory 0700, file 0600 thuộc Runtime. Giữ server private key và bản public key Manager dành cho allowlist. Hardware/IPC config được provision theo contract bootstrap hiện có. |
| Vault và đầu vào Manager | Directory 0700 thuộc Manager. File CURVE và TLS private key, cấu hình và dữ liệu tài khoản 0600. Cert/Web đã preload giữ mode theo `SecureInput`. Manager giữ private key của mình và bản Runtime public key để pin. |
| Firefox | Chạy bằng UID kiểm thử, dùng CA tạm và HTTPS loopback. Chỉ nhận trạng thái cổng đã lọc và cookie phiên. |

Tái dùng provisioner và kiểm quyền đã có nếu phù hợp với cây thử. Sao
chép public key vào vault của bên sử dụng theo yêu cầu owner của
`read_curve_key()`. Khóa sinh riêng theo lượt và provisioning chạy offline.
[Provisioning nhiều UID](gateway-provisioning-permissions.md) ·
[IPC host](../../platform/linux/src/ipc_host.cpp) ·
[Kiểm đầu vào Manager](../../apps/manager/web/secure_input.cpp).

##### Checkpoint VMware

| Mốc | Triển khai và kiểm thử | Điều kiện đạt |
| --- | --- | --- |
| **CP0 · Preflight** | Kiểm hash Runtime/Manager và source fixture, veth/netns, Firefox/CA và khả năng chạy hai UID. Lượt trước `sudo -n` không dùng được và thiếu helper map nhiều UID. Khi thực hiện, dùng launcher đặc quyền được cấp cho đúng cây thử, hoặc user namespace đã có ánh xạ nhiều UID/GID qua kiểm chứng. Giữ account database của VM. | Xác nhận chạy được hai process khác UID với quyền tối thiểu. Thiếu launcher/ánh xạ thì báo blocker của kiểm hai UID. |
| **CP1 · Quyền Unix và CURVE** | Thêm fixture nhiều UID trong `tests/pl10/`; tái dùng layout/permission probe tại `tests/integration/gateway_permissions.py` và provisioner hiện có. Thử Manager đọc IPC minor 3, UID thứ ba ngoài nhóm bị chặn bởi Unix, peer trong nhóm dùng key lạ hoặc pin sai bị CURVE/ZAP từ chối. Chạy probe bằng đúng UID về đọc chéo key, ghi/move/unlink socket/lock và lỗi owner/mode/symlink trong cây thử. | Ghi UID/GID thực, inode/mode và kết quả syscall. Chỉ Manager đúng nhóm và đúng khóa nhận snapshot. Hai vault vẫn cách ly, socket vẫn thuộc Runtime. |
| **CP2 · HTTPS và PL10** | Từ daemon đã cài đến Manager và Firefox. Kiểm 1 Ethernet standard và 2 Ethernet low-memory, 401/403, TLS có CA, admin up/carrier xuống theo `ip -j link`. Dừng hoặc kill Runtime trong ca riêng để kiểm mất dữ liệu và socket còn sót, rồi restart nhận epoch mới. Restart Manager để kiểm xác thực phiên Web. | Snapshot minor 3 và API v3 đúng nguồn. Mẫu giả hoặc quá hạn bị loại, UI không đọc lại dữ liệu epoch cũ. Đo carrier đến UI trong 3 giây, phục hồi trong 8 giây khi pipeline đã ổn định. |
| **CP3 · Chốt native** | Chạy fixture hai UID trên đúng cặp artifact đã pin. Hồi quy `p3-production-ports-https`, `p3-linux-ports-process`, `pl10-https-auth-process`, `gateway-provisioning-files` và `gateway-service-credentials` theo phần đổi. Kiểm lại hash artifact, hash interface/route/rule ngoài namespace và trạng thái khi teardown. | Có báo cáo hai lớp quyền Unix và CURVE, kết quả HTTPS/Firefox, manifest và biên nhận dọn. Bài bị skip vì quyền hoặc môi trường ghi đúng trạng thái. |

Đã thêm fixture native `p3_split_uid_test.py` và đăng ký test opt-in
trong `tests/pl10/CMakeLists.txt`. Runtime/Manager dùng binary đã pin
SHA-256. IPC minor 3, API v3, quyền Web, schema và dữ liệu persistent
giữ contract hiện hành.
[Cách chạy](runtime-core-variants.md#kiểm-thử-hai-uid-trên-vmware).

Sau mỗi checkpoint lưu log đã lọc, checksum, số đo và metadata quyền.
Sau khi dừng và thu hồi process, xác minh cây thử rồi dọn thư mục, socket,
namespace, CA/khóa, Firefox profile, archive chuyển và build tạm nếu có
trên VM/Windows. Giữ cache incremental còn dùng và báo cáo trong chat
hiện tại.

#### Tích hợp hai UID vào launcher production trên Ubuntu VMware

CP0–CP3 đã đạt ngày 11/12/2026. Mốc trước xác minh hai UID bằng fixture
gọi `setpriv`. Đợt này dùng bản cài production và supervisor thật để
khởi chạy, giám sát hai daemon và đưa dữ liệu lên Firefox. Phạm vi
native Ubuntu VMware x86_64, HTTPS loopback, một Ethernet standard và
hai Ethernet low-memory. Board/HIL, ARM64, systemd trên đích, HTTPS
qua LAN và thành phần OTA để đợt riêng.
[Bằng chứng launcher production](../../build/evidence/p3-launcher-vmware-20261211-r1/report.md)
· [Bằng chứng fixture trước đó](../../build/evidence/p3-split-uid-vmware-20261211-r1/report.md).

##### Thay đổi dự kiến

| Thành phần | Phạm vi triển khai |
| --- | --- |
| `packaging/service/sbk-edge-supervisor.py` | Thêm entrypoint opt-in `--run-production-ports` cho đúng Runtime production và Manager Web. Dùng lại lifecycle, khóa một supervisor, backoff, thu hồi process và hạ quyền trước exec. Kiểm config trước khi khởi chạy child. Giữ các entrypoint development và COW/RL09 hiện có. |
| `packaging/service/sbk-edge-provision.py` và manifest v1 hiện có | Tái dùng CLI cấp quyền offline cho root staging, vault, thư mục IPC và cấu hình. Thêm mẫu deployment `packaging/service/production-ports.example.json` với đường dẫn mẫu. Khóa, TLS cert và dữ liệu tài khoản được cấp riêng. |
| `CMakeLists.txt` | Thêm install component `ProductionService` khi cấu hình production có Manager Web. Stage cùng hai component `Runtime` và `ManagerWeb` với `BUILD_TESTING=OFF`. Kiểm allowlist của ba component và giữ probe, fixture, credentials ngoài payload. |
| `tests/integration/` và `tests/pl10/` | Thêm test focused cho validation/readiness của launcher. Nối lại probe quyền, CURVE và Firefox hiện có với runner gọi CLI supervisor đã cài, ghi nhận parent PID và UID/GID thực. Đăng ký CTest Linux opt-in ở leaf PL10 và test focused trong `tests/CMakeLists.txt`. |
| `packaging/README.md`, `docs/development/runtime-core-variants.md`, `SESSION.md` | Ghi cách stage/provision/chạy/teardown, UID/GID, contract readiness và evidence theo từng mốc. |

**Quyền.** Supervisor có quyền cần thiết để đọc deployment do root sở
hữu và được bảo vệ, rồi dùng numeric UID/GID từ deployment tường minh.
Yêu cầu đúng hai service, UID khác nhau và khác 0, Runtime có primary
GID nhóm IPC, Manager có primary GID riêng và nhóm phụ IPC. Cây gốc,
đường dẫn executable, thư mục status/lock được kiểm quyền và symlink
trước khi chạy child. Chỉ nhận hai executable và đối số startup đã
định, dùng môi trường tối thiểu và đóng FD ngoài stdio. Bật
`NoNewPrivs`, parent-death signal và xác nhận cả năm bộ capability
rỗng cho hai daemon, kể cả bounding set. Kiểm layout trước khi chạy,
sai quyền hoặc thiếu input thì dừng và ghi lý do. Supervisor root
giữ status và khóa lifecycle. Runtime sở hữu directory IPC 0750,
socket 0660 và lock 0600. Manager có quyền kết nối qua nhóm, CURVE/ZAP
vẫn kiểm khóa và pin. Vault của mỗi UID dùng directory 0700/file 0600.
Trên VMware dùng lại UID 23101/23102 và nhóm IPC 23110 của fixture nếu
đang trống. Installer đích sẽ chọn danh tính tại mốc board.

**Lifecycle.** Runtime báo `production_bootstrap_ready`; supervisor
chỉ nhận event này từ stdout của Runtime production đã cấu hình,
kiểm cờ bootstrap và danh tính epoch/generation. Manager Web phát
`starting`; ghi đây là tiến trình đã bắt đầu, đánh giá khả dụng Web
bằng kết nối HTTPS có xác minh CA. Để Web tiếp tục trả 503 và giữ
phiên trong lúc Runtime khởi động lại, chạy hai child độc lập với
restart budget hiện có. Sau khi Runtime có epoch mới, Web đọc hồ sơ
cổng trở lại. Restart riêng Manager làm mất phiên Web cũ. Kiểm dừng
cả supervisor sau khi xác nhận không còn child hoặc listener của lượt.

**Tương thích.** Giữ IPC minor 3, HTTPS v3, cấu hình Runtime/Manager,
quyền `hardware.read` và layout dữ liệu persistent. Cấu hình launcher
tách riêng, opt-in trên staging mới. Bản development tiếp tục dùng
`services.example.json`. Tái provision chỉ tạo đầu vào thiếu và xác
minh file đã có theo policy hiện hành. Store/vault có owner sai thì
dừng, không tự chuyển quyền hoặc tạo lại dữ liệu. Nếu cần quay lại
trên VMware, dừng supervisor và bỏ staging mới, giữ nguyên bộ
artifact đã pin của mốc trước. Migration store đã triển khai và
mapping UID/GID thật theo image sẽ có kế hoạch riêng.

##### Checkpoint kiểm thử trên VMware

| Mốc | Kiểm thử | Điều kiện đạt |
| --- | --- | --- |
| **CP0 · Baseline và kiểm nhanh** | Pin snapshot, SHA-256 và cấu hình build của P3. Kiểm lại kernel, namespace, GID/UID khả dụng, Firefox/CA và cây staging chỉ ghi trong lượt. Chạy kiểm trực tiếp với cấu hình hợp lệ và khai báo thiếu/trùng UID, GID sai. | Có candidate chạy incremental và log preflight. Cấu hình sai bị từ chối trước khi tạo child. |
| **CP1 · Launcher và quyền Unix/CURVE** | Chạy provisioner hai lần, thử deployment hoặc executable sai owner/mode/symlink, từ chối supervisor thứ hai. Qua CLI production, kiểm ancestry và credential qua `/proc`; chạy lại chín probe DAC, peer ngoài nhóm, peer trong nhóm sai khóa, Manager sai pin, cùng case drop quyền thất bại. | Supervisor thực sự là parent của hai daemon. Hai UID, nhóm, capability, mode và pin/allowlist đều đúng. Sai quyền dừng sớm và không để child đặc quyền tồn tại. |
| **CP2 · IPC → HTTPS → Firefox** | Cài các component Release vào prefix cách ly. Dùng 1 Ethernet standard và 2 Ethernet low-memory. Kiểm kết nối TLS có CA, 401/403, carrier down trong khi admin up, cổng còn lại giữ trạng thái. Dừng Runtime bình thường và kill đột ngột để kiểm restart tự động, xử lý socket sót và epoch mới. Trong một ca giữ binding required unavailable qua ngưỡng hết hạn để quan sát 503 và UI bỏ mẫu cũ, rồi phục hồi binding. Restart Manager phải làm hết hiệu lực phiên. | Firefox đọc đúng nguồn, carrier cập nhật trong 3 giây và API có epoch mới trong 8 giây kể từ khi Runtime mới sẵn sàng. Supervisor tự khởi chạy lại service. |
| **CP3 · Nghiệm thu native** | Chạy `build-variant-contract`, `gateway-provisioning-files`, `gateway-service-credentials`, `supervisor-startup-maintenance`, `supervisor-process-evidence`, `p3-production-ports-split-uid`, `p3-production-ports-https`, `p3-linux-ports-process`, `pl10-https-auth-process` và test launcher mới. Đối chiếu checksum staging, danh sách file cài, trạng thái mạng ngoài namespace và teardown. | Đạt các ca theo phạm vi và CLI đã cài. Biên bản ghi riêng test pass/skip, kết quả dùng lại theo hash, mọi build variant đã thực chạy và phần chờ board. |

Chạy Debug theo nhóm bị ảnh hưởng và một lượt Release staging. Dùng
lại ASan/UBSan và TSan của binary có cùng input và flags. Nếu phải
đổi parser hoặc vòng đời C++, chạy sanitizer nhóm liên quan trên
development build riêng theo checkpoint.

Chạy cấp quyền và veth trong namespace riêng của guest. Sau mỗi mốc,
lưu scope, kết quả, hash và log đã lọc vào `SESSION.md` và thư mục
evidence. Dừng và xác minh không còn process thử rồi dọn socket,
namespace, CA/key, Firefox profile, tệp chuyển trên Windows và VM,
cùng build tạm hết tham chiếu. Giữ cache incremental và artifact
cần cho mốc sau. Chỉ báo cáo trong chat này.

### P4 — Cross-build, packaging và release CI

- Mục tiêu: tạo app payload đúng target, có provenance và loại thành phần lab/source/secret bằng gate tự động.
- Phạm vi: cmake/toolchains/, target presets, dependencies.lock.json/Dependencies.cmake nếu thêm dependency được chốt; packaging/buildroot/, packaging/systemd/ hoặc init phù hợp; tools/release/ và workflow release mới khi cần; package integration tests, docs/development và docs/releases.
- Cách làm: toolchain/sysroot pin theo descriptor; dependency search không lẫn host; stage mới theo allowlist; debug split, ELF/runtime audit, SBOM/manifest/checksum và signing trong release boundary. Hoàn thiện Runtime install component và recipe rootfs, không cài SDK lên board.
- Tương thích: package version/ABI/runtime constraints rõ; active config/state/credential được bảo toàn; nếu app cần migration thì release phải kiểm rollback trước.
- Kiểm thử/hoàn thành: CI development regression và production artifact build riêng; không mock target/link/code/config trong payload, reject lab mode/profile trên executable production; target ABI/runtime smoke; license/SBOM đầy đủ trong scope; checksum của payload cuối. Không công bố toàn gateway production khi protocol/network/update còn thiếu.

#### Launcher production ARM64 và PL10 trên QEMU trong VMware

Kế hoạch chờ duyệt. Mục tiêu là tạo gói ARM64 từ ba component
`Runtime`, `ManagerWeb` và `ProductionService`, rồi chạy đúng byte
trong gói dưới supervisor production trên một guest ARM64. Đợt native
đã xác minh UID Runtime 23101, UID Manager 23102 và nhóm IPC 23110.
Đợt Horus trước đã chạy hai ELF ARM64 bằng QEMU user-mode. Đợt này dùng
`qemu-system-aarch64` để kiểm riêng kernel guest, quyền tệp Unix,
process lifecycle và luồng Runtime → IPC CURVE minor 3 → Manager
HTTPS v3 → PL10. Board thật, HIL và tích hợp boot/service trên firmware
đích để đợt sau.
[Launcher native](../../build/evidence/p3-launcher-vmware-20261211-r1/report.md)
· [Gói PL10 ARM64 trước](horus-r1-app-vmware.md#kết-quả-pl10-arm64-trên-ubuntu-vmware).

##### Môi trường và gói cài

- **Toolchain.** Dùng Horus R1 SDK GCC 12.4.0 và sysroot khớp userspace
  `horus-r1-headless-05`. Pin hash SDK, rootfs, protoc host theo
  `SBK_EDGE_HOST_PROTOC_SHA256`, dependency lock và QEMU. Thêm preset
  production ARM64 opt-in qua wrapper `cmake/toolchains/horus-r1.cmake`.
  Gate chỉ cho cross Linux AArch64 với đúng toolchain/ABI đã xác minh,
  `BUILD_TESTING=OFF`, Manager Web chỉ đọc và cả hai sanitizer OFF.
  Giữ gate từ chối kiến trúc, sysroot và thành phần lab/OTA ngoài phạm vi.
- **Guest QEMU.** Tái dùng kernel ARM64 `virt` và modules virtio/ext4
  của runner QEMU đã có, cùng bản sao userspace R1. Boot bằng TCG
  Cortex-A53, 2 vCPU, RAM 256 MiB, hai NIC virtio trong namespace riêng.
  Profile standard quan sát một NIC. Profile low-memory quan sát cả
  hai NIC. Rootfs gốc chỉ đọc. Đầu vào, thẻ mạng, init và writable state
  của guest nằm trong bản sao hoặc overlay riêng. Rootfs R1 hiện bật
  OpenSSH và thiếu Python 3. Tạo lớp Python 3 ARM64 cùng SDK và Buildroot
  đã pin cho ảnh thử. Xác minh các module launcher/provisioner cần,
  gồm `ctypes` và `fcntl`, cùng `ssl` cho probe HTTPS. Đối chiếu ELF
  và dependency closure của lớp này với loader/glibc R1.
  [Runner ARM64 hiện có](../../tools/qemu/README.md#wanlan-trên-qemu-arm64-256-mib).
- **Bộ cài.** Cài Runtime, Manager Web, supervisor, provisioner và mẫu
  deployment vào một prefix. Đi kèm HTML PL10, mẫu đầu vào công khai,
  hướng dẫn cài, license/notice và manifest SHA-256 theo từng file.
  Manifest ghi ABI, interpreter, `DT_NEEDED`, nguồn và dependency
  runtime của guest, gồm Python 3. Kiểm mode/owner khi giải nén, symlink
  và thư viện từ đúng sysroot. Khóa CURVE, TLS key, tài khoản Web, CA
  lab, SSH key, probe IPC và fixture được provision ở lớp thử riêng.
- **Web và danh tính.** Dùng lại UID/GID của fixture x86_64 nếu còn
  trống trong guest, thay qua deployment nếu trùng. Verify PPID,
  real/effective/saved/fs UID/GID, nhóm phụ, năm bộ capability rỗng và
  `NoNewPrivs=1` từ procfs ARM64. Manager giữ HTTPS loopback. Firefox
  trên Ubuntu VMware dùng SSH local forwarding qua NIC LAN thử, bind
  đầu host vào loopback, kiểm host key và CA tạm đã pin. Giữ TLS tới
  Manager và đúng origin/cổng. Chạy thử âm rằng listener không bind
  WAN hay LAN. Đo carrier của NIC còn lại qua QMP trong khi tunnel hoạt động.

##### File và tương thích

- **Build/package.** `CMakeLists.txt`, `CMakePresets.json`,
  `cmake/toolchains/horus-r1.cmake` và
  `tests/unit/runtime/build_variant_test.py` cho preset và gate mới.
  Tái dùng install component và mẫu trong `packaging/service/`.
  Thêm script staging/manifest trong `tools/qemu/` nếu runner hiện có
  thiếu bước đóng gói chung. Lớp Python thuộc image thử của runner.
- **QEMU/PL10.** Thêm runner chuyên biệt trong `tools/qemu/` và
  guest init/fixture trong `tests/qemu/`. Dùng lại probe DAC/CURVE,
  HTTPS và Firefox từ `tests/pl10/p3_production_launcher_process.py`
  và `tests/pl10/p3_split_uid_test.py`. QMP, serial và SSH phục vụ
  fixture và lưu evidence.
- **Tương thích.** IPC minor 3, HTTPS v3, manifest provisioning v1,
  quyền `hardware.read` và định dạng config/store hiện hành tiếp tục
  áp dụng. Có thể chạy các hồi quy minor 4/API v4 từ gói Horus phù hợp
  nếu phần C++ chung đổi. Numeric UID của guest là dữ liệu thử. Cài
  vào staging mới, giữ rootfs/artifact nguồn và bỏ overlay để quay lại.
  Chuyển owner của store đã triển khai hoặc thay runtime trên board
  là một đợt riêng. Cập nhật `packaging/README.md`,
  `tools/qemu/README.md`, tài liệu Runtime và `SESSION.md`.

##### CP0–CP3 trên Ubuntu VMware

| Mốc | Việc kiểm và đầu ra |
| --- | --- |
| **CP0 · Khóa đầu vào và preflight guest** | Pin nguồn, SDK/sysroot, protoc/hash, kernel/module virtio, rootfs R1 và QEMU. Kiểm đường chuẩn bị Python cùng ABI, procfs, libffi/OpenSSL, hỗ trợ cổng serial/QMP và không gian staging. Smoke boot guest với Python nhập được các module cần thiết và thử tạo/chạy hai UID. Nếu thiếu một đầu vào cùng ABI, báo rõ tại CP0 và giữ nguyên bộ SDK/rootfs nguồn để bổ sung đúng nguồn. |
| **CP1 · Cross-build, bộ cài và quyền** | Build Release từ preset mới, kiểm AArch64/loader/thư viện và allowlist, cài ba component vào prefix trống và đối chiếu SHA-256 với archive. Trong guest chạy provisioner hai lần và launcher đã cài. Đọc `/proc` xác minh parent PID, UID/GID, capability và `NoNewPrivs`. Chạy lại chín probe Unix, peer ngoài nhóm, peer trong nhóm sai khóa, sai pin, cấu hình sai UID/mode và supervisor thứ hai. |
| **CP2 · Boot QEMU và PL10** | Boot hai lượt 256 MiB từ cùng gói, một cấu hình standard và một low-memory. Kiểm CA thật của lượt thử, 401/403 và Firefox. Dùng QMP bẻ carrier và đối chiếu `ip -j link`, quan sát admin up/cổng thứ hai. Giữ binding required vắng đủ lâu để thấy 503 và UI bỏ mẫu cũ. Kiểm SIGTERM và SIGKILL Runtime, socket cũ, supervisor tự restart với epoch mới, rồi restart Manager để vô hiệu hóa phiên cũ. Đo carrier đến UI và thời gian từ bootstrap đến API, đối chiếu ngưỡng 3/8 giây của P3 và ghi riêng số đo TCG. Ghi RAM khả dụng, PSS, OOM/swap và dừng guest sạch. |
| **CP3 · Chốt gói và hồi quy** | Tái giải nén archive đã hash, kiểm lại manifest, chạy hồi quy build-variant, IPC/PL10 và provisioning/credentials bị ảnh hưởng. Đối chiếu binary đã chạy trong guest với archive. Lưu log boot, chứng cứ DAC/CURVE, HTTPS/Firefox, hash mạng ngoài namespace và tình trạng teardown. Dùng lại kết quả native nếu inputs liên quan khớp. Ghi rõ bài skip, sai lệch timing và các gate còn mở. |

Sau mỗi mốc, lưu log đã lọc và hash trước khi dừng QEMU/SSH, thu hồi
PID, socket QMP, TAP/namespace, profile Firefox và CA/khóa thử.
Xác minh đường dẫn rồi xóa overlay, image/scratch hết tham chiếu, tệp
chuyển Windows/VM và build dùng một lần. Giữ SDK/sysroot nguồn, cache
còn cần, archive đã kiểm và evidence. Chỉ báo cáo trong chat này.

### P5 — Nghiệm thu board và đường phát hành/OTA

- Mục tiêu: xác nhận sản phẩm chạy thực tế trên target cùng quyền, recovery và update policy đã chốt.
- Phạm vi: tests/qemu/, tests/hil/, packaging/network/ipsec/ota/ và profile/layout target, agent/service tương ứng trong các kế hoạch tính năng riêng; docs/operations và release evidence. Flash/provision/OTA thật chỉ khi được ủy quyền cho target cụ thể.
- Kiểm thử: boot/restart/power loss, missing device, sai mapping, load/storage/quota, quyền UID, WAN/LAN và fail-closed IPsec, protocol/control nếu release có, signed OTA sai compatibility/signer, trial/health/rollback và recovery. Secure Boot/encryption cần hardware/boot-chain gate riêng theo threat model.
- Hoàn thành khi: mọi capability và security claim của release có evidence đúng target; gate chưa đạt được ghi và chặn phát hành tính năng tương ứng, không thay bằng mock pass.

## 9 Thứ tự đề xuất và điều kiện phát hành

P1–P2 đã hoàn thành native và đóng G0.2 bước 6 trong phạm vi lab. Bước tiếp theo của roadmap chung là G0.3 IPC; trong luồng production, P3 cần chốt adapter/target capability trước khi triển khai. G0.3 IPC/Config/API/protocol tiếp tục roadmap từ cùng core; P3/P4 được tích hợp theo khả năng có SDK/target và phần mềm cần dùng, không bắt toàn bộ dự án chờ BSP. P5 là gate sản phẩm trước khi triển khai thực tế có claim tương ứng.

Một gói được gọi là production release khi đồng thời có: input truy vết được; variant/target hợp lệ; real backend cho mọi capability công bố; test/package/permission gates đạt; runtime dependencies và license đầy đủ; cơ chế install/rollback phù hợp; profile/config/identity không bị mất. Nếu công bố toàn bộ gateway, northbound Modbus/IEC104, IPsec và OTA trong yêu cầu bản đầu tiên cũng phải được nghiệm thu, không chỉ runtime engine.

Bản kế hoạch ban đầu chỉ sửa tài liệu; sau khi được duyệt, P1 đã đổi core/facade/CMake/test và đồng bộ technical docs/evidence. Các lệnh cross-build production minh họa chưa chạy; không deploy/flash/OTA. P3–P5 tiếp tục theo từ duyệt của người dùng tại [AGENTS.md](../../AGENTS.md).
