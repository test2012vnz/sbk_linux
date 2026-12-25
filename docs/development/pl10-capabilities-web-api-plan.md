# PL10 — kế hoạch Web API đọc capabilities

Ngày 07/12/2026. CP0 đã chốt thiết kế để admin điều phối triển khai. CP0 chỉ tạo tài liệu, khảo sát source và kiểm nội dung, đường dẫn. Sau đó admin cấp scope adapter/API lab, kết quả triển khai được ghi riêng tại [technical CP1](pl10-capabilities-web-api.md). Nội dung dưới đây giữ quyết định thiết kế và phân kỳ ban đầu.

## 1 Cơ sở và quyết định

[PL10](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) yêu cầu cùng artifact chạy ma trận profile và UI dựng cổng theo inventory. Đợt đầu đã xuất `ports` trong Runtime lab JSONL và nhập tệp vào Web demo. [Bằng chứng CP1](../../build/evidence/pl10-native-vmware-20261207/report.md) ghi native và Firefox của đợt đó. Mốc này thiết kế đường đọc online cho cùng danh sách RS485/Ethernet.

- Chọn duy nhất `GET /api/v1/hardware/capabilities`, do Manager sở hữu.
- Manager đọc `ipc::Snapshot` qua `QueryClient` hiện có, pin immutable message và chiếu sang DTO Web. Runtime tiếp tục sở hữu topology và trạng thái cổng.
- Chọn query-only polling cho cả profile standard và 256 MiB. `QueryClientOptions.status_subscription=false`, `resource_profile` lấy từ composition tin cậy. Profile 256 MiB hiện từ chối subscription và chỉ có query endpoint.
- Triển khai nối IPC và projection trước, sau đó tích hợp boundary HTTP khi admin cấp phạm vi Drogon/auth. Daemon HTTP/login hiện thuộc phần chưa triển khai trong [Manager README](../../apps/manager/README.md). `dependencies.lock.json` hiện chưa khai báo Drogon/Trantor.

`capabilities` ở endpoint này biểu diễn cổng RS485/Ethernet và trạng thái Runtime đã quan sát. Danh sách lấy bằng lọc `Snapshot.resources` theo kind, ID giữ nguyên. Các capability khác sẽ có phạm vi và version riêng. WAN/LAN role, baudrate và network bindings có owner/config revision riêng, nên cần contract ghép riêng khi đưa lên màn hình sau này.

## 2 Luồng dữ liệu và lifecycle

1. Composition cấp một Manager service principal có quyền `status_reader` ở Runtime, CURVE key/pin và query directory đã provision. Một reader của Manager giữ một `QueryClient`, dùng context/ledger theo [IPC query](ipc-query-transport.md).
2. Một worker gọi `query(Query::snapshot, absolute_deadline)` ngoài HTTP event loop. Poll bắt đầu sau khi lần trước xong ít nhất 250 ms, deadline mỗi poll 350 ms, tối đa một poll đang chờ. Dùng retry bên trong client với cùng deadline. Lỗi poll làm mất current ngay, lần sau chờ backoff 1/2/4/5 giây tối đa, reset sau thành công.
3. Chấp nhận kết quả khi `QueryResult::successful()` và payload thật sự là `Snapshot`. `ErrorPayload` cũng có thể nằm trong message hợp lệ nên phải phân nhánh trước publication. QueryClient đã kiểm auth, clock/session, correlation và deadline. Projection dùng thêm validator/freshness của IPC tại lúc đọc.
4. Publish một state immutable gồm current message hoặc unavailable reason. Snapshot, identity và trạng thái lỗi đi cùng một lần thay state. HTTP reader pin state đó rồi encode ngoài lock. Một sample hiện tại được giữ, không lưu lịch sử topology trên đĩa.
5. Với cùng host boot/server instance/view identity, sequence và status revision không được lùi. Cùng sequence chỉ nhận cùng sample và `sampled_ns`, không làm mới tuổi. Boot/server/epoch/generation/profile hash đổi làm thay toàn bộ view bằng reply mới đã được QueryClient xác minh. Không ghép cổng của hai generation. Một worker tuần tự loại nhu cầu nhiều RPC trả chéo nhau.
6. Mỗi read lấy clock sample ngoài state lock, kiểm boot/time namespace và `ipc::ClockGuard`. Tính tuổi bằng `ipc::effective_age` từ sealed wire age và `header.sampled_ns`, dùng cùng thời điểm đánh giá cho cả DTO. Giữ baseline khi gặp clock discontinuity, vô hiệu current và báo lỗi để supervisor/composition xử lý. Khôi phục connection dùng lại QueryClient policy, không reseal tuổi cũ.
7. Stop đóng admission đọc, vô hiệu current, hủy và join worker/client theo deadline hiện có, sau đó giải phóng state. Consumer stop không yêu cầu Runtime dừng. Test phải kiểm không còn pending task hoặc response callback sau destruction.

