# Contract tài nguyên phần cứng và HardwareRegistry

Phiên bản contract: 1.3  
Ngày cập nhật: 23/11/2026  
Trạng thái: bước 3–4 có resolver/factory, profile/registry/status/store/epoch. Bước 5 đã có Runtime engine và worker/observer lab, startup gate, heartbeat và stop/cleanup trong native test. P2/bước 6 đã nối main development và signal bridge; xem [CLI/process contract](../development/runtime-lab-cli.md). Xem [backend mock](../development/mock-resource-backend.md), [registry](../development/hardware-registry.md) và [runtime lifecycle](../development/runtime-lab-engine.md).

Contract quy định cách chuyển cấu hình phần cứng hợp lệ thành danh mục tài nguyên có identity, ownership và trạng thái nhất quán. Cùng contract được dùng cho host, QEMU và board; backend quyết định cách nhận diện tài nguyên. Phạm vi triển khai đầu tiên là lab RS485/Ethernet, không mở field device hoặc thay đổi mạng host.

Nguồn liên quan: [kế hoạch G0.2](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#23-đợt-tiếp-theo-g02--hardwareregistry-và-runtime-lab), [hardware config v1](../development/hardware-config-v1.md), [domain hiện có](../../libs/domain/include/sbk_edge/domain/hardware.hpp) và [quy tắc phát triển](../../AGENTS.md).

## 1 Phạm vi và tương thích

G0.1 có schema/loader và CLI validation. Bước 3–4 có backend/registry; bước 5 tích hợp library runtime và probe worker thực. Hardware schema, fixture và CLI validation G0.1 giữ nguyên. Process runner/signal/CLI lab đã có ở P2/bước 6, giữ readiness simulation-only.

G0.2 giữ `schema_version=1`, validation mode và exit code hiện tại. Lab chỉ được khởi động khi được yêu cầu rõ và profile có `environment=lab`. Không tự chuyển adapter thật thành mock. DI/DO/AI/CAN vẫn là collection rỗng theo schema v1; không bổ sung trường count hoặc role WAN/LAN vào hardware config.

Generation của registry không là board identity, phiên bản firmware hoặc security version OTA. Không có hot-reload topology trong G0.2; thay cấu hình cần dừng và khởi động process mới. IPC ZeroMQ/Protobuf thuộc G0.3; contract ở đây không quy định wire format.

## 2 Mô hình dữ liệu và trách nhiệm

| Thành phần | Nội dung và trách nhiệm | Quyền thay đổi |
| --- | --- | --- |
| HardwareInventory | Khai báo đã qua schema/semantic validation, giữ logical ID và selector | Loader tạo; bootstrap nhận một bản cố định |
| ResolutionReport | Một kết quả cho mỗi khai báo, physical identity nếu resolve được, reason và quyết định startup | Resolver tạo kết quả theo một inventory và một backend context |
| HardwareRegistry | Topology đã được chấp nhận, thông tin profile, binding và identity của phiên chạy | Builder tạo riêng, publish một lần; consumer chỉ đọc |
| ResourceStatusSnapshot | Availability, health, lifecycle, timestamp/age và reason hiện tại | Runtime tổng hợp, publish bản immutable mới với status revision |
| ResourceOwner | Context/handle/thread của tài nguyên đang sử dụng | Owner được phân công tạo, dùng và giải phóng; không đưa handle vào registry |

Domain chỉ chứa kiểu C++ và giá trị; không phụ thuộc JSON, Linux driver, SDK hãng hoặc IPC library. Platform chứa resolver/factory và clock/epoch provider. Runtime điều phối startup, status và RS485 owner. Manager sở hữu cấu hình persistent; net-agent sở hữu policy mạng; Connector và update-agent dùng binding theo trách nhiệm, không tạo bản topology độc lập.

Luồng dữ liệu:

```text
hardware.json -> validate -> HardwareInventory -> resolve -> ResolutionReport
                                                       -> kiểm required/conflict
                                                       -> registry candidate
                                                       -> chuẩn bị owner/worker
                                                       -> publish registry + status
```

Resolve không tạo worker hoặc mở transport; factory tạo owner từ binding đã resolve. Các bước có thể thất bại độc lập và phải trả đúng giai đoạn lỗi.

## 3 Logical identity và physical identity

`PortId` là `id` được khai báo trên RS485/Ethernet, duy nhất giữa hai collection như G0.1. Lookup và binding dùng ID, không dùng thứ tự phần tử. Số cổng luôn suy từ danh sách. Singleton peripheral dùng key được gắn loại, ví dụ `peripheral:rtc`; key này không bị nhập nhằng với một port có ID `rtc`.

`PhysicalResourceId` là giá trị opaque do backend trả về, dùng so sánh tài nguyên trong backend context. Namespace bao gồm môi trường/backend và loại tài nguyên; không dùng logical ID làm physical identity. Hai selector trỏ đến cùng tài nguyên phải trả cùng physical identity, kể cả khi tên adapter khác nhau. Physical identity không chứng minh board identity hay quyền truy cập.

| Logical ID | Selector trong fixture | Ví dụ physical identity do catalog trả |
| --- | --- | --- |
| `rs485_1` | `/dev/sbk-edge/lab-rs485-1` | `mock:rs485:bus-a` |
| `rs485_2` | `/dev/sbk-edge/lab-rs485-2` | `mock:rs485:bus-b` |
| `eth_1` | `name=labeth0` | `mock:ethernet:nic-a` |

Các tên bus/nic trên là ví dụ, không là danh sách hard-code. Thêm cổng theo inventory không cần sửa business logic.

Nếu catalog cho hai selector cùng trỏ đến `mock:rs485:bus-a`, toàn bộ candidate bị reject vì xung đột, kể cả khi một port optional. Không chọn port đầu tiên hoặc gộp hai khai báo. G0.2 cũng từ chối hai logical Ethernet port trỏ cùng NIC; mô hình shared NIC/VLAN không thuộc contract v1.

Backend Linux về sau phải giải quyết alias/symlink và xác minh identity trên handle đã mở để tránh resolve một tài nguyên nhưng sử dụng tài nguyên khác. Tên NIC, MAC hay device path riêng lẻ không là identity phần cứng bất biến qua reboot. Không suy khả năng này từ backend mock.

## 4 Resolution và catalog mô phỏng

Mỗi kết quả resolve có resource key, selector/adapter đã kiểm tra, `required`, `outcome`, provenance, physical identity nếu có và reason nếu không thành công. Binding đã resolve có `backend_context_id` process-local để factory từ chối binding của catalog khác; ID này không thay runtime epoch. Resource nhận diện được nhưng unavailable giữ `observed_physical_id` để vẫn kiểm alias conflict, không được cấp binding. Không trả mutable pointer hoặc OS handle cho consumer.

| Outcome | Ý nghĩa |
| --- | --- |
| `resolved` | Backend nhận diện được binding; chưa chứng minh owner khởi tạo hoặc worker khỏe |
| `unresolved` | Tài nguyên không tìm thấy, không xác định duy nhất hoặc backend không hỗ trợ |
| `not_declared` | Singleton có `present=false`; không cố resolve và không tạo owner |

Conflict và lỗi contract là lỗi toàn batch, không biến thành một binding hợp lệ. Resolver trả đủ kết quả trong giới hạn diagnostic để giải thích startup, nhưng không publish từng phần thành registry đang hoạt động.

Bootstrap lab tạo một `LabResourceCatalog` tách khỏi domain. Chế độ mặc định dựng tài nguyên mô phỏng từ các khai báo lab được hỗ trợ, ghi provenance `simulated_from_inventory`; đây là tạo mô hình thử, không là phát hiện phần cứng. Test có thể cấp catalog độc lập với tài nguyên thiếu, alias, ambiguity và fault đã khai báo. Resolver không tự tạo tài nguyên còn thiếu trong catalog khi lookup thất bại.

Catalog mặc định được dựng theo danh sách, không giới hạn cứng ở ba fixture hoặc nhận diện theo tên file/profile/model board. Catalog/fault interface chỉ có trong backend test, không là plugin hay lệnh shell được lấy từ hardware config. Bước 3 giới hạn 128 catalog resource, 256 selector tổng, physical ID 128 byte và selector 256 byte; mọi definitions được deep-copy, catalog không sửa sau khi tạo.

| Khai báo | Hành vi lab G0.2 |
| --- | --- |
| RS485 `mock_rs485`, direction `mock` | Resolve qua catalog, factory có thể tạo một owner/context cho mỗi physical bus |
| RS485 `linux_termios` | `unresolved` với `adapter_not_supported`; không mở device và không chuyển thành mock |
| Ethernet match name/MAC/of_path | Lookup trong catalog mô phỏng, phải khớp đúng một resource; không đọc hoặc đổi NIC thật |
| Wi-Fi/BT/cellular/RTC/watchdog `present=true` | `unresolved` với `adapter_not_supported` trong phạm vi backend G0.2 |
| Singleton `present=false` | `not_declared`, không làm runtime degraded |

MAC được so sánh theo normalization của loader; các loại selector còn lại tuân theo semantic validation hiện có. Alias trong catalog phải được kiểm theo physical identity, không chỉ theo equality của chuỗi selector.

## 5 Required và quyết định startup

| Tình huống | Quyết định và trạng thái |
| --- | --- |
| Mọi required resource resolved và owner cần thiết khởi tạo thành công | Cho phép commit startup |
| Required unresolved, ambiguity, timeout hoặc owner initialization failure | Startup thất bại; không publish registry đang hoạt động; cleanup tài nguyên đã tạo |
| Optional unresolved hoặc owner initialization failure | Có thể startup Degraded; giữ entry và reason, không cấp chức năng phụ thuộc |
| Physical conflict hoặc report thiếu/thừa entry so với inventory | Reject toàn candidate, bất kể required/optional |
| Tất cả collection port rỗng, peripheral đều absent | Registry rỗng hợp lệ, không tạo worker; vẫn không có control readiness |

Profile lab 1 RS485/1 Ethernet và 3 RS485/4 Ethernet hiện có các singleton absent. Profile 2 RS485/2 Ethernet có 5 peripheral present nhưng optional; runtime G0.2 phải báo Degraded vì các peripheral đó chưa được hỗ trợ, trong khi các bus mock vẫn có thể chạy. Bước 3 trả các reason tương ứng trong ResolutionReport, chưa có runtime aggregate. Không sửa fixture thành absent để che trạng thái.

Runtime aggregate chỉ được là Running khi mọi required owner đã sẵn sàng và không có optional resource được khai báo nhưng unavailable/failed. Nếu required vẫn ổn và một optional resource không dùng được thì là Degraded. Running/Degraded là sức khỏe của lab; không cấp quyền control production.

## 6 Registry immutable và lifetime

Registry chứa profile identity/hash, runtime epoch/generation và toàn bộ entry của inventory. Entry resolved giữ binding; entry optional unresolved giữ declaration và lý do ban đầu, không bị xóa. Resolution trong registry là kết quả tại startup; availability/health mới nằm ở status snapshot riêng.

Builder kiểm sự đầy đủ, uniqueness và required/conflict trước khi trả candidate immutable. Bootstrap chuẩn bị owner và worker trong phạm vi riêng; chỉ publish registry cùng initial status sau khi các required owner đã khởi tạo và có tiến độ đầu tiên trong startup deadline. Chưa commit thì không có current registry cho consumer bên ngoài; lỗi khởi tạo required phải rollback phần đã tạo. Thread/handle không được đưa vào snapshot.

Bước 4 có builder/store. Bước 5 LabRuntime đã kiểm required owner/worker và probe đầu tiên trước khi publish Running/Degraded; monitor chưa được chạy trước commit. Optional đang Starting không chặn required startup, nhưng làm Degraded cho tới khi đủ health hoặc bị đánh lỗi. Main chưa gọi engine; các view Created/Starting thuần dữ liệu trong unit test bước 4 không thay startup commit thực tế này.

Consumer nhận view sở hữu lifetime, ví dụ `shared_ptr<const HardwareRegistry>` hoặc cơ chế tương đương. Không giữ reference/string_view/pointer trỏ vào bộ nhớ mutable của builder, loader hoặc owner. Không được giữ mutable alias rồi sửa object sau khi publish. Snapshot cũ còn đọc an toàn sau khi runtime stop; đọc được metadata không cho phép sử dụng resource đã đóng.

Registry và status được truy vấn qua một envelope immutable chứa registry reference và status reference có cùng epoch/generation. Publisher thay envelope nguyên khối; consumer không tự ghép hai lần đọc có thể khác phiên. Generation mismatch phải bị reject. Status snapshot cũ là lịch sử tại thời điểm lấy, consumer phải xét age/lifecycle trước khi dùng.

Runtime sở hữu collection RS485 owner, mỗi physical bus đúng một owner/context; scan, protocol và consumer dùng cùng owner đó. Ethernet lab chỉ có binding/status mô phỏng, không cần tạo polling worker RS485 cho NIC. Trong production, net-agent thay đổi policy mạng; các module khác không tự sửa route/firewall hoặc IPsec.

Stop chặn công việc mới, yêu cầu worker dừng, join có deadline và giải phóng handle theo RAII. Stop lặp không tạo thêm tác dụng. Không chạy callback ngoài hoặc I/O chậm trong state lock. Không có consumer nào được quyền kéo dài thread/handle chỉ bằng cách giữ registry view.

## 7 Profile hash và phiên bản runtime

| Trường | Quy tắc contract v1 |
| --- | --- |
| `schema_version` | Phiên bản hardware JSON, hiện là 1 |
| `profile_id` và `profile_revision` | Lấy từ inventory đã validate; không tự tăng khi process restart |
| `profile_hash` | SHA-256 trên đúng byte buffer đã được validate, biểu diễn 64 ký tự hex thường; không đọc lại file để lấy hash |
| `runtime_epoch` | ID opaque 128 bit mới cho mỗi lần khởi động process; platform tạo, test dùng provider xác định |
| `registry_generation` | Unsigned 64 bit, bắt đầu 1 trong epoch; G0.2 chỉ publish một topology |
| `status_revision` | Unsigned 64 bit cho toàn status snapshot, bắt đầu 1 lúc publish; tăng khi publish trạng thái mới, gồm heartbeat |

Hash v1 nhận diện đúng artifact cấu hình, không chuẩn hóa JSON. Đổi whitespace hoặc đảo collection có thể đổi hash, nhưng không đổi logical ID-to-selector binding. Hash không là chữ ký hoặc chứng cứ tin cậy của board. Loader/bootstrap phải dùng cùng buffer có giới hạn byte cho validation và hashing để tránh hai phiên bản file khác nhau trong một lần startup; thay đổi source để bổ sung metadata này thuộc kế hoạch triển khai sau bước 2.

Bước 4 thực hiện metadata bằng HardwareConfigLoader::load_profile_text/load_profile_file, trả HardwareProfile immutable và SHA-256 EVP. Epoch dùng LinuxRuntimeEpochProvider đọc OS entropy có deadline/cancellation; backend context ID của catalog không được dùng thay epoch. Lỗi provider không tạo profile/identity hợp lệ.

Epoch do provider OS tạo mà không dùng timestamp/PID làm ID duy nhất. Nếu không tạo được epoch thì startup thất bại. Test epoch xác định không được dùng làm identity production. Revision/generation không wrap; nếu không thể tăng phải fail có reason và dừng, không reuse giá trị.

Khóa tham chiếu runtime là `(runtime_epoch, registry_generation, resource_key)`. Profile hash/revision không đủ để nhận diện một instance đang chạy. Restart không tiếp tục command/lease cũ. Status revision không làm đổi generation. Đổi topology trong phiên chạy hoặc wire contract IPC cần một đợt thiết kế/duyệt riêng.

## 8 Availability và runtime health

Status mỗi resource gồm key, epoch/generation, availability, health, reason, observation time monotonic và last progress time nếu có owner. Trạng thái không được suy từ `present` hoặc resolve outcome.

Không gộp availability với health: một bus còn hiện hữu nhưng worker không tạo được có thể là available/failed; một optional resource chưa resolve là unavailable/not_started với reason cụ thể. Sau stop, metadata binding còn trong registry nhưng health là stopped và không còn quyền I/O. Không dùng health để xóa hoặc thay binding.

| Availability | Ý nghĩa |
| --- | --- |
| `unknown` | Chưa có quan sát phù hợp hoặc quan sát đã hết hạn |
| `available` | Backend hiện xác nhận tài nguyên mô phỏng khả dụng |
| `unavailable` | Backend báo thiếu/lỗi hoặc binding chưa được hỗ trợ |
| `not_applicable` | Peripheral absent; không phải resource đang chờ xuất hiện |

| Health | Ý nghĩa |
| --- | --- |
| `not_started` | Chưa khởi động owner/observer |
| `starting` | Đang khởi tạo, chưa đủ điều kiện chạy |
| `healthy` | Owner/observer có tiến độ thực trong deadline và không có lỗi hiện hành |
| `degraded` | Còn hoạt động nhưng có lỗi hoặc hạn chế đã định danh |
| `failed` | Không cung cấp được chức năng được giao |
| `stopped` | Đã dừng theo lifecycle |
| `not_applicable` | Không khai báo tài nguyên |

Ethernet có link down không đồng nghĩa interface không tồn tại. Lab phải giữ riêng simulated link state `unknown/up/down` và health observer; không đưa link state thành kết quả phát hiện NIC thật. Tương tự, Modbus device timeout về sau thuộc device/protocol health, không tự biến thành physical RS485 missing.

Lifecycle toàn runtime giữ các trạng thái Created, Starting, Running, Degraded, Stopping, Stopped và Failed theo kế hoạch. Lỗi required resource/worker sau startup chuyển sang đường dừng do lỗi: ngừng nhận công việc, cleanup và kết thúc Failed; không tự chuyển sang optional hoặc replay công việc. Optional fault làm Degraded và vô hiệu chức năng phụ thuộc. G0.2 không tự tạo owner thay thế; khởi tạo lại owner lỗi cần restart. Observer còn sống có thể cập nhật phục hồi cùng identity bằng revision mới.

Deadline, heartbeat và age dùng monotonic clock, đơn vị duration phải rõ trong API. Timestamp UTC nếu được bổ sung chỉ là metadata và có quality riêng; không dùng để đo timeout. Monotonic timestamp giữa hai epoch không được so sánh trực tiếp. Nếu consumer không nhận snapshot mới trong health deadline thì phải coi view stale/unknown, không giữ healthy vô thời hạn.

Trần startup/shutdown và heartbeat interval/timeout phải là runtime policy có giới hạn, được ghi giá trị cùng implementation; shutdown lab không vượt 5 giây như gate G0.2. Heartbeat do worker/observer báo sau một vòng xử lý thực, không do thread giám sát phát thay. Registry snapshot không được dùng làm boot-health confirmation OTA.

initial_status giữ resolved resource ở unknown/not_started; healthy cần available và last_progress hợp lệ. Bước 5 worker cập nhật tiến độ sau probe, monitor kiểm heartbeat bằng monotonic clock; status revision không phát heartbeat thay worker. Probe timeout khác heartbeat timeout về RuntimeFailure, cùng giữ detail deadline phù hợp. Store kiểm version/revision và transition terminal; resource_fresh không để snapshot mới che progress cũ.

Policy/runtime queue ở [hướng dẫn lifecycle](../development/runtime-lab-engine.md#5-policy-và-giới-hạn). Queue chỉ chứa health probe, không chứa control intent. Stop bỏ queue, request cancellation và join, không detach thread hoặc replay job. Backend phải hợp tác với deadline/stop token; timeout cleanup được báo riêng, không giả định mọi resource đã được giải phóng.

## 9 Error contract và giới hạn

Mỗi diagnostic có code ổn định, stage, resource key nếu áp dụng, path tới khai báo khi có, và message đã lọc. Stage gồm `validation`, `resolution`, `conflict_check`, `initialization`, `runtime` hoặc `shutdown`. Code chưa thay thế enum/exit code G0.1; mapping CLI lab được chốt khi triển khai CLI.

| Code dự kiến | Trường hợp |
| --- | --- |
| `lab_environment_required` | Yêu cầu run-lab với profile không khai báo lab |
| `adapter_not_supported` | Backend đang chạy không hỗ trợ adapter/resource |
| `resource_not_found` | Catalog không có tài nguyên tương ứng |
| `resource_ambiguous` | Selector khớp nhiều tài nguyên khác nhau |
| `physical_resource_conflict` | Nhiều logical resource cùng giữ một physical resource |
| `resolution_contract_violation` | Report thiếu/thừa/trùng entry hoặc identity không hợp lệ |
| `resource_initialization_failed` | Factory hoặc khởi tạo worker thất bại |
| `resource_deadline_exceeded` | Resolve/start/progress/stop quá deadline tại stage tương ứng |
| `resource_operation_cancelled` | Stop token hủy thao tác tại resolution/initialization; tài nguyên đã giữ phải được thu hồi |
| `resource_unavailable` | Resource đang chạy mất khả dụng |
| `registry_version_mismatch` | Envelope/reference khác epoch hoặc generation |
| `runtime_identity_failed` | Không tạo được epoch hoặc tăng revision/generation |

`startup_allowed` được suy từ toàn report và required/conflict; không cần thêm code tổng quát làm mất nguyên nhân gốc. Cleanup failure là diagnostic bổ sung, không thay lỗi khởi tạo ban đầu. Thứ tự diagnostic ổn định theo resource key, stage và code; không phụ thuộc thứ tự thread hoàn thành.

Giữ giới hạn G0.1: file 1 MiB, tối đa 64 RS485, 64 Ethernet và 32 diagnostic chi tiết. Summary có thể chứa số lỗi tổng/truncated suy từ report; không lưu count độc lập trong config. Report đầy đủ giữ outcome của mọi entry trong inventory để kiểm required/conflict, chỉ diagnostic chi tiết được truncate. Batch bị hủy/quá hạn hoặc input sai bị reject, không trả partial entries cho consumer sử dụng tiếp. Message bước 3 có trần 256 byte và không echo input. Một resource có một status record, metadata reason được giới hạn byte và không nối lịch sử vô hạn. Publisher chỉ giữ current snapshot; queue/consumer phải có giới hạn retention, không tích lũy mọi revision. Worker và queue sẽ có trần cùng implementation, không lấy device/control limit để tự cấp worker/thread.

Resolver/factory phải nhận deadline/cancellation và trả lỗi có kiểm soát; retry tự động mặc định bằng 0 trong lab G0.2. Startup failure cleanup cả các owner khởi tạo trước đó. Lỗi không được kích hoạt default topology, alias khác, mock fallback hoặc shell command. Diagnostic không chép token/private key, raw config, credential hoặc exception text chưa lọc.

## 10 Ma trận nghiệm thu khi triển khai

Các tình huống dưới đây được kiểm theo phạm vi bước 3–6. Đã có resolver/factory, registry/status và runtime startup/heartbeat/queue/cleanup test bằng native thread. Signal/process integration, QEMU/HIL vẫn thuộc phần tiếp theo. Xem [backend](../development/mock-resource-backend.md#7-build-và-kiểm-thử), [registry](../development/hardware-registry.md#7-lỗi-và-kiểm-thử) và [runtime](../development/runtime-lab-engine.md#7-kiểm-thử-và-bàn-giao).

| ID | Scenario | Kết quả bắt buộc |
| --- | --- | --- |
| RR01 | Ba fixture 1/2/3 RS485 và 1/2/4 Ethernet | Cùng binary tạo đúng binding theo ID, số RS485 owner bằng số bus được chấp nhận |
| RR02 | Đảo thứ tự collection, giữ nội dung entry | Binding giữ nguyên; hash có thể đổi do byte buffer đổi |
| RR03 | Hai alias trỏ cùng mock bus, một port optional | Conflict toàn candidate; không publish registry, không có hai owner |
| RR04 | Hai Ethernet logical port trỏ cùng mock NIC | Reject conflict; không tự suy ra WAN/LAN hoặc VLAN |
| RR05 | Required resource bị xóa khỏi catalog | Không startup; reason resource_not_found, không tự tạo tài nguyên thay thế |
| RR06 | Optional resource thiếu hoặc backend chưa hỗ trợ | Entry còn trong registry, unavailable + reason, runtime Degraded |
| RR07 | Peripheral absent | not_declared/not_applicable, không tạo owner hoặc làm degraded |
| RR08 | Adapter Linux trong run-lab hoặc profile production | Từ chối theo môi trường/adapter; không mở field device hoặc đổi mạng |
| RR09 | Selector ambiguous hoặc report thiếu/trùng entry | Reject candidate với code đúng; không chọn kết quả đầu tiên |
| RR10 | Required factory/worker fail sau khi một owner đã tạo | Cleanup toàn startup, không leak thread/handle hoặc publish partial current registry |
| RR11 | Optional factory fail | Owner lỗi được cleanup, required owner tiếp tục; snapshot báo Degraded |
| RR12 | Consumer giữ snapshot rồi runtime stop/hủy builder | Không dangling reference; metadata vẫn đọc được, không giữ transport sống |
| RR13 | Status update và query đồng thời | Snapshot nhất quán, envelope cùng epoch/generation, revision tăng |
| RR14 | Restart với cùng profile; tham chiếu từ epoch cũ | Epoch mới, reference cũ bị reject; không khôi phục command/lease |
| RR15 | Heartbeat đứng, clock UTC đổi, snapshot cũ quá hạn | Dùng monotonic để báo stale/deadline; không báo healthy giả |
| RR16 | Required/optional fault sau Running | Required dừng do lỗi; optional Degraded; topology/generation giữ nguyên |
| RR17 | SIGINT/SIGTERM, stop lặp hoặc startup bị hủy | Cleanup idempotent, không nhận việc mới, thoát trong giới hạn lab 5 giây |
| RR18 | Resolve thành công nhưng factory fail hoặc worker chưa có tiến độ | Không công bố Running/healthy chỉ từ outcome resolved |
| RR19 | Hash, profile metadata, version overflow | Hash đúng buffer đã validate; mismatch/overflow fail có nguyên nhân |
| RR20 | Input/report/fault lớn hoặc nhiều lỗi | Giữ trần bộ nhớ/diagnostic, có báo truncated khi cần, không lộ secret |
| RR21 | Ethernet simulated link down | Giữ identity/interface availability phù hợp và báo link state riêng |
| RR22 | Mọi collection rỗng và singleton absent | Không tạo worker, registry rỗng hợp lệ, readiness control vẫn false |

Mọi output lab phải nêu rõ simulation/provenance; `resources_verified=false` và `ready_for_control=false` luôn giữ trong G0.2. Mock pass không là QEMU/HIL pass, không chứng minh IPsec, OTA A/B, driver hoặc quyền điều khiển thực.

## 11 Component dự kiến triển khai

| Component | Vai trò theo contract | Bước tiếp theo |
| --- | --- | --- |
| `libs/domain/include/sbk_edge/domain/` | Profile/registry/status/version cùng resolution types, implementation pure C++ trong src | Bước 3–4 đã triển khai thư viện |
| `platform/include/sbk_edge/platform/` | Resolver/factory boundary, deadline/cancellation và resource owner contract | Bước 3 đã triển khai |
| `platform/mock/` | Catalog, resolver/factory RS485/Ethernet và fault interface | Bước 3 đã triển khai |
| `libs/config/` | Profile/hash trên buffer đã validate, OpenSSL Crypto | Bước 4 đã triển khai |
| `platform/`, `platform/mock/`, `platform/linux/` | Store/epoch, thread worker/probe, mock observer và Linux signal/output adapters | Bước 3–6 native |
| `apps/runtime/` | Core/facade và main validation/run-lab có duration/signals | Bước 5–6 và P1–P2 native |
| `tests/unit/` và `tests/integration/` | Ma trận RR, CLI lab và regression G0.1 | Theo từng implementation, tổng hợp ở bước 6 |

Public include vẫn là `sbk_edge/<module>/` và namespace `sbk::edge`. Bước 3–6/P1–P2 đã được duyệt và triển khai native; sửa shutdown race P2 cũng có duyệt bổ sung. Xem [nghiệm thu P2](../releases/p2-runtime-cli-native.md); target/HIL vẫn chưa có. Mọi lần triển khai phải cập nhật tài liệu này và hướng dẫn component tương ứng theo mục 11 của AGENTS.md.
