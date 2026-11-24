# Kế hoạch tách lab/mock và build production

Ngày lập/cập nhật: 23/11/2026. Trạng thái: **P1–P2 đã được duyệt và hoàn thành native; P3–P5 chờ duyệt/triển khai**.

Tài liệu này thiết kế cách giữ lab/mock lâu dài trong repository, dùng chung runtime core với sản phẩm và tạo artifact production chỉ chứa thành phần được phép. RuntimeCore/facade/variant của P1 và CLI/duration/signals P2 đã có, xem [technical docs](runtime-core-variants.md) và [nghiệm thu](../releases/p1-runtime-core-native.md). Production bootstrap, backend thật, cross-build/package/release còn là thiết kế dự kiến.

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

P1 đã triển khai một nguồn chọn variant: CMake cache enum **SBK_EDGE_BUILD_VARIANT=development|production**. Mặc định development và các preset native truyền development tường minh; job release tương lai bắt buộc truyền production và kiểm cache đã resolve. Giá trị khác lỗi configure. BUILD_TESTING điều khiển test target độc lập và không có quyền bật mock trong production. Production yêu cầu BUILD_TESTING=OFF và sanitizer OFF, sau đó hiện dừng với SBK_EDGE_PRODUCTION_UNAVAILABLE; suite dùng mock chạy ở build directory development riêng.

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

- Mục tiêu: chuyển contract từ lab-only sang backend thật mà vẫn giữ toàn bộ invariant; hoàn thành production runtime tối thiểu theo capability được công bố.
- Phạm vi: resource_resolution.hpp/hardware_registry.cpp và test contract; platform/linux/ resolver/owner/probe/transport; production_runtime.hpp/.cpp, main/CMake; board_profiles/<target>/, schema chỉ khi contract mới bắt buộc; tests/integration và tests/hil, docs.
- Cách làm: đặc tả real identity/provenance/adapter allowlist; verify selector với tài nguyên được acquire; hỗ trợ Linux serial và Ethernet observation trước, rồi peripheral theo profile. Serial operating/site config và direction-control RS485 phải được chốt; backend chưa có không được khai báo required có thể dùng. Không sửa route/firewall trong resolver.
- Tương thích: giữ lab fixtures và logical IDs; nếu đổi schema phải version/migration rõ, không nới silent default. Hardware khác count dùng config; khác driver dùng adapter có contract. Thay C++ binding contract yêu cầu rebuild consumer, chưa cam kết ABI cũ.
- Kiểm thử: negative fake/mixed binding, duplicate physical resource, permission/identity race và cleanup; PTY/virtual NIC trong môi trường thử cách ly chỉ chứng minh OS boundary; direction/timing/half-duplex, Ethernet và resource thật cần board/HIL. Không gọi probe thành công là thiết bị đã trả lời Modbus hoặc áp dụng control.
- Hoàn thành khi: variant production chạy được capability thật đã khai báo, từ chối profile/mock sai, status/readiness trung thực và dependency graph không có mock/lab. Trước khi sửa code P3 cần chốt adapter contract và target capability cụ thể; chưa có board không cản P1/P2.

Các risk/debt cụ thể cần đóng ở P3, đã đối chiếu trong [nhận xét A–E](g0.2-review-a-e.md):

