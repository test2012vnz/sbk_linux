# Runtime lifecycle lab

Ngày cập nhật: 23/11/2026. Phạm vi: engine G0.2 bước 5, P1 core/facade và P2/bước 6 process integration. Executable development đã có validation và runtime lab; xem [CLI/duration/signals](runtime-lab-cli.md) cho wire/exit contract. Tài liệu này tập trung lifecycle/worker mô phỏng.

LabRuntime hiện là facade tạo dependency lab; RuntimeCore nối loader/profile hash, backend preparation, epoch provider và registry store của bước 3–4 thành một vòng đời. Engine không mở field device, sửa network policy hoặc phát lệnh Modbus/IEC104/control. Diagnostics luôn có simulated=true, resources_verified=false và ready_for_control=false. Xem [RuntimeCore và build variant](runtime-core-variants.md) cho interface và dependency đã tách trong P1.

## 1 Component và API

| Component | Interface |
| --- | --- |
| [LabRuntime](../../apps/runtime/include/sbk_edge/runtime/lab_runtime.hpp) | start(path), start_profile(profile), request_stop, stop, view, diagnostics, request_probe |
| [RuntimeCore](../../apps/runtime/include/sbk_edge/runtime/runtime_core.hpp) | Điều phối lifecycle chung; RuntimeBackend preparation, epoch/worker dependency được inject |
| [Resource worker](../../platform/include/sbk_edge/platform/resource_worker.hpp) | ResourceProbe, ResourceWorker/Factory, WorkerPolicy và WorkerObservation |
| [Mock resource probe](../../platform/mock/include/sbk_edge/platform/mock/mock_resource_backend.hpp) | MockResourceProbe kiểm catalog context, owner active, identity, availability và simulated link |
| [Runtime unit test](../../tests/unit/runtime/lab_runtime_test.cpp) | Startup gate, fault/deadline/cancellation, heartbeat, queue và lifecycle |

Hai target `sbk::edge::runtime_core` và `sbk::edge::lab_runtime` là STATIC; public include `sbk_edge/runtime/`. Lab target chỉ có trong variant development, link core cùng mock/Linux epoch. Core không link backend cụ thể. Platform cung cấp ThreadResourceWorkerFactory với Threads; không có dependency bên thứ ba mới. P2 đã nối main development vào facade lab; core vẫn không link backend cụ thể. [Registry/status/store](hardware-registry.md) giữ contract lab-only và schema/fixture cũ.

Engine mặc định dùng catalog model từ inventory, MockResourceFactory/Probe, ThreadResourceWorkerFactory và LinuxRuntimeEpochProvider. Dependency injection chỉ dùng backend tin cậy hoặc test khai báo; không tải plugin/lệnh shell từ config, không fallback adapter thật sang mock.

## 2 Startup và publication gate

Một instance chỉ nhận một lần start. Executable bước 6 sẽ tạo một instance cho vòng đời process; test có thể dùng instance mới để mô hình hóa lần khởi động độc lập với epoch mới. Không có hot-reload hoặc replay queue từ instance cũ.

Startup thực hiện:

1. Kiểm policy và cancellation, nạp profile immutable/hash hoặc nhận profile đã validate.
2. Chặn profile không có environment lab, resolve catalog và kiểm report/required/conflict.
3. Tạo epoch và registry candidate private, kiểm worker budget.
4. Acquire owner rồi tạo worker/observer theo các binding resolved. Mỗi physical RS485 có đúng một context; Ethernet dùng context observer health, không có polling serial trên NIC.
5. Chờ mọi required worker hoàn tất probe đầu tiên thành công. Optional chưa có progress không giữ startup barrier; trạng thái chưa sẵn sàng của nó làm runtime Degraded.
6. Tạo monitor trước commit, publish registry cùng initial status nguyên khối, sau đó cho monitor chạy.

Trước commit, view() trả null. Required init/probe lỗi, report conflict, epoch lỗi hoặc startup timeout phải hủy công việc và cleanup mọi owner/thread đã tạo. Không publish partial topology hoặc thay required port bằng default.

Optional factory/init/probe lỗi giữ nguyên entry/binding trong registry, có reason trong status và tắt context phụ thuộc. Worker lỗi không được tạo lại tự động. Optional đang Starting có thể trở thành healthy sau probe đầu tiên trên cùng owner và làm Degraded → Running; sau fault đã latch thì cần instance/process mới.

### Admission của profile 256 MiB

