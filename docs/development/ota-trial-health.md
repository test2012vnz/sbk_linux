# OTA U1: health eligibility cho boot trial

## Đã triển khai

`sbk::edge::update` là thư viện C++20 thuần, single owner, noncopyable, không I/O/thread/callback. TrialHealthGate đánh giá một chuỗi health proof và trả waiting/eligible/rejected; không ghi slot, gọi RAUC, xác minh bundle hoặc mark-good. Chưa có update-agent executable/journal/IPC adapter; không nhận U1 là OTA A/B đã chạy.

TrialBinding gồm job ID16 byte, boot ID16 byte, release/hardware/config/data digest32 byte, attempt1–32 và slot label ASCII1–32 ký tự, không slash. Digest config/data là binding catalog do prepare owner tin cậy tạo, cần bao phủ đúng revision/generation/schema của mọi persistent owner; U1 không tự tính hoặc xác minh catalog. Slot chỉ là ID, không filesystem path hoặc hard-code số slot. Tất cả ID/digest phải khác zero. Constructor giữ bản riêng và reject policy/identity/clock sai.

## Clock, proof và policy

ClockPair chứa MONOTONIC/BOOTTIME signed milliseconds0..INT64_MAX/4. Begin là origin boot trial từ owner/journal đáng tin, không reset thành thời điểm restart updater để kéo dài deadline. Hai clock phải cùng boot/namespace đã kiểm ở adapter. U1 không có UTC, không tự đọc namespace hoặc tin timestamp API từ remote.

Mặc định probation5000ms, deadline120000ms, max_age2000ms, max_gap1500ms, suspend5ms, require_time=true. Policy giới hạn probation250..60000ms, deadline1000..86400000ms, age100..30000ms, gap100..age, suspend1..1000ms và deadline≥probation+age. Clock lùi/không hợp lệ hoặc MONOTONIC/BOOTTIME offset lệch fixed begin hơn suspend_ms làm rejected terminal. Deadline equality cũng rejected; proof mới không hồi sinh gate. Không cộng offset từng lần hoặc dùng wall-clock cho deadline.

Proof chứa binding đầy đủ, reporter instance16 byte, graph digest32 byte, sequence>0, sampled_ms monotonic gốc, các check services_healthy/config_current/io_progress/storage_healthy/time_valid. Adapter tương lai chịu trách nhiệm authentic local source và đọc health scope thực, tính graph bao gồm PID/service instance và config/time generation, kiểm capabilities/schema/local I/O/storage. Không nhận một bool trial_candidate tự khai từ Web/Cloud làm proof.

Binding khác, ID sai, sample trước begin/tương lai, age≥max_age, reporter-same sequence không tăng hoặc sampled lùi đều clear stable window và không gia hạn deadline. Proof bị từ chối không cập nhật cursor. Proof có sequence mới nhưng health false có cập nhật cursor trước khi clear, ngăn replay GOOD cũ. Reporter mới có thể sequence1 nhưng buộc window mới; graph đổi cũng vậy. Mọi required check phải true; require_time=false chỉ là deployment policy, không bỏ clock/freshness/binding hoặc yêu cầu verify chữ ký/TLS của backend.

Probation tích lũy từ lúc **nhận** proof good đầu, không lấy thời gian cũ của sample làm số giây đã khỏe. Proof nhận trễ vẫn giữ age gốc. evaluate() kiểm lại clock/deadline/age/gap; evaluate liên tục không tự tạo progress. Healthy gap≥max_gap hoặc sample age≥max_age thu hồi eligibility và buộc full window mới. Eligibility là quyết định tức thời, không sticky certificate; backend phải gọi lại cùng owner với binding/active slot/boot attempt hiện hành ngay trước side effect và journal exactly-once/reconcile riêng.

## Tương thích và kiểm thử

U2.2A thêm valid_until_ms vào assessment: min(job deadline, sampled+max_age, received+max_gap), exclusive và zero khi chưa eligible. Backend window còn cap budget từng call; receipt/ACK không tự gia hạn permit. Field không được ghi vào journal để resume quyền confirm. [Owner và expiry sau I/O](ota-confirmation-owner.md).

U1 không đổi IPC/config/archive schema, không link vào Runtime/Connector, không tạo app payload/update URL hoặc key release. Gate là đầu vào cho U2 UpdateBackend/journal/lab file-slot, chưa là production permission boundary. U2 cần signed manifest admission, maintenance/data binding, một install owner, pre-confirm context check và recovery sau crash. RAUC giữ quyền verify/install/boot integration, app giữ migration/health policy. [RAUC basics](https://rauc.readthedocs.io/en/latest/basic.html), [migration](https://rauc.readthedocs.io/en/latest/advanced.html#application-data-migration).

Build `cmake --build NATIVE_BUILD --target sbk-edge-ota-trial-tests`, test `ctest --test-dir NATIVE_BUILD -R '^OtaTrialHealth' --output-on-failure`. Chín case kiểm từng binding field, stale/duplicate/future, receipt delay, reporter/graph đổi, từng required health check, offset fixed baseline, clock/overflow/deadline và không hồi sinh terminal. CP0 incremental target; CP1 ASan/UBSan cùng subset và ARM64 library build. Actual supervisor→updater boundary/boot backend sẽ kiểm ở U2; U1 không dùng lại QEMU time pass để nhận OTA pass.
