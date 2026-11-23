# Backend tài nguyên mô phỏng

Ngày cập nhật: 23/11/2026  
Phạm vi: G0.2 bước 3, thư viện resolver/factory mock và unit test native Linux.

Backend nhận inventory đã validate, resolve RS485/Ethernet qua catalog mô phỏng và tạo owner có quyền giữ tài nguyên độc quyền. Target CMake là `sbk::edge::platform_mock`. Từ P2, executable đã tích hợp run-lab/registry/worker; bài này tập trung backend bước 3. Polling protocol/driver thật vẫn chưa triển khai.

Contract chung tại [resource-registry-contract.md](../architecture/resource-registry-contract.md). Bài này mô tả interface và hành vi đã có trong bước 3.

## 1 Component và interface

| Thành phần | File | Interface chính |
| --- | --- | --- |
| Domain value types | [resource_resolution.hpp](../../libs/domain/include/sbk_edge/domain/resource_resolution.hpp) | ResourceKey/Selector/Binding, ResourceResolution, ResolutionReport và diagnostic |
| Operation và resolver | [resource_resolver.hpp](../../platform/include/sbk_edge/platform/resource_resolver.hpp) | MonotonicClock, SteadyClock, ResourceOperation, ResourceResolver |
| Owner và factory | [resource_owner.hpp](../../platform/include/sbk_edge/platform/resource_owner.hpp) | ResourceOwner, ResourceOwnerResult, ResourceFactory |
| Mock implementation | [mock_resource_backend.hpp](../../platform/mock/include/sbk_edge/platform/mock/mock_resource_backend.hpp) | MockResourceCatalog, MockResourceResolver, MockResourceFactory |
| Test | [mock_resource_test.cpp](../../tests/unit/platform/mock_resource_test.cpp) | Fixture, alias/conflict, factory lifetime, concurrency và fault/cancellation |

Domain không phụ thuộc JSON, SDK, Linux syscall hoặc IPC. Backend mock không đọc `/dev`, không truy vấn NIC host và không ghi network policy. Không có dependency bên thứ ba mới; test concurrency dùng Threads của toolchain.

S3 của [review lần hai](g0.2-second-review.md) đồng bộ interface_name với Linux: reject chính xác `.` và `..` ở normalize_selector, cho cả explicit catalog và inventory model. Tên hợp lệ có dấu chấm như eth.0, .eth, ..eth vẫn được nhận. Schema giữ version 1, validator cũng chặn hai tên cấm trước khi runtime prepare; không tự đổi selector hoặc fallback NIC.

## 2 Khởi tạo catalog

`MockResourceCatalog::from_inventory(inventory)` dựng model từ các selector RS485 mock/Ethernet được hỗ trợ. Logical ID không dùng làm physical identity. Các selector được sắp xếp để đổi thứ tự collection không đổi binding vật lý trong cùng mô hình. Provenance là `simulated_from_inventory`; model này không chứng minh tài nguyên OS tồn tại.

`MockResourceCatalog::build(definitions)` nhận catalog độc lập dành cho test. Mỗi definition có resource kind, physical ID, các selector alias, availability, initialization fault và simulated link state. Provenance là `simulated_catalog`. Một selector có thể được gán cho nhiều physical resource để kiểm tra ambiguity; duplicate physical ID hoặc duplicate selector trong cùng definition bị reject.

Hai hàm trả `CatalogBuildResult`. Chỉ dùng catalog khi `valid()` là true. Input được kiểm giới hạn trước khi deep-copy và normalize; caller sửa definitions gốc sau build không thay đổi catalog. Catalog không có API mutation hoặc copy/assignment; chia sẻ bằng `shared_ptr<const MockResourceCatalog>`.

Physical ID có namespace `mock:rs485:` hoặc `mock:ethernet:`. Catalog model cấp ID theo thứ tự selector đã sắp xếp. ID chỉ có ý nghĩa trong catalog context; thêm/bớt selector có thể tạo catalog mới với identity khác. Mỗi instance có `backend_context_id` 64 bit mới, dùng chống nhầm binding giữa catalog; giá trị này không phải runtime epoch hoặc security token.

## 3 Resolve inventory

