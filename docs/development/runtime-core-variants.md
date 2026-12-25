# RuntimeCore và build variant

Ngày cập nhật: 23/11/2026. Phạm vi: P1 đã được duyệt trong [kế hoạch production](production-build-plan.md). Tài liệu mô tả phần mã nguồn P1; kết quả kiểm chứng được ghi riêng trong [nghiệm thu native](../releases/p1-runtime-core-native.md).

## 1 Component đã tách

| Component | Trách nhiệm và dependency |
| --- | --- |
| [RuntimeCore](../../apps/runtime/include/sbk_edge/runtime/runtime_core.hpp), [implementation](../../apps/runtime/runtime_core.cpp) | Loader/profile, start một lần, registry, owners/workers, first-progress gate, snapshot/status, heartbeat, probe queue và cleanup |
| RuntimeBackend | Interface prepare(profile, operation) do composition root tin cậy cung cấp; trả resolution report, ResourceFactory và ResourceProbe hoặc RuntimeFailure |
| [LabRuntime](../../apps/runtime/include/sbk_edge/runtime/lab_runtime.hpp), [facade](../../apps/runtime/lab_runtime.cpp) | Chọn catalog lab, MockResourceResolver/Factory/Probe, Linux epoch provider và chuyển tiếp API tới core |
| [Platform worker](../../platform/include/sbk_edge/platform/resource_worker.hpp) | Thread/queue/probe engine dùng interface owner/probe, không mở field I/O |

Target sbk::edge::runtime_core là STATIC, chỉ link config/platform và build options; config/platform tiếp tục link domain và dependency cần thiết của chúng. Core không include/link platform_mock, platform_linux hoặc lab_runtime. Linux epoch mặc định được chọn ở facade lab; core không tự chọn epoch provider hoặc backend khác khi thiếu dependency.

S4 thêm RuntimeCore::lifecycle() const và LabRuntime::lifecycle() const, trả RuntimeLifecycle dưới state mutex, không tạo worker diagnostics hoặc đọc view. API thêm mới, giữ diagnostics() cũ và layout Pimpl/public schema. Vòng CLI có thể dùng getter nhẹ; consumer cần topology/status cùng revision vẫn pin view() như trước. collect dùng lower_bound theo sorted ResourceKey, giữ identity check và hỗ trợ collection reorder/optional missing. Xem [kế hoạch review lần hai](g0.2-second-review.md).

Lifecycle getter/diagnostics mô tả instance, có thể Stopped sau stop-before-start hoặc cancellation trước commit mà chưa từng có view. Bảng lifecycle_transition_allowed được store dùng cho chuyển tiếp giữa published snapshots; lần publish đầu không tạo lịch sử Created/Starting cho subscriber. Khi thêm IPC, giữ rõ instance phase và envelope lifecycle/revision, không suy view tồn tại từ enum của diagnostics. Xem [đối chiếu A3](g0.2-review-a-e.md).

Sau review R1–R4, target platform chung chọn Linux file-input adapter qua public contract chung; điều này độc lập concrete resource backend platform_linux/mock. Config private-link platform để pin/read regular file an toàn. Core xử lý loader internal hash error thành internal_error/exit 5. Monitor/first-progress iterate worker collection đã frozen; diagnostics khi startup còn dùng copy/lock. Xem [technical review fixes](file-input-and-review-fixes.md) và [nghiệm thu 227/227 native](../releases/g0.2-review-native.md).

```mermaid
flowchart TD
    P[Profile đã validate] --> C[RuntimeCore]
    B[RuntimeBackend được inject] --> C
    L[LabRuntime composition] --> B
    M[Mock resolver factory probe] --> L
    E[Linux epoch provider] --> L
    W[Platform worker contracts] --> C
    C --> V[Registry và status immutable]
```