HTTP handler chỉ đọc current và encode. Khi current chưa có hoặc đã hết tuổi, trả unavailable ngay. HTTP request không tạo thêm RPC, mở bus, đọc lại `hardware.json` hoặc gọi probe. Tải Web tăng không làm tăng số client/principal Runtime.

## 3 Dạng response v1

Mọi body là JSON UTF-8, `schema_version=1`, `Cache-Control: no-store` và content type `application/json`. Có hai dạng loại trừ nhau.

| Trường | Khi có snapshot |
| --- | --- |
| `state` | `snapshot` |
| `snapshot.source` | `runtime_ipc`, phân biệt với tệp JSONL nhập thủ công |
| `snapshot.identity` | `host_boot`, `server_instance`, `runtime_epoch`, `generation`, `profile_hash` |
| `snapshot.sequence`, `snapshot.status_revision` | Cursor sample và revision status của cùng message |
| `snapshot.profile` | `id`, `revision`, `schema_version` từ snapshot Runtime |
| `snapshot.lifecycle` | Lifecycle của snapshot, không ghép `GetServiceStatus` |
| `snapshot.age_ns`, `snapshot.max_age_ns` | Tuổi snapshot đã tính tại Manager và giới hạn của producer |
| `snapshot.resource_max_age_ns` | Giới hạn observation/progress do producer cấp |
| `snapshot.provenance` | Ba cờ `simulated`, `resources_verified`, `ready_for_control` được giữ nguyên |
| `snapshot.ports` | Mảng cổng gồm các trường trong bảng kế tiếp, không thêm trường count |
| `error` | `null` |

| Trường mỗi cổng | Nguồn và ý nghĩa |
| --- | --- |
| `kind`, `id`, `required` | `ResourceRecord.key` và required flag, ID ASCII đúng grammar hiện tại |
| `resolution`, `resolution_reason` | Kết quả resolve và nullable reason token đã validate |
| `availability`, `health`, `status_reason` | Trạng thái từ record, giữ unknown/unavailable/failed/stopped và nullable reason |
| `observation_age_ns`, `last_progress_age_ns` | Tuổi hiệu lực tính từ wire age, progress absent giữ `null` |
| `status_usable` | Kết quả `ipc::resource_usable` với cùng message/thời điểm đánh giá, không cấp quyền điều khiển |

Các counter 64 bit và thời lượng nanosecond được ghi chuỗi số thập phân không dấu để JavaScript không mất precision. UUID dùng 32 ký tự hex thường, profile hash dùng 64 ký tự hex thường. Profile revision/schema version dùng JSON integer 32 bit. Bộ serializer ánh xạ enum sang closed token, không phát ordinal. Sort cổng theo `(kind,id)` cho output ổn định, consumer nhận diện bằng ID.

Khi unavailable, body có `state=unavailable`, `snapshot=null`, `error.code` là token trong mục 4. Không tạo generation/epoch bằng zero, port count bằng zero hoặc ports rỗng để thay cho mất dữ liệu. `ports=[]` chỉ hợp lệ khi một snapshot đã validate thực sự có inventory RS485/Ethernet rỗng.

Snapshot còn mới có lifecycle stopped/failed được trả với đúng trạng thái để quan sát, `status_usable=false`. Snapshot hết `snapshot_max_age_ns` trở thành unavailable. Resource hết tuổi observation/progress vẫn giữ giá trị trạng thái quan sát, tuổi và `status_usable=false`. UI thể hiện stale, không chuyển thành hoạt động tốt.