`MockResourceResolver(catalog).resolve(inventory, operation)` là lời gọi đồng bộ. Caller cấp inventory từ loader; backend kiểm thêm schema/environment, bounds, duplicate ID/selector và các precondition cần thiết tại boundary typed API. Đây không là một JSON validator thay thế loader.

| Khai báo | Kết quả |
| --- | --- |
| RS485 `mock_rs485`, direction `mock` | Lookup device selector trong catalog |
| Ethernet name/MAC/of_path | Lookup đúng một resource; MAC được normalize chữ thường |
| Adapter Linux/unsupported | unresolved, reason `adapter_not_supported` |
| Singleton present | unresolved do chưa có backend peripheral |
| Singleton absent | not_declared, không có binding/reason |

Report giữ một entry cho mỗi port và mỗi singleton, sắp theo ResourceKey; đường dẫn config vẫn trỏ đúng vị trí khai báo ban đầu. Singleton key có kind riêng và ID rỗng, không trùng với port có tên `rtc`. Không có trường count trong hardware config.

Một entry resolved có binding giá trị gồm key, selector, adapter, physical identity, backend context, provenance và simulated link cho Ethernet. Khi catalog nhận diện được resource nhưng availability=false, report giữ `observed_physical_id` để kiểm alias conflict, đồng thời không cấp binding.

Conflict được kiểm trên physical identity đã nhận diện, kể cả unavailable hoặc optional. Mọi entry xung đột mất binding và nhận `physical_resource_conflict`. Selector khớp nhiều physical resource nhận `resource_ambiguous`; không chọn match đầu tiên. Resolve không tạo owner, không giữ lease và không bổ sung tài nguyên thiếu vào catalog.

`resolution_allowed()` chỉ trả điều kiện đi tiếp sau resolve: không có batch error/conflict và mọi required entry đã resolved. Optional unresolved vẫn còn trong report. Factory có thể thất bại sau đó; kết quả này không phải startup success, runtime health hoặc control readiness. Builder registry ở bước 4 vẫn phải kiểm completeness/binding trước publish.

## 4 Factory và ownership

`MockResourceFactory(catalog).create(binding, operation)` kiểm binding đúng catalog instance, resource kind, selector, adapter, physical identity, provenance và simulated link. Binding khác catalog, không còn đúng nội dung catalog hoặc vượt giới hạn bị reject với `resolution_contract_violation`.

Factory giữ một lease cho mỗi physical resource bằng atomic compare/exchange. Tất cả factory chia sẻ cùng catalog cùng thấy lease này. Hai factory hoặc nhiều thread không được tạo hai owner giữ cùng resource đồng thời. Các catalog khác nhau là môi trường mô phỏng độc lập; đây không là cơ chế khóa thiết bị Linux giữa các process.

Owner trả về qua `unique_ptr<ResourceOwner>`. `active()` phản ánh quyền giữ lease, không khẳng định có worker khỏe. `binding()` trả metadata const trong lifetime của owner. `release()` và destructor giải phóng lease; release lặp an toàn. Hủy owner đã release không được xóa lease của owner mới. Owner giữ storage cần thiết sống an toàn khi catalog/factory phía caller đã bị hủy.

Ethernet owner chỉ là bookkeeping của tài nguyên mô phỏng, không tạo serial worker hoặc cấu hình IP/WAN/LAN. `simulated_link=down` vẫn có thể đi với binding NIC hợp lệ. Link state hiện là giá trị bất biến từ catalog, chưa có observer sống.

Nếu caller đã chuẩn bị nhiều owner rồi gặp lỗi required, caller thu hồi collection owner qua RAII. Test bước 3 kiểm khả năng cleanup đó; transaction startup và publish nguyên khối sẽ được làm tại bước 4–5.

`active_lease_count()` là số đếm suy ra từ các atomic lease để chẩn đoán/test. Đọc đồng thời nhiều resource không tạo snapshot nguyên khối; không dùng số này làm health/readiness hoặc nguồn topology mới.

## 5 Fault và deadline

`InitializationFault::before_acquire` làm create thất bại trước khi giữ lease. `after_acquire` làm thất bại sau khi giữ lease để kiểm rollback. Fault là thuộc tính catalog bất biến; mọi lần create trên resource có fault đều thất bại cho tới khi dựng catalog khác. Không có fault ngầm hoặc retry tự động.

