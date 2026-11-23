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

P1 chưa nối main; P2 đã có validation cùng runtime lab trong executable development, xem [CLI/process](runtime-lab-cli.md). Chưa có ProductionRuntime hoặc real resource backend; registry builder giữ nguyên kiểm lab-only, mock identity/provenance và các invariant bước 4. Tách dependency trong core chưa đủ để chạy production.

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
| production | Yêu cầu BUILD_TESTING=OFF và SBK_EDGE_ENABLE_SANITIZERS=OFF, sau đó dừng configure vì thiếu real backend/production bootstrap |

Các marker lỗi: SBK_EDGE_PRODUCTION_TESTS, SBK_EDGE_PRODUCTION_SANITIZERS và SBK_EDGE_PRODUCTION_UNAVAILABLE. Gate chạy trước dependency fetch/subdirectories, không tạo validation executable để gắn nhãn production. CMake module platform/runtime cũng đặt mock/lab/validation executable trong nhánh development; core vẫn là target chung.

Tắt BUILD_TESTING trong development vẫn build lab/mock: đây là lựa chọn variant tường minh, không phải production. Không có build option bỏ qua gate production. linux-production-check chỉ là configure preset để kiểm gate, không có build/test preset hoặc artifact production đi kèm.

Chạy trong Linux từ root repository:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
```

Lặp với linux-release/linux-asan cho regression. Kiểm gate bằng lệnh sau **phải thất bại** với SBK_EDGE_PRODUCTION_UNAVAILABLE:

```sh
cmake --preset linux-production-check
```

Lỗi configure không xóa binary cũ trong một build directory từng sử dụng. Luôn dùng directory/preset riêng theo variant/target và chỉ ship artifact của một pipeline thành công có manifest; không lấy file còn sót sau configure thất bại.

## 4 Kiểm chứng boundary

[runtime_core_test.cpp](../../tests/unit/runtime/runtime_core_test.cpp) được build thành executable riêng, link core và GoogleTest cùng dependency bắc cầu config/platform, không link lab/mock/Linux backend. Test dùng backend/owner/probe/epoch double nhỏ trên public contracts để kiểm worker thực, dependency lifetime, immutable view, cleanup, missing dependency, backend failure/exception, cancellation và report gate. Test double có identity mô phỏng vì registry vẫn lab-only; đây không phải real I/O.

[build_variant_test.py](../../tests/unit/runtime/build_variant_test.py) chạy các configure thực trong thư mục test mới: variant sai, production có test/sanitizer, production thiếu backend và preset production-check đều phải bị chặn trước fetch/generate. Harness graph import CMake module platform/runtime thật với domain/config/build-option stub, kiểm nhánh production không có mock/lab/executable và core không link backend cụ thể. Harness chỉ chứng minh module graph; không tạo hoặc nghiệm thu production application.

Regression LabRuntime hiện có tiếp tục kiểm API facade, startup/heartbeat/fault/deadline và cleanup. Link command của executable core test cùng source/object dependency được lưu khi nghiệm thu; tìm symbol/name chỉ là kiểm bổ sung, không thay kiểm link graph. Kết quả native không thay hosted CI, QEMU, board/HIL hoặc gate packaging/security/OTA.

P2 được duyệt bổ sung sửa race monitor khi stop tới trong worker observation: bỏ qua riêng Stopped/cancelled hợp lệ khi đã shutdown, giữ genuine required fault ở monitor/stopping/terminal. Hai regression đồng bộ đã tái hiện clean-stop Failed trước sửa và phân biệt fault thật sau sửa. API/schema/dependency giữ nguyên; core test hiện có 13 case. Xem [nghiệm thu P2](../releases/p2-runtime-cli-native.md).