Response chỉ có metadata và trạng thái nêu trên. Private key, credential, device path, OS selector, MAC, endpoint filesystem và nội dung exception không được serialize. Quy tắc này áp dụng cả response lỗi và access/diagnostic log.

## 4 Quyền, HTTP errors và ngân sách

Quyền Web đề xuất là `hardware.read`, được auth middleware của Manager kiểm trên mọi request. Mapping từ các role xem/vận hành/quản trị sang quyền này thuộc composition tài khoản đã xác thực. Principal/role từ body hoặc header tự khai của trình duyệt không có giá trị cấp quyền. Service credential CURVE của Manager được provision riêng với Web user, chỉ cấp đọc Runtime. [Contract IPC](../architecture/ipc-contract.md) và [thư mục contract API](../../schemas/api/README.md) là ranh giới hiện có.

Lab HTTP sau này chỉ bind loopback, dùng test identity provider được inject tường minh trong harness. Trước khi phục vụ qua LAN/VPN phải có scope HTTPS, session/expiry, permission middleware và bind-zone được admin chốt. CORS cùng origin, không mở wildcard hoặc nhận upstream endpoint/key qua URL. Session cookie nếu dùng phải có policy bảo vệ tương ứng trong mốc HTTP/auth.

| HTTP | `error.code` | Hành vi |
| --- | --- | --- |
| 200 | `error=null` | Snapshot hợp lệ, còn tuổi, kể cả snapshot terminal hoặc resource chưa usable |
| 400 | `bad_request` | GET chứa body hoặc query parameter ngoài contract rỗng |
| 401 | `unauthenticated` | Web session thiếu/hết hạn, kiểm trước khi đọc snapshot |
| 403 | `forbidden` | Web principal không có `hardware.read` |
| 405 | `method_not_allowed` | Method khác GET, `Allow: GET` |
| 429 | `rate_limited` | Vượt rate/admission của HTTP, có `Retry-After` |
| 503 | `runtime_unavailable` | Chưa có view, poll timeout, upstream auth/connect lỗi hoặc producer báo unavailable |
| 503 | `snapshot_stale` | Current đã vượt max age tại lần đọc |
| 503 | `clock_unavailable` | Clock/boot/namespace/discontinuity không đủ admission |
| 503 | `upstream_invalid` | Payload, version, enum, cursor hoặc giới hạn upstream không hợp lệ |
| 503 | `shutting_down` | Manager reader đang đóng |
| 503 | `response_limit` | Serialization vượt trần, bỏ cả snapshot thay vì cắt danh sách |
| 504 | `request_deadline` | Deadline HTTP hết trước khi giao response |
| 500 | `internal_error` | Lỗi nội bộ đã che chi tiết |

Upstream CURVE bị từ chối không trở thành Web 401/403. Endpoint trả token unavailable tổng quát khi QueryClient chỉ cung cấp failure tổng quát, không suy nguyên nhân từ timeout. Body lỗi giữ cùng envelope và `snapshot=null`.

Ngân sách đề xuất cho mốc triển khai là deadline HTTP 500 ms từ lúc admission đến handoff response, kiểm lại deadline/tuổi trước handoff. Tối đa 4 response đang encode/gửi của endpoint trong Manager, tối đa 2 request/giây mỗi Web principal với burst 2. Byte credit cấp trước allocation và giữ đến khi response buffer được giải phóng. Trần body 128 KiB standard, 32 KiB ở profile 256 MiB. Các giới hạn này là đề xuất cần test saturation, không phải số đo bộ nhớ hiện có. Buffer/connection tổng của framework cần budget trong scope HTTP. Không gia hạn deadline theo retry hoặc giữ queue chờ không giới hạn.

## 5 Tái dùng Web demo PL10

Tách bước normalize dữ liệu khỏi render danh sách/tab/chi tiết đang có trong [web.html](../../web_ui/web.html). Adapter nhập JSONL hiện tại và adapter HTTP tạo cùng model hiển thị với ID, kind, required, availability và health. Adapter HTTP bổ sung identity/cursor, tuổi, provenance và trạng thái usable. Giữ validation ID/enum trước khi tạo DOM, dùng text node/escaping cho metadata và thông báo.

