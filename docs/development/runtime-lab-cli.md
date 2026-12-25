# CLI runtime lab và process lifecycle

Ngày cập nhật: 23/11/2026. Phạm vi P2/G0.2 bước 6: CLI development, JSON Lines, duration, SIGINT/SIGTERM, output I/O và regression. Đã hoàn thành native; xem [nghiệm thu P2](../releases/p2-runtime-cli-native.md). Phần sửa shutdown race trong core đã được [duyệt bổ sung](p2-shutdown-race-plan.md).

## 1 Lệnh và tương thích

Chạy từ root repository trong Linux sau build:

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime \
  --run-lab \
  --hardware-config configs/lab/lab-3rs485-4eth.hardware.json \
  --duration-ms 1000
```

Bỏ --duration-ms để chạy tới khi SIGINT/SIGTERM hoặc runtime required fault. Duration là số nguyên thập phân 1..86400000, đơn vị milliseconds; không chấp nhận 0, dấu, phần thập phân, trailing text hoặc overflow. Đồng hồ steady/monotonic bắt đầu tính duration ngay sau startup thành công; startup/cleanup có budget riêng của RuntimePolicy. Không dùng UTC để hết hạn lần chạy.

--validate-hardware giữ JSON configuration-only, --help/--version vẫn là text. Khi stdout hoạt động, các exit code cũ giữ nguyên; T1 bổ sung exit 8 cho lỗi stdout ở mọi nhánh ngoài lab. Validation và run-lab loại trừ nhau; duplicate mode/path/duration, thiếu tham số hoặc duration đi cùng validation là usage error. Help/version được xử lý tại vị trí parser gặp chúng, không khởi động engine. Không hỗ trợ dạng --duration-ms=N trong P2.

Có thể thêm `--profile-256-mib` vào cả validation và run-lab. Cả hai chế độ trả exit 4 khi inventory có trên hai cổng Ethernet. Diagnostic là `hardware_capacity_exceeded` tại `/ethernet_ports`. Run-lab ghi lỗi trong `profile_errors` của dòng `failed` và registry là `null`. Chỉ cho phép khai báo flag một lần.

Chỉ development target định nghĩa SBK_EDGE_ENABLE_LAB_CLI, compile lab_process.cpp và link LabRuntime. Nếu main được compile không có define này, lab handler/help bị loại và --run-lab bị từ chối. Validation-only test executable dùng đúng main nhưng không có lab dependency, không được install và không phải production app. Root production configure vẫn bị chặn bởi gate P1 vì chưa có real backend/bootstrap.

## 2 Flow process

```mermaid
flowchart TD
    A[Parse mode config duration] --> B[Chuẩn bị stdout và signal bridge]
    B --> C[Emit starting]
    C --> D[LabRuntime start với signal stop token]
    D --> E{Startup thành công?}
    E -- Không --> F[Cleanup và failed hoặc stopped nếu signal cancel]
    E -- Có --> G[Emit started với snapshot identity]
    G --> H[Chờ duration signal hoặc required fault]
    H --> I[Stop engine, cancel queue, join và release owner]
    I --> J[Đóng bridge, emit stopped hoặc failed]
    F --> K[Exit code xác định]
    J --> K