`ResourceOperation` mượn một MonotonicClock, nhận deadline tuyệt đối hữu hạn theo clock đó và stop token tùy chọn. Clock phải sống hết lời gọi. Deadline đã hết, deadline vô hạn hoặc stop được yêu cầu đều bị từ chối. Resolver kiểm tại các checkpoint và trước khi trả report; factory kiểm trước acquire, sau acquire và sau khi dựng owner. Công việc bên trong có bounds, không sleep, chờ I/O hoặc tự tạo thread.

Cancellation được trả bằng `resource_operation_cancelled`, deadline bằng `resource_deadline_exceeded`; diagnostic giữ stage resolution/initialization. Batch bị hủy/quá hạn không trả partial entries có thể dùng tiếp. Nếu lỗi xuất hiện sau acquire hoặc sau dựng owner thì lease vẫn được giải phóng. Test dùng clock theo checkpoint để kiểm cả hai thời điểm mà không dựa vào timing của host.

## 6 Giới hạn

| Thành phần | Trần thực hiện |
| --- | ---: |
| RS485/Ethernet trong inventory | 64 mỗi collection |
| Singleton trong typed inventory | Đúng 5 loại của schema v1 |
| Catalog resource | 128 |
| Tổng selector/alias trong catalog | 256 |
| Physical ID | 128 byte |
| Selector | 256 byte, riêng interface name tối đa 15 |
| Logical port ID | 64 byte |
| Diagnostic chi tiết | 32 |
| Diagnostic message | Tối đa 256 byte; implementation dùng message cố định |

Report vẫn giữ mọi entry trong inventory và nguyên nhân trên từng entry khi diagnostic bị truncate. `diagnostic_total()` và `diagnostics_truncated()` được suy từ report; required error ở ngoài 32 diagnostic đầu vẫn chặn resolve. Message không echo raw config, selector hoặc exception text; key/path chỉ lấy từ input đã kiểm bounds.

## 7 Build và kiểm thử

Chạy từ root repository trên Linux/WSL2:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug

cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release

cmake --preset linux-asan
cmake --build --preset linux-asan
ctest --preset linux-asan
```

Chạy riêng bộ test backend:

```sh
./build/linux-debug/tests/sbk-edge-mock-resource-tests
```

44 test backend bao phủ ba fixture, selector và alias, required/optional, unsupported/absent, bounds, provenance/context, ownership concurrency, RAII, initialization fault và cancellation/deadline. Snapshot bước 3 có 90 mục CTest và đã pass ba preset; xem [hồ sơ bước 3](../releases/g0.2-step3-native.md). Bước 4 thêm 76 test, tổng 166/166 pass trên ba preset, giữ toàn bộ regression mock; xem [hồ sơ bước 4](../releases/g0.2-step4-native.md).

Profile 1 RS485/1 Ethernet và 3 RS485/4 Ethernet có singleton absent. Profile 2 RS485/2 Ethernet có 5 peripheral present nhưng optional, nên resolve được các port và trả 5 reason adapter_not_supported. Runtime Degraded cho trường hợp này là yêu cầu bước 5, chưa có runtime aggregate ở bước 3.

## 8 Các phần tiếp theo

T6 dùng peripheral_kind_from_name chung với domain để chuyển closed set; unknown/empty không fallback watchdog. Mock catalog reject inventory kind không hợp lệ, resolver trả batch resolution_contract_violation nếu gặp kind lạ. Enum/wire/schema giữ nguyên; test oracle kiểm từng enum tường minh. [Nghiệm thu T1–T8](../releases/g0.2-third-review-native.md) ghi toàn bộ mock regression cùng test mới.

Bước 4 có [registry/status/hash](hardware-registry.md); bước 5 có [runtime/worker/heartbeat](runtime-lab-engine.md) và MockResourceProbe. Tổng 203/203 CTest pass ba preset; [nghiệm thu bước 5](../releases/g0.2-step5-native.md) phân tách native/UID test. Bước 6 mới thêm CLI run-lab và signals. Mock không mô phỏng phản hồi Modbus/IEC104, timing điện, modem/RF hoặc boot A/B. CLI validation và runtime diagnostics vẫn giữ resources_verified=false, ready_for_control=false.