Fetch cùng origin chỉ có một request đang chờ, timeout 500 ms, chu kỳ tối thiểu 1 giây khi trang cổng đang mở. Dùng generation của lần fetch để bỏ reply đã hủy khi rời trang/đổi nguồn. Thay cả model và tab trong một lần khi identity đổi, route cổng không còn tồn tại trở về danh sách. Unavailable, lỗi parse, timeout hoặc hết tuổi làm mất current và hiện trạng thái chưa có dữ liệu. Import file giữ nhãn mô phỏng tại lúc khởi động như CP1.

UI tính thêm thời gian từ lúc bắt đầu fetch đến hiện tại vào các tuổi do Manager cấp, dùng `performance.now()` và phép tính không mất precision. Đây là bù bảo thủ cho thời gian truyền HTTP. Trước render và sau tab visibility/pageshow, kiểm lại tuổi hoặc lấy bản mới. Giá trị status cũ có thể được trình bày với nhãn stale và `status_usable=false`; snapshot hết tuổi không được giữ làm current. Không dùng đồng hồ UTC trình duyệt để so raw monotonic của Runtime.

## 6 Component/file dự kiến và tích hợp

| Đợt | File/component dự kiến | Đầu ra |
| --- | --- | --- |
| A — adapter native | Mới `apps/manager/include/sbk_edge/manager/hardware_capabilities.hpp`, `apps/manager/hardware_capabilities.cpp` và `apps/manager/hardware_capabilities_json.cpp` | Reader/projection/serializer độc lập HTTP, namespace `sbk::edge`, public include đúng chuẩn |
| A — build/test | Append target `sbk::edge::hardware_capabilities` trong `apps/manager/CMakeLists.txt`; thêm `tests/pl10/CMakeLists.txt` và một dòng include trong `tests/CMakeLists.txt` | Dependency vào IPC transport, platform clock, JSON hiện có. Unit và process harness riêng, không install executable thử nghiệm |
| A — fixtures/docs | `tests/pl10/`, `tests/fixtures/api/hardware-capabilities/`, tài liệu kỹ thuật component và cập nhật Manager README | Contract hành vi, fixture producer lỗi, source/hash/evidence native |
| B — HTTP/auth | Controller/route/filter mới dưới `apps/manager/http/`; OpenAPI/schema trong `schemas/api/`; Manager HTTP bootstrap riêng | Một endpoint với quyền, JSON contract, deadlines, bind và integration test thật |
| B — dependencies | `dependencies.lock.json`, `cmake/Dependencies.cmake` hoặc file dependency HTTP riêng, target CMake Manager | Pin Drogon và dependency closure, license/ABI, build native có kiểm checksum. Version cụ thể cần khảo sát ở scope B |
| B — UI | `web_ui/web.html`, `web_ui/README.md`, regression browser/API riêng trong `tests/pl10/` | Render cũ dùng được cả model nhập tệp và model HTTP, status/age/error đúng |

Đợt A có thể chạy native trước khi có HTTP daemon. Bộ test A chỉ được gọi là adapter/projection/IPC pass. Đợt B chốt auth/HTTPS/dependency cùng controller, rồi mới nghiệm thu API từ trình duyệt. Admin cấp phạm vi từng đợt theo dependency thực tế.

Tại khảo sát CP0, `apps/manager/CMakeLists.txt`, `apps/manager/config_ipc_lab.cpp` và `tests/CMakeLists.txt` đang có thay đổi của luồng config branch/RL09. Admin cần serialize việc thêm target vào hai CMakeLists, giữ hunk đang có. PL10 dùng composition/harness mới thay vì thêm logic vào `config_ipc_lab.cpp`. Các implementation config owner/branch/broker/bootstrap, update-agent, packaging supervisor, journal/slot reader, schema installed-release, test QEMU và bằng chứng RL09 thuộc owner hiện tại. Thiết kế PL10 không phụ thuộc sửa các thành phần đó. `SESSION.md` do admin cập nhật cho checkpoint này để tránh ghi song song.

IPC đã đủ representation cho đợt A/B lab, giữ schema/tag/descriptor và JSONL v1 CP1. API HTTP có version riêng và chưa có client đã phát hành, chưa có persistent data/migration. `libs/ipc` là dependency đọc, không dự kiến thay source/schema IPC cho PL10 lab.