P2 có validation và runtime lab trong executable development. P3 thêm
daemon Ethernet chỉ đọc với composition và binding Linux riêng, dùng
cùng vòng đời core. [CLI lab](runtime-lab-cli.md) · [Production bootstrap](#5-production-bootstrap-ethernet).

## 2 Contract khởi tạo và lỗi

RuntimeCore nhận RuntimePolicy cùng RuntimeCoreDependencies. backend và epochs bắt buộc; workers có thể bỏ trống để dùng ThreadResourceWorkerFactory chung. Backend prepare được gọi sau load/validate, ngoài state lock, với cùng monotonic startup deadline và stop token; không acquire owner trong bước này. Core sở hữu bước acquire sau khi report/registry/budget được chấp nhận.

RuntimePreparation chứa report và shared ownership của factory/probe dùng cho startup/worker. failure làm startup dừng qua cleanup; exception từ prepare được core chuyển thành internal_error, không xuất nội dung exception. Report bị từ chối vẫn có projection lỗi bounded như trước; không publish partial view. Report hợp lệ nhưng thiếu factory/probe, hoặc thiếu backend/epoch provider, trả invalid_dependencies và không chọn fallback.

Core giữ dependency sống trong lifetime instance. Worker giữ owner/probe trong lifetime thực thi; view chỉ giữ metadata, không giữ lease/thread. Cleanup, deadline, cancellation, primary failure/cleanup failure và publication semantics giữ theo [runtime lifecycle lab](runtime-lab-engine.md).

P1 phân biệt worker cancellation ở first-progress với initialization failure. T3 bổ sung quy tắc: chỉ cancellation thuần mới có thể trở thành cancelled/Stopped sau cleanup. Explicit lỗi required ở acquire, worker creation/start hoặc first-progress giữ nguyên nguyên nhân dù stop đến sau; epoch entropy failure và fatal resolution cũng không bị cancellation che. Trước khi kết luận startup cancelled, core cleanup rồi kiểm reason của required workers để giữ lỗi vừa trả về lúc join. Optional fault giữ reason nhưng không tự đổi clean cancellation thành fatal. Deadline của shared startup budget trả startup_timeout; resource deadline riêng vẫn là initialization failure. Không publish một phần registry khi startup chưa đạt.

T2 chọn primary resolution failure từ batch_error hoặc fatal entry trong report đầy đủ; không dùng diagnostics.front hoặc projection đã truncate. Batch deadline được phân loại startup_timeout; required unresolved, conflict và contract violation chỉ đúng ResourceKey/reason tương ứng. Optional-only unsupported vẫn Degraded. Registry builder tiếp tục kiểm toàn report trước ownership, không coi helper chọn lỗi là validation thay thế.

LabRuntime giữ constructor, LabRuntimeDependencies, start/start_profile, stop/request_stop, view/diagnostics và request_probe. LabRuntimePolicy là alias của RuntimePolicy có cùng fields/defaults; RuntimeError/Failure/Diagnostics chuyển sang core header nhưng vẫn thuộc namespace sbk::edge::runtime và được include qua lab header. invalid_dependencies được thêm cuối enum, không đổi giá trị các error cũ. Consumer C++ cần rebuild; chưa công bố ABI binary ổn định cho thư viện tiền production.

LabBackend vẫn yêu cầu environment lab, không resolve profile production. Không nới schema/fixture, logical ID hoặc registry policy trong P1. Diagnostics tiếp tục simulated=true, resources_verified=false, ready_for_control=false. Config không được chọn arbitrary plugin, function pointer hoặc shell command để tạo backend.

## 3 Build variant hiện có

SBK_EDGE_BUILD_VARIANT là CMake cache string enum, mặc định development; ba preset native hiện có truyền development tường minh. Giá trị khác development/production bị reject với SBK_EDGE_INVALID_VARIANT.

| Variant | Hành vi hiện tại |
| --- | --- |
| development | Build core, lab facade, mock, Linux epoch và executable validation/lab qua compile guard; P2 có signal/output adapters, core không đổi dependency; BUILD_TESTING quyết định thêm test targets |
| production | Native Linux x86_64, BUILD_TESTING và hai sanitizer đều OFF. Cài Runtime Ethernet qua component Runtime. Khi bật Manager Web, có thêm hai component ManagerWeb và ProductionService để chạy luồng đọc PL10. |

Gate từ chối tùy chọn test/sanitizer, target ngoài x86_64 native và các
tùy chọn tích hợp lab/OTA trước khi tải dependency. CMake chỉ tạo mock,
lab và validation-only targets trong variant development.

Tắt `BUILD_TESTING` trong development vẫn tạo lab/mock targets. Preset
`linux-production-check` chọn variant production và Release tường minh.

Chạy trong Linux từ root repository:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
```

Lặp với linux-release/linux-asan cho regression. Build và kiểm bản cài
native trong staging riêng bằng preset production.

```sh
cmake --preset linux-production-check
cmake --build build/linux-production-check --target sbk-edge-runtime-production
cmake --install build/linux-production-check --component Runtime --prefix "$PWD/build/p3-runtime-stage"
```

Lỗi configure không xóa binary cũ trong một build directory từng sử dụng. Luôn dùng directory/preset riêng theo variant/target và chỉ ship artifact của một pipeline thành công có manifest; không lấy file còn sót sau configure thất bại.

## 4 Kiểm chứng boundary

[runtime_core_test.cpp](../../tests/unit/runtime/runtime_core_test.cpp) được build thành executable riêng, link core và GoogleTest cùng dependency bắc cầu config/platform, không link lab/mock/Linux backend. Test dùng backend/owner/probe/epoch double với identity mô phỏng để kiểm worker thực, dependency lifetime, immutable view, cleanup, missing dependency, backend failure/exception, cancellation và report gate.

[build_variant_test.py](../../tests/unit/runtime/build_variant_test.py)
kiểm cấu hình sai variant, test/sanitizer bật, cross production và yêu cầu
thành phần lab đều bị chặn trước fetch/generate. Harness kiểm graph CMake
của platform/runtime. Bài process P3 kiểm riêng binary Release đã cài.

Regression LabRuntime hiện có tiếp tục kiểm API facade, startup/heartbeat/fault/deadline và cleanup. Link command của executable core test cùng source/object dependency được lưu khi nghiệm thu; tìm symbol/name chỉ là kiểm bổ sung, không thay kiểm link graph. Kết quả native không thay hosted CI, QEMU, board/HIL hoặc gate packaging/security/OTA.

P2 được duyệt bổ sung sửa race monitor khi stop tới trong worker observation: bỏ qua riêng Stopped/cancelled hợp lệ khi đã shutdown, giữ genuine required fault ở monitor/stopping/terminal. Hai regression đồng bộ đã tái hiện clean-stop Failed trước sửa và phân biệt fault thật sau sửa. API/schema/dependency giữ nguyên; core test hiện có 13 case. Xem [nghiệm thu P2](../releases/p2-runtime-cli-native.md).

## 5 Production bootstrap Ethernet

`sbk-edge-runtime-production --hardware-config /đường/dẫn/hardware.json`
chạy ở foreground bằng UID thường. Dùng hardware schema v1 và profile
`production` có ít nhất một Ethernet required. Entrypoint ghim file cấu
hình, dùng `openat2` từ chối symlink, kiểm owner và quyền ghi, rồi validate
và hash một bản nội dung có giới hạn. Thay file cấu hình trong lúc chạy
làm mất readiness và kết thúc process với lỗi. Timeout mặc định của
RuntimeCore là 2 giây cho startup và 2 giây cho shutdown. Epoch production
retry `EAGAIN` trong startup deadline, với backoff từ 10 đến 100 ms.

Backend tách resolve khỏi acquire. Subscription nhận link events từ bước
resolve được giữ qua bước acquire. Mỗi owner mở Netlink query riêng,
kiểm lại namespace, ifindex, MAC và selector. Probe chỉ dùng
`RTM_GETLINK`; admin up và carrier là hai quan sát riêng. Link mất rồi
được tạo lại dù giữ nguyên tên/ifindex/MAC vẫn mất binding.
Metadata hết hạn hoặc lỗi mất dấu xác minh và không cấp readiness. Required đã lỗi
chặn startup hoặc làm daemon dừng khi đang chạy. Optional giữ ID/reason
và có thể làm lifecycle degraded. Driver serial, `of_path` và
peripheral ngoài phạm vi có dấu hiệu unsupported.

Entrypoint xuất sự kiện JSON `production_bootstrap_ready`,
`production_bootstrap_status` và `production_bootstrap_stopped` với
readiness, epoch, revision và trạng thái theo ID logic. Startup lỗi có
reason/exit khác 0. SIGINT/SIGTERM hủy và join qua bridge sẵn có. Bootstrap
ready yêu cầu first probe của cổng required. `ready_for_control=false`
trong các sự kiện. Supervisor/OTA tiếp tục dùng contract readiness hiện
hành. PL10 đọc snapshot production qua endpoint IPC riêng mô tả bên dưới.

Trên VMware, fixture tạo veth trong namespace riêng rồi bỏ mọi Linux
capability khi launch daemon. Kiểm native có 1 và 2 Ethernet, đổi carrier,
thay binding, quyền config, restart epoch và lỗi startup. Test project
[tests/p3_bootstrap](../../tests/p3_bootstrap/CMakeLists.txt) chạy trên
development build để kiểm cả Debug và sanitizer. Release process test
cũng chạy bằng binary đã cài vào staging. Chứng cứ native và phạm vi
board theo [kế hoạch P3](production-build-plan.md#đợt-production-bootstrap-trên-ubuntu-vmware).

## 6 IPC trạng thái cổng production

Chạy daemon với `--hardware-config /path/hardware.json --ipc-config /path/runtime-ipc.json`
để mở endpoint chỉ đọc. Bỏ option IPC giữ cách khởi động cũ. Tệp IPC
startup có schema version 1, endpoint directory, file khóa bí mật của
server, file khóa công khai của Manager và resource profile. Đặt đường
dẫn tuyệt đối vào file do owner chuẩn bị. Mỗi service giữ bản key riêng
cần cho vai trò của mình. [Schema IPC startup](../../schemas/runtime-production-ipc-v1.schema.json).

Transport dùng CURVE/ZAP và Unix `query.sock`. Chế độ riêng dùng directory
0700/socket 0600. Chế độ nhóm dùng directory 0750/socket 0660 với group
được cấp quyền, giữ parent key 0700 và file key 0600. Manager pin server
key và Runtime cấp quyền theo đúng public key của Manager. IPC chỉ
thương lượng `GetSnapshot` capability production ở minor 3, giữ
frame/deadline/status/telemetry contract của các nguồn trước.

IPC mở trước startup và trả unavailable cho đến khi required probe đạt,
profile/config còn ghim đúng và daemon cho phép xuất trạng thái.
Projection pin một `HardwareViewEnvelope`, giữ epoch, generation và
status revision. Tuổi snapshot và tuổi từng port đến từ timestamp của
core và probe. Cache lưu frame với thời điểm mẫu ban đầu. Server kiểm
admission trước khi dùng cache và kiểm lại trước khi gửi frame đã chuẩn
bị. Khi gate đóng, frame production còn chờ được thay bằng
VIEW_UNAVAILABLE. Entrypoint đóng gate và dừng broker trước khi giải
phóng Runtime. Sau restart, Manager lấy snapshot từ epoch mới.

### Kiểm thử hai UID trên VMware

Fixture native `p3-production-ports-split-uid` dùng Runtime UID 23101,
GID 23110 và Manager UID/GID 23102 với nhóm phụ 23110. Runtime sở hữu
directory IPC 0750, socket 0660 và lock 0600. Nhóm IPC cho Manager
traverse và connect. Quyền tạo, đổi tên, unlink và ghi lock thuộc
Runtime. Hai vault giữ mode 0700/0600 theo từng UID. Ngoài quyền Unix,
Manager cần pin đúng khóa Runtime và dùng khóa nằm trong CURVE allowlist.

Chạy từ leaf build `tests/pl10` có Web và ba target
`sbk-edge-manager-web`, `sbk-edge-runtime-production`, `sbk-edge-ipc-lab`.
Trong launcher root trên VM thử với mount, PID và network namespace
riêng, chạy `P3_SPLIT_UID_TEST=1 ctest --test-dir build/pl10 -R
'^p3-production-ports-split-uid$' --output-on-failure`. Source và
binary cần đọc được bởi UID thử. Launcher tạo veth trong namespace
Runtime và dùng `setpriv` trước khi exec hai daemon. Fixture trả mã
skip 77 nếu thiếu opt-in hoặc không có quyền root. Để dùng binary đã
staging, gọi script với thứ tự đối số Manager, Runtime, IPC lab, repo
source. Có thể đặt `P3_SPLIT_UID_PHASE=permissions` để chỉ kiểm quyền.

Để kiểm Firefox, cung cấp `P3_GECKODRIVER_URL` trên loopback của
namespace thử và `P3_CERTUTIL` để tạo kho CA tạm. Test kiểm HTTPS 401/403,
carrier, 503 khi mất Runtime, epoch sau restart và hủy phiên cũ khi
Manager restart. Phiên VMware ngày 11/12/2026 đã chạy Firefox 130 xác
minh CA với một Ethernet standard và hai Ethernet low-memory. Numeric
UID/GID là cấu hình fixture và được kiểm trên kernel thật của guest.
Launcher trên board, profile target và truy cập Web qua LAN cần kiểm
riêng. [Log, checksum và kết quả](../../build/evidence/p3-split-uid-vmware-20261211-r1/report.md).

### Launcher production hai UID

`--run-production-ports` nhận deployment version 1 với đúng hai
service `runtime` và `manager-web`. Executable nằm trong `bin/` của
cùng prefix với supervisor. Runtime giữ primary GID IPC. Manager
có primary GID riêng và đúng một nhóm phụ IPC. Launcher root kiểm
layout, owner, mode và đường dẫn trước khi lấy lock rồi khởi chạy
hai daemon. Khi exec, child đã hạ UID/GID, bỏ cả bounding set, bật
`NoNewPrivs` và chỉ kế thừa PATH cùng LC_ALL do supervisor đặt.
Supervisor theo dõi và thu hồi child qua vòng đời hiện có.

Supervisor chỉ dùng `production_bootstrap_ready` từ stdout của
Runtime để đánh dấu bootstrap ready và ghi epoch/generation. Web
`starting` chỉ ghi vào trạng thái tiến trình. Khả dụng Web đo bằng
HTTPS xác minh CA. Runtime và Manager khởi chạy lại độc lập với
restart budget. Khi mất Runtime đủ lâu để mẫu hết hạn, HTTPS trả
503 và UI bỏ dữ liệu. Khi Runtime khởi chạy lại, Manager nhận epoch
mới trong cùng phiên Web. Restart Manager làm mất hiệu lực phiên cũ.
Status cuối khi dừng supervisor ghi PID rỗng và readiness false.

Dùng `p3-production-ports-launcher` với staging production và
`P3_LAUNCHER_INSTALL` trỏ prefix đã cài. Runner yêu cầu opt-in
`P3_LAUNCHER_TEST=1`, `P3_LAUNCHER_FIXTURE_ROOT` là thư mục tạm
root sở hữu, và `P3_OUTSIDE_NETNS` ghi định danh namespace bên ngoài.
Chạy bên trong network, mount và PID namespace riêng trên VMware.
Để kiểm Firefox, cung cấp Geckodriver loopback trong namespace và
`P3_CERTUTIL` để nhập CA thử. Dùng CTest thường sẽ skip fixture
đặc quyền. [Cách cài](../../packaging/README.md#runtime-production-và-manager-web-trên-linux-x86_64)
· [Bằng chứng VMware](../../build/evidence/p3-launcher-vmware-20261211-r1/report.md).

## 7 Quan sát UART Horus

IPC startup v2 bật backend UART chỉ đọc và capability minor 4. Hardware
profile vẫn schema v1 với adapter `linux_termios`. Chọn node ký tự trực
tiếp dưới `/dev`, sau đó kiểm `st_rdev` khớp `/sys/class/tty/<tty>/dev`
và giữ descriptor cho node, class tty và parent vật lý dưới
`/sys/devices`. Loại nguồn virtual, symlink của selector và tty sai
`dev_t`. O_PATH chỉ đọc metadata. Kernel không hỗ trợ `openat2` đi
qua phép duyệt từng component bằng thư mục đã mở với `O_NOFOLLOW`,
rồi từ chối symlink ở component cuối. Backend không mở transport để
cấu hình termios, đọc/gửi frame hay sở hữu đường điều khiển.

Recheck identity giữa resolve/acquire và khi probe, đối chiếu inode,
`st_rdev` và inode của class/parent. Hai selector cùng `st_rdev` không
được dùng đồng thời. Required mất binding chặn startup hoặc dừng view
Runtime. Optional thiếu vẫn giữ ID và lý do. Optional đã resolve mà mất
binding chuyển failed cho đến restart. Giá trị `node_present` không xác
nhận wiring, direction, slave Modbus hoặc khả năng điều khiển. Thời hạn
quan sát 600 ms, snapshot 1 giây. Các file config v1 và launch không IPC
giữ chế độ Ethernet. [Schema startup v2](../../schemas/runtime-production-ipc-v2.schema.json) ·
[Hướng dẫn staging](../../board_profiles/sbk-edge-horus/README.md).