`RuntimePolicy::hardware_capacity` nhận `config::HardwareCapacityProfile::low_memory_256_mib`. Composition lab chọn bằng `--profile-256-mib` trong chế độ `--run-lab`. Cả `start(path)` và `start_profile(profile)` kiểm cùng policy ở ranh giới trước `RuntimeBackend::prepare`. Profile vượt hai cổng trả `profile_failed` và diagnostic `hardware_capacity_exceeded`. Startup kết thúc trước bước resolve, mở tài nguyên hoặc publish registry.

Lựa chọn này xử lý inventory phần cứng. Composition IPC chọn profile IPC 256 MiB qua API của nó. [Hardware config](hardware-config-v1.md#profile-phần-cứng-256-mib).

## 3 Lifecycle và status

| Lifecycle | Hành vi |
| --- | --- |
| Created | Chưa start; không có view hoặc resource owner |
| Starting | Đang chuẩn bị private topology/context; chỉ diagnostics thấy tiến độ nội bộ |
| Running | Required và các resource được khai báo đều healthy trong phạm vi mô phỏng |
| Degraded | Required healthy, optional unavailable/starting/failed; không sửa topology |
| Stopping | Ngừng nhận probe mới, hủy queue, request stop và join worker |
| Stopped | Dừng bình thường hoặc startup bị hủy, cleanup hoàn tất |
| Failed | Lỗi required, publication hoặc shutdown; không tự trở về Running |

Một coordinator là owner của status publication. Worker chỉ báo observation có key, thời điểm/progress, reason và thống kê bounded. Coordinator tạo StatusUpdate rồi publish envelope với revision hiện tại; generation/topology không đổi. Stage 4 kiểm payload/version và timestamp trước commit.

Profile 1 RS485/1 Ethernet và 3 RS485/4 Ethernet có singleton absent, có thể Running khi các context đạt gate. Profile 2 RS485/2 Ethernet có năm peripheral present nhưng chưa có backend, nên Degraded; bốn context mock vẫn hoạt động. Ethernet link down được giữ riêng với interface availability và observer health; Running ở lab không là chứng cứ WAN/IPsec kết nối được.

Diagnostics chụp lifecycle, lỗi và kết quả cleanup dưới cùng state lock. Khi dừng sau commit, coordinator hoàn tất publication terminal qua store hoặc đóng store nếu publication lỗi. Sau đó, nó cập nhật lifecycle terminal, `failure`, `cleanup_failure`, `cleanup_complete` và cờ hoàn tất trong cùng critical section trước khi đánh thức waiter. Vì vậy, snapshot diagnostics có lifecycle `failed` đã chứa lý do lỗi. Thống kê từng worker được thu ở bước riêng sau khi chụp state. Consumer dùng view() cho registry/status nhất quán, xét lifecycle/epoch/generation và freshness. View pinned không giữ lease hoặc thread sống.

## 4 Probe queue và heartbeat

Queue chỉ chứa deadline của yêu cầu health probe, không có control command hoặc payload giao thức. request_probe trả accepted/full/stopped/expired. Accepted không khẳng định probe đã chạy hoặc thiết bị đã áp dụng lệnh. Counter completed/discarded là thống kê cộng dồn có saturation, không là command ID/ACK.

Mỗi context có queue FIFO giới hạn. Periodic probe không được enqueue vô hạn; worker tự lập lịch lại sau lần xử lý thực. Khi lấy một job, deadline thực là min(deadline của job, now + probe_timeout). Job đã hết hạn bị bỏ trước thực thi; queue đầy trả full; stop bỏ các job còn chờ và không replay sau reconnect/restart.

Expiry hiện được prune từ head FIFO, không phải quét deadline toàn queue. Nếu caller gửi deadline không tăng dần, job expired phía sau có thể còn chiếm capacity tới khi đến head hoặc cleanup; nó vẫn bị bỏ trước dispatch. Không có cam kết EDF hoặc loại expired ngay lúc đồng hồ qua deadline.

Worker chỉ cập nhật last_progress/completed sau probe thực sự trả về; lỗi probe vẫn là một vòng xử lý hoàn tất nhưng health không healthy. Coordinator không phát heartbeat thay worker. Probe timeout được báo worker_failed với detail deadline; heartbeat_expired dành cho trường hợp monitor thấy thiếu tiến độ theo heartbeat budget. Worker chưa từng có progress được kiểm từ thời điểm observation ban đầu.

Worker finish hiện chuyển health về Stopped và giữ reason, đồng thời finished true. Vì vậy worker đã dừng có reason lỗi không đồng nghĩa dừng sạch; core latch reason và phân loại runtime failure. Failed trước finish có thể được quan sát giữa hai lần lock, không phải store luôn vô hình. Không thay đổi semantics này trong lượt đối chiếu A–E.

S2 của [review lần hai](g0.2-second-review.md) giữ genuine ProbeResult khi cancellation chồng ngay đường return: explicit error khác cancelled hoặc unavailable không kèm error vẫn được lưu. Cancellation thuần hoặc success bị hủy tại checkpoint đó không tạo thêm progress/completed. Khi không cancellation, policy timeout/deadline giữ nguyên. finish chuyển health về Stopped nhưng giữ reason, để core phân biệt fault thật với clean stop; optional fault cũng giữ reason theo logical ID. Regression dùng ResourceProbe có semaphore/stop source và ThreadResourceWorker thật, không thay worker bằng double.

Lỗi required sau commit đưa runtime qua đường dừng do lỗi, giải phóng tất cả owner và kết thúc Failed. Optional fault làm Degraded, request stop/join context lỗi và giữ reason theo ID. Probe/observer mặc định đọc model/capability trong catalog, không giả lập phản hồi thiết bị Modbus.

## 5 Policy và giới hạn

| Policy | Mặc định | Giới hạn |
| --- | ---: | --- |
| worker interval | 100 ms | 1–1000 ms |
| probe timeout | 200 ms | 1–2000 ms |
| queue capacity mỗi context | 16 | 1–64 |
| startup timeout | 2000 ms | 1–5000 ms |
| heartbeat timeout | 600 ms | Lớn hơn tổng worker interval + probe timeout, tối đa 5000 ms |
| monitor interval | 20 ms | 1–100 ms và nhỏ hơn heartbeat timeout |
| shutdown timeout | 2000 ms | 1–5000 ms |
| max worker/observer contexts | 128 | 1–128 |

Budget là giới hạn lab; số context thực suy từ inventory đã resolve, không là số cổng hard-code. Mỗi RS485 worker và Ethernet observer có một thread; tối đa 64+64 binding theo schema v1, không chứng minh board chịu được tải đó. Khởi tạo thread thất bại là lỗi startup/optional tương ứng và phải cleanup.

Policy sai bị reject trước acquire. Deadline dùng steady clock; không dùng UTC hoặc timestamp/PID làm identity. Không có migration persistent/config/schema trong bước này.

T5 yêu cầu heartbeat_timeout > worker.interval + worker.probe_timeout, sau khi kiểm bounds hai số hạng. Bằng tổng hoặc nhỏ hơn trả invalid_policy trước ownership; default 100/200/600 ms giữ nguyên. Khi chọn policy cần thêm scheduling margin theo tải, không coi đây là hard realtime. Regression slow-healthy dùng probe 700 ms trong deadline 1000 ms, interval 20 ms và heartbeat 1200 ms. Heartbeat fault dùng probe test cố ý vượt deadline nhưng vẫn tôn trọng cancellation; không dùng policy sai hoặc heartbeat giả để tạo test stall.

T3 giữ genuine required fault ở startup dù cancellation đến sau: lỗi acquire, worker creation/start, first-progress và lỗi trả về trong cleanup không bị thay bằng cancelled. Cancel thuần vẫn Stopped khi cleanup đủ; optional fault không tự trở thành fatal. Startup chưa commit không có published view. Chi tiết ưu tiên lỗi tại [RuntimeCore](runtime-core-variants.md).

## 6 Stop và cleanup

request_stop() gửi cancellation và đánh thức các vòng chờ. stop() có thể gọi lặp hoặc đồng thời; nó chờ startup/coordinator kết thúc và join một lần. Stop trước start kết thúc instance; start sau đó bị reject. External stop token từ start tiếp tục yêu cầu dừng khi đã Running.

Diagnostics của instance có shortcut created → stopped hoặc starting → stopped khi chưa commit và cleanup đủ; khi đó view() vẫn rỗng. lifecycle_transition_allowed là bảng cho các status đã publish trong store, không áp cho shortcut không có view. Consumer IPC phải phân biệt scope này; không nới bảng published transition để bỏ stopping/cleanup gate.

request_stop dành cho thread thông thường, không có contract async-signal-safe. P2 dùng ProcessSignalBridge/sigtimedwait để chuyển signal sang thread context trước khi gọi engine, không gọi trực tiếp từ POSIX signal handler.

Worker không thực hiện probe hoặc release owner trong state lock. Probe adapter phải tôn trọng deadline và cancellation, không gọi start/stop/join của chính engine từ callback; nếu cần yêu cầu dừng thì dùng request_stop. Các probe mock/fault trong repo đều có thể hủy, kể cả khi đang chờ.

Stop dùng chung shutdown deadline cho toàn collection, không cấp 5 giây riêng cho từng worker. Worker lỗi đã kết thúc được join và release lease. Không detach thread có thể còn truy cập owner. Nếu backend vi phạm contract và không dừng được, cleanup_complete phải false và cleanup_failure được báo riêng; không báo Stopped hoặc giả định resource đã thu hồi. Destructor vẫn phải giữ lifetime tới khi thread kết thúc. Gate 5 giây được kiểm trên backend lab hợp tác, không là hard realtime guarantee cho driver/kernel I/O chưa tích hợp.

Lỗi startup/worker đầu tiên giữ trong failure; cleanup failure không thay nguyên nhân ban đầu. Collection worker đã ngừng thay đổi khi vào cleanup nên runtime không cấp phát bản sao collection trên đường thu hồi tài nguyên. Terminal status được publish sau cleanup khi có thể; trường hợp startup chưa commit thì không tạo view chỉ để báo đã chạy. Stats/context metadata giữ bounded tới khi engine bị hủy, không có history queue vô hạn.

## 7 Kiểm thử và bàn giao

Chạy trên Linux/WSL2 từ root:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
./build/linux-debug/tests/sbk-edge-runtime-tests
```

Lặp configure/build/CTest với linux-release và linux-asan. Test dùng fault dependency có khai báo, real worker thread và clock monotonic; deadline/cancellation có thể hủy các wait. Thêm 37 test, tổng 203/203 CTest pass trên cả ba preset; ba profile Release còn pass bằng UID 65534. Xem [nghiệm thu bước 5](../releases/g0.2-step5-native.md). Tại mốc bước 5 chưa có process runner; P2 đã triển khai CLI/signals. QEMU/HIL, field timing và controller production vẫn chưa có.

Sau P1 tách core/facade, bộ hiện tại đạt 215/215 CTest trên cả ba preset; ba profile lab và 11 core tests pass Release UID 65534. P1 sửa race giữa stop check và worker cancellation observation ở startup, có regression đồng bộ tường minh. API lab/schema/fixture/readiness giữ nguyên; xem [technical core/variant](runtime-core-variants.md) và [nghiệm thu P1](../releases/p1-runtime-core-native.md).

P2/G0.2 bước 6 đã nối executable qua [CLI/process adapter](runtime-lab-cli.md). Sau duyệt bổ sung, core phân biệt clean shutdown/cancellation với genuine required fault khi stop đến trong monitor observation, tại stopping và terminal publication; không đổi API hoặc schema. Hai regression xác định cùng 13 process case đưa tổng mốc P2 lên 218/218 CTest trên ba preset. Xem [nghiệm thu P2](../releases/p2-runtime-cli-native.md); số 203/215 phía trên thuộc mốc bước 5/P1.

Review R4 bỏ copy WorkerRecord vector ở first-progress/collect sau khi collection đã frozen; diagnostics có thể trùng startup vẫn dùng snapshot dưới lock. Không đổi lifecycle, deadline hoặc fault semantics. Mốc R1–R4 đạt 227/227 ba preset, xem [technical review fixes](file-input-and-review-fixes.md) và [nghiệm thu review](../releases/g0.2-review-native.md).

S4 thêm lifecycle() cho quan sát enum nhẹ khi start/stop đồng thời. collect dùng lower_bound theo ResourceKey trên status vector có thứ tự từ immutable registry; kiểm lại key trước khi dùng. Không dùng vị trí JSON làm identity; regression có đảo thứ tự cả hai collection và optional resource không resolve. Diagnostics API/copy trong startup vẫn giữ nguyên.

S1–S4 đạt 252/252 CTest Debug/Release/ASan tại [nghiệm thu lần hai](../releases/g0.2-second-review-native.md). T1–T8 hiện đạt 280/280 ba preset và 159/159 TSan tại [nghiệm thu lần ba](../releases/g0.2-third-review-native.md). Các số 203/215/218/227/252 thuộc các snapshot trước.