- Epoch early boot: LinuxRuntimeEpochProvider hiện dùng GRND_NONBLOCK, EAGAIN fail-fast theo policy lab. CRNG chưa sẵn sàng có thể làm gateway production thất bại lúc boot. Thiết kế production cần retry riêng EAGAIN bằng backoff có deadline/cancellation và policy supervision/boot-health phù hợp; giữ bounded EINTR/partial-read handling, không fallback timestamp/PID hoặc bỏ xác minh identity. Đây là yêu cầu thiết kế, chưa có retry implementation hoặc cold-boot/HIL evidence. Xem [getrandom(2)](https://man7.org/linux/man-pages/man2/getrandom.2.html).
- Domain lab coupling: hardware_registry.cpp đang kiểm mock_ethernet/mock_rs485, prefix mock physical ID và SimulationProvenance. Production phải chuyển phần xác thực cụ thể sang adapter/binding contract được tin cậy, để generic domain giữ invariants về key/version/required/conflict/lifetime. Gate kiểm cả literal/source dependency và negative fake/mixed binding; không chỉ bỏ các guard hiện có rồi nhận binding tùy ý.
- OS file input target: R1 hiện chọn Linux file_input.cpp trong platform chung để config không link concrete resource backend. Nếu cần tách OS/host khác, tạo leaf target file-input theo public contract và chọn implementation, thay vì đưa dependency config qua toàn bộ platform_linux chứa resource/process/epoch adapters. Root build vẫn Linux-only; ghi chú này không triển khai hoặc công bố Windows support.

### P4 — Cross-build, packaging và release CI

- Mục tiêu: tạo app payload đúng target, có provenance và loại thành phần lab/source/secret bằng gate tự động.
- Phạm vi: cmake/toolchains/, target presets, dependencies.lock.json/Dependencies.cmake nếu thêm dependency được chốt; packaging/buildroot/, packaging/systemd/ hoặc init phù hợp; tools/release/ và workflow release mới khi cần; package integration tests, docs/development và docs/releases.
- Cách làm: toolchain/sysroot pin theo descriptor; dependency search không lẫn host; stage mới theo allowlist; debug split, ELF/runtime audit, SBOM/manifest/checksum và signing trong release boundary. Hoàn thiện Runtime install component và recipe rootfs, không cài SDK lên board.
- Tương thích: package version/ABI/runtime constraints rõ; active config/state/credential được bảo toàn; nếu app cần migration thì release phải kiểm rollback trước.
- Kiểm thử/hoàn thành: CI development regression và production artifact build riêng; không mock target/link/code/config trong payload, reject lab mode/profile trên executable production; target ABI/runtime smoke; license/SBOM đầy đủ trong scope; checksum của payload cuối. Không công bố toàn gateway production khi protocol/network/update còn thiếu.

### P5 — Nghiệm thu board và đường phát hành/OTA

- Mục tiêu: xác nhận sản phẩm chạy thực tế trên target cùng quyền, recovery và update policy đã chốt.
- Phạm vi: tests/qemu/, tests/hil/, packaging/network/ipsec/ota/ và profile/layout target, agent/service tương ứng trong các kế hoạch tính năng riêng; docs/operations và release evidence. Flash/provision/OTA thật chỉ khi được ủy quyền cho target cụ thể.
- Kiểm thử: boot/restart/power loss, missing device, sai mapping, load/storage/quota, quyền UID, WAN/LAN và fail-closed IPsec, protocol/control nếu release có, signed OTA sai compatibility/signer, trial/health/rollback và recovery. Secure Boot/encryption cần hardware/boot-chain gate riêng theo threat model.
- Hoàn thành khi: mọi capability và security claim của release có evidence đúng target; gate chưa đạt được ghi và chặn phát hành tính năng tương ứng, không thay bằng mock pass.

## 9 Thứ tự đề xuất và điều kiện phát hành

P1–P2 đã hoàn thành native và đóng G0.2 bước 6 trong phạm vi lab. Bước tiếp theo của roadmap chung là G0.3 IPC; trong luồng production, P3 cần chốt adapter/target capability trước khi triển khai. G0.3 IPC/Config/API/protocol tiếp tục roadmap từ cùng core; P3/P4 được tích hợp theo khả năng có SDK/target và phần mềm cần dùng, không bắt toàn bộ dự án chờ BSP. P5 là gate sản phẩm trước khi triển khai thực tế có claim tương ứng.

Một gói được gọi là production release khi đồng thời có: input truy vết được; variant/target hợp lệ; real backend cho mọi capability công bố; test/package/permission gates đạt; runtime dependencies và license đầy đủ; cơ chế install/rollback phù hợp; profile/config/identity không bị mất. Nếu công bố toàn bộ gateway, northbound Modbus/IEC104, IPsec và OTA trong yêu cầu bản đầu tiên cũng phải được nghiệm thu, không chỉ runtime engine.

Bản kế hoạch ban đầu chỉ sửa tài liệu; sau khi được duyệt, P1 đã đổi core/facade/CMake/test và đồng bộ technical docs/evidence. Các lệnh cross-build production minh họa chưa chạy; không deploy/flash/OTA. P3–P5 tiếp tục theo từ duyệt của người dùng tại [AGENTS.md](../../AGENTS.md).