## 7 Fixture và kiểm thử ở mốc triển khai

| Nhóm | Fixture/scenario cần kiểm |
| --- | --- |
| Projection | Profile 1/1, 2/2, 3/4 từ `configs/lab/` với cùng binary, ID/order/required và cả 133 record IPC tối đa gồm singleton |
| Dữ liệu | NoView khác inventory rỗng, optional unresolved, nullable progress, unknown enum, duplicate ID, nguồn quá cap, redaction và counter trên `2^53` |
| Tuổi/cursor | Age đúng biên và overflow, cùng sample qua nhiều HTTP read không trẻ lại, stale progress, terminal lifecycle, duplicate/older sequence, server/epoch/generation/hash đổi |
| IPC/lifecycle | Standard và low-memory query-only, client/server restart, mất reply, wrong key/pin/role, deadline/backoff, clock fault tại getter và stop trong lúc query |
| HTTP/auth | 200/400/401/403/405/429/503/504, hết Web session khi reader còn chạy, giới hạn body/queue, client chậm và disconnect, không lộ credential/path |
| Browser | Các tab 2/4/7 cổng, đổi generation, cổng bị xóa, NoView/stale, reply đến sau rời trang, chuỗi nhập độc hại, import JSONL CP1 vẫn hoạt động |

Fixtures mới phải qua validator thật trước khi dùng làm positive case. Optional failed/unresolved phải có reason/progress/lifecycle nhất quán với `libs/ipc/src/validation.cpp`. Chỉ mutate frame/raw DTO có chủ đích để kiểm negative, không gọi fixture sai contract là dữ liệu Runtime hợp lệ.

Các lệnh có sẵn để dùng chọn lọc khi đợt A đã triển khai, chạy trong môi trường Linux/native của repo. Đây là lệnh dự kiến, checkpoint CP0 này chưa chạy chúng.

```sh
cmake --build --preset linux-debug --target sbk-edge-ipc-query-tests sbk-edge-ipc-status-tests sbk-edge-ipc-lab
./build/linux-debug/tests/sbk-edge-ipc-query-tests
./build/linux-debug/tests/sbk-edge-ipc-status-tests --gtest_filter='IpcStatusTransport.LowMemoryProfileUsesQueryWithoutCreatingStatusEndpoint'
ctest --preset linux-debug -N -R '^ipc-query-process$'
ctest --preset linux-debug -R '^ipc-query-process$' --no-tests=error
```

Target mới đề xuất là `sbk-edge-hardware-capabilities-tests` và `sbk-edge-hardware-capabilities-lab`, test process đề xuất `manager-hardware-capabilities-process`. Chỉ dùng tên/lệnh đó sau khi đã tạo, build và discover. Build nhóm mới cùng một lượt incremental, kiểm unit clock/age/projection và process matrix A, rồi mới browser/API của B. CP0/CP1 kiểm nhóm trực tiếp, CP2/CP3 theo [checkpoint](testing-checkpoints.md) khi nối HTTP/dependency thực. Dùng lại CP1 JSONL nếu inputs giữ nguyên.

## 8 Lab, target và đầu ra CP0

Native/mock chứng minh flow Runtime IPC → Manager projection → Web DTO trong phạm vi lab. `LabState` hiện chỉ được validator nhận khi `simulated=true`, `resources_verified=false`, `ready_for_control=false`. Target thật cần real resolver, provenance/IPC contract phù hợp, identity/clock/UID/key/bind-zone, target dependency closure và hardware profile đã provision. Không đổi cờ JSON để coi target đã được xác minh. Profile 256 MiB còn cần đo memory/FD/latency với backend và tải thực, HIL ghi riêng.

CP0 bàn giao kế hoạch này cho admin với quyết định endpoint, nguồn dữ liệu, tuổi/identity, quyền/lỗi/budget, xung đột CMake/RL09 và hai đợt tích hợp. CP0 chỉ kiểm Markdown, link và source reference, không tạo tệp tạm. Scope mở rộng sau CP0 đã tạo adapter và harness API lab theo technical riêng. PL10 còn mở cho HTTP/auth daemon thực và nghiệm thu target.