```

Process bridge được tạo trước worker/coordinator. Event starting đánh dấu bridge/output đã sẵn sàng, trước khi gọi engine.start; không xác nhận registry đã publish. Engine vẫn dùng cùng loader/hash buffer, backend preparation, required first-progress gate và immutable store của [RuntimeCore](runtime-core-variants.md). Không load file lần hai để tạo metadata CLI.

Required lỗi chặn startup hoặc dừng runtime theo core. Optional chưa có backend làm Degraded, không tự đổi topology. Lab từ chối environment production và không chuyển adapter Linux thành mock. Profile 1/1 và 3/4 đạt Running trong mô phỏng; profile 2/2 có năm peripheral optional chưa hỗ trợ nên Degraded.

## 3 JSON Lines format_version 1

Run-lab dùng một JSON object compact trên mỗi dòng stdout, không in log xen vào. Không có telemetry định kỳ hoặc output mỗi status revision. Bình thường có starting → started → stopped; startup fail có starting → failed; signal tới trước startup commit có thể starting → stopped. OS/runtime failure có thể kết thúc bằng failed. Parser errors xảy ra trước bootstrap vẫn dùng error envelope JSON cũ, không phát starting.

| Nhóm | Contract |
| --- | --- |
| Mọi event | format_version=1, event, mode=lab, scope=runtime_lab, simulated=true, resources_verified=false, ready_for_control=false |
| started và terminal snapshot | lifecycle từ diagnostics; cleanup_complete, failure/cleanup_failure, worker_count/workers_finished, profile_errors và resource_errors |
| profile khi có current view | id, revision, SHA-256 của bytes đã load/validate; không phải trusted board identity hoặc chữ ký |
| registry khi có current view | epoch 16 byte thành 32 hex, generation, status_revision và lifecycle từ cùng immutable envelope |
| port_counts khi có current view | Suy từ danh sách cổng, không lấy từ worker count hoặc model board |
| ports khi có current view | Danh sách RS485/Ethernet từ registry với `kind`, `id`, `required`, `availability` và `health` từ snapshot cùng phiên bản |
| Terminal snapshot | stop_reason, received_signal và exit_code dự kiến trước khi kết thúc output |
| Chưa có current view | `profile`, `registry`, `port_counts` và `ports` là `null` khi có snapshot envelope; event chỉ có base có thể thiếu các trường này |

Diagnostics và current view là hai lần quan sát riêng; top-level lifecycle/counters không tạo một transaction mới cùng registry snapshot. Consumer dùng registry revision/lifecycle cho envelope đó, không suy worker_count là bus đã polling được thiết bị. Terminal sau stop thành công phản ánh cleanup, không là control readback/ACK.

PL10 bổ sung `ports` vào JSON Lines v1. `port_counts` giữ tên và ý nghĩa cũ, được đếm từ cùng các cổng đã đưa vào `ports`. Dùng `id` để nhận diện cổng, thứ tự không thuộc contract. `availability` và `health` giữ trạng thái theo thời điểm snapshot, thiếu quan sát thì `null`; `[]` là view hợp lệ không khai báo cổng RS485/Ethernet. Danh sách không chứa selector, device path hoặc thông tin kết nối. Trình đọc v1 cũ có thể bỏ qua `ports`; không cần migration. Hướng dẫn mở bản chụp trong [Web demo](../../web_ui/README.md).

resource_errors là projection reason từ immutable registry, tối đa 16 entry; resource_error_total cho biết tổng thực. Đây là lỗi resolution, không thay error/failure runtime. Profile diagnostic dùng code/path/message đã redacted từ loader, tối đa 32 item theo loader; path/message giới hạn 256 byte với biên UTF-8 hợp lệ. Không echo raw exception hoặc instance value.

Lỗi setup/exception có thể chỉ cung cấp base event cùng failure/stop_reason/exit_code; consumer không được bắt buộc mọi snapshot field khi snapshot chưa tạo được. Output bị lỗi có thể thiếu/khuyết event cuối; OS process exit status là kết quả cuối cùng.

## 4 Signal bridge và shutdown race

[ProcessSignalBridge](../../platform/linux/include/sbk_edge/platform/linux/process_support.hpp) dùng pthread_sigmask block SIGINT/SIGTERM trên thread khởi tạo, rồi tạo thread sigtimedwait. Worker mới kế thừa mask; nhận signal và gọi stop_source/request_stop xảy ra ở thread thường, không có callback engine trong async handler. Xem [pthread_sigmask](https://man7.org/linux/man-pages/man3/pthread_sigmask.3.html) và [sigtimedwait](https://man7.org/linux/man-pages/man2/sigwaitinfo.2.html).

Signal đầu tiên được giữ làm received_signal; signal lặp được tiêu thụ trong thời gian bridge sống. Wait interval 50 ms; process quan sát terminal/timeout mỗi tối đa 20 ms. finish join waiter, drain pending có giới hạn rồi khôi phục mask gốc trên cùng thread, sau khi runtime workers đã dừng. Không hỗ trợ SIGKILL, không cam kết chống signal flood hoặc signal mới đến sau khi bridge đã đóng.

Hiện app không spawn helper/child. Nếu bổ sung spawn khi bridge/writer đang sống, spawn policy phải xét cả SIGPIPE đang ignore trên toàn process và SIGINT/SIGTERM mask của thread gọi; child kế thừa các trạng thái liên quan qua fork/exec. Thiết lập disposition/mask của child bằng cơ chế spawn phù hợp, không đổi global parent policy trong lúc writer đang hoạt động. Xem [execve](https://man7.org/linux/man-pages/man2/execve.2.html), [sigprocmask](https://man7.org/linux/man-pages/man2/sigprocmask.2.html) và [đối chiếu B7](g0.2-review-a-e.md). Chưa có spawn implementation hoặc test child trong scope hiện tại.

Linux tạm điều chỉnh mask của thread đang sigtimedwait trong kernel. Vì vậy integration kiểm main/worker/coordinator còn block hai signal và cho phép riêng waiter có mask tạm thời khác, cùng kiểm xử lý signal thực tế; xem [do_sigtimedwait của Linux](https://github.com/torvalds/linux/blob/master/kernel/signal.c). Không dùng SigBlk của waiter để kết luận có async handler.

P2 integration phát hiện stop tới giữa loop stop check và health observation có thể làm core báo worker_failed cho worker đã Stopped hợp lệ. Core hiện phân loại shutdown/cancellation riêng tại monitor, stopping và terminal publication: chỉ bỏ qua trạng thái stop/cancel hợp lệ khi shutdown đã được yêu cầu; genuine required fault vẫn Failed và giữ primary/cleanup failure. Regression worker double phát stop ngay trong observation, kiểm cả clean stop lẫn genuine resource fault.

## 5 Output I/O và exit code

[BoundedStdout](../../platform/linux/src/process_support.cpp) là single writer cho stdout. Nó tạm đặt O_NONBLOCK, ignore SIGPIPE, xử lý partial write/EINTR/EAGAIN và poll theo deadline 250 ms cho mỗi payload; finish khôi phục flags/disposition. Lab write_line vẫn giới hạn dòng gồm newline tối đa 64 KiB. Non-lab write_payload giữ nguyên pretty JSON/text và newline của caller, tối đa 2 MiB, không cắt inventory theo giới hạn dòng lab. Bounds của schema (tối đa 64+64 port, chuỗi có giới hạn) và diagnostic đảm bảo payload validation thấp hơn trần này. Không có writer lồng nhau khi main dispatch run-lab hoặc queue output vô hạn. Xem [write](https://man7.org/linux/man-pages/man2/write.2.html) và [poll](https://man7.org/linux/man-pages/man2/poll.2.html) về partial write và readiness.

Deadline này giới hạn chờ trên pipe/socket không blocking; không là bảo đảm hard realtime cho regular-file/storage I/O trong kernel. Đóng reader được nhận biết ở lần write tiếp theo; stdout không là control channel hoặc heartbeat. Khi write lỗi, engine vẫn phải cleanup, không tiếp tục chạy âm thầm vì không ghi được event.

| Exit | Ý nghĩa |
| --- | --- |
| 0 | Duration hoặc SIGINT/SIGTERM dừng sạch; startup bị signal cancel cũng có thể về 0 sau cleanup |
| 2 | Usage/mode/duration không hợp lệ, chưa bootstrap |
| 3 | Input I/O: file thiếu, FIFO hoặc không đọc được |
| 4 | Hardware config invalid/quá lớn/quá phức tạp |
| 5 | Lỗi nội bộ/setup/epoch/signal infrastructure |
| 6 | Startup lab bị từ chối hoặc required resolution/initialization không đạt |
| 7 | Runtime failure hoặc cleanup không hoàn tất; không che bởi output error |
| 8 | Output I/O/setup/restore lỗi; có thể không có final event hợp lệ |

Review R1–R3 giữ format_version/exit contract: file input descriptor-pinned chặn FIFO/special file trước readable open, trailing selector slash bị validation chặn exit 4, hash/provider failure đúng internal_error/exit 5 thay vì profile_failed/exit 4. Linux cần procfs descriptor access, không fallback unsafe. Xem [technical file input/error fixes](file-input-and-review-fixes.md).

Failure output/restore xảy ra sau event cuối có thể làm OS exit status khác exit_code đã ghi trước đó; caller lấy process status làm chuẩn. Normal signal stop không trả 128+signal. Usage/validation stderr logging giữ cơ chế cũ; stdout lab chỉ dùng writer có giới hạn.

S1 của [review lần hai](g0.2-second-review.md) sửa nhánh started-output failure: sau engine.stop phải xét diagnostics, không dùng cleanup thành công làm bằng chứng runtime thành công. Helper nội bộ lab_exit_policy.hpp giữ exit 7 khi runtime đã Failed sau startup, cleanup chưa đủ/có cleanup_failure hoặc đã có exit 7; output failure với runtime sạch trả 8. Startup rejection có cleanup đủ vẫn theo output-error policy 8 khi không thể ghi lỗi. Không đổi JSONL/enum hoặc thêm fault-injection CLI option. Unit matrix không cần ptrace; fault injection trên child riêng được dùng để kiểm lại đường process thật ngoài suite.

S4 dùng lifecycle() trong vòng poll 20 ms. Getter chỉ đọc enum dưới state mutex; diagnostics đầy đủ chỉ lấy khi dựng event/xét kết quả cuối. Đây là quan sát tức thời riêng, không thay immutable registry/status envelope hoặc tạo transaction mới giữa hai view.

## 6 Build, test và giới hạn

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
ctest --preset linux-debug -R runtime-lab-process
```

Lặp full configure/build/CTest với linux-release/linux-asan khi nghiệm thu. [Process tests](../../tests/integration/runtime_lab_test.py) kiểm ba profile, duration, epoch/restart, SIGINT/SIGTERM/startup interruption/repeat, config/required-adapter errors, parser bounds, UTF-8/redaction và stdout closed/full pipe. Guard test dùng main không có lab define. Core regression kiểm fault/cancellation và ownership; không thêm fault-injection option vào executable để làm coverage.

Path exit 7 do genuine core fault đã có unit regression; P2 chưa có process hook để giả lập lỗi thiết bị đang chạy. Đo exit signal trong budget lab 5 giây trên backend mock hợp tác; native pass không chứng minh driver/kernel I/O hoặc timing phần cứng. Không sửa network policy, cài SDK, flash/OTA board, hoặc triển khai Modbus/IEC104/MQTT/control/IPsec/production daemon trong P2.

Sau review R1–R4, process suite có 15 Python case (thêm regular/FIFO replacement và child-private OpenSSL provider failure), validation có 9. Tổng 227/227 CTest pass ba preset; các nhóm Release nonroot pass. Source/checksum/evidence hiện tại ở [nghiệm thu review](../releases/g0.2-review-native.md).
