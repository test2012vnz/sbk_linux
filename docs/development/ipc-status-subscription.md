# Status subscription native — G0.3.4

Phạm vi [G0.3.4 đã duyệt](g0.3.4-status-subscription-plan.md), kế thừa [query transport](ipc-query-transport.md) và [contract v1](../architecture/ipc-contract.md). Native/lab chỉ đọc; không thêm control/config/OTA operation, driver hoặc production gate. Schema/tag/descriptor/golden và dependency pins giữ nguyên.

## Publisher và hai endpoint

`QueryServerOptions.status_enabled` mặc định true. `query.sock` và `status.sock` cùng một `IpcEndpoint` giữ directory descriptor và `.query.lock`; mỗi socket có inode riêng để cleanup. Directory 0700, socket 0600, umask 0177 trước thread như G0.3.3. Client kiểm cả hai pathname; không nhận đường dẫn trong RPC, không bind TCP.

`ReadListeners` giữ ROUTER/PUB và hai stable monitor. Cùng owner thread tạo/encode cache và gửi cả hai kênh. ZAP bind trước listener. Khi stop/reset/exception, yêu cầu đóng cả ROUTER/PUB trước, chờ CLOSED của cả hai trong **một deadline 1000 ms** rồi nhả hai domain. REP dùng chung từ PL06.5 và giữ bound đến khi domain cuối đóng. Vi phạm closure invariant fail closed bằng terminate. Reset đổi server UUID, xóa queue/session/cache và giữ clock baseline. [Technical Manager config IPC](manager-config-ipc.md) mô tả broker chung.

ZAP có hai domain rpc/status. RPC chấp nhận known key để trả FORBIDDEN tại per-request User-Id gate nếu thiếu role; **status domain chỉ handshake thành công cho key có status_reader**, vì PUB không kiểm quyền riêng từng message. Allowlist/key pin không lấy từ body hoặc routing ID. Auth fault giữ REP bound cho đến controller đóng cả listener. Không dùng draft option/NULL fallback hoặc live role revoke.

Capture timer tối đa 5 Hz/200 ms; một cache Snapshot hoặc ViewUnavailable, chung sequence/capture timestamp/known payload với RPC. Query không tự cấp sequence riêng; timestamp và age không reseal khi trả lại cache. Trước commit snapshot, kiểm cả wrapper RPC lớn nhất v1 và status frame gồm prefix. Lỗi projection/budget thành ViewUnavailable/Error, không truncate inventory hoặc giữ sample healthy cũ làm current. PUB gửi một frame exact prefix gồm NUL, HWM 2, nonblocking, linger 0; send accepted không phải ACK/delivery. Sequence tiến cả khi send drop/EAGAIN.

`status.subscribe` chỉ được chọn khi publisher bật và peer nhận đủ fixed feed budget **256 KiB**. Feed chung không encode theo từng reader: offer nhỏ hơn vẫn có thể query, nhưng không chọn optional status.subscribe; nếu required thì UNSUPPORTED_FEATURE. Client subscription cũng từ chối Hello chọn feed budget nhỏ hơn baseline. RPC frame limits còn chọn minimum theo codec. Base feed wire 1.0/profile không chạy theo RPC minor.

## Consumer API và ownership

`QueryClientOptions.status_subscription` mặc định false, giữ query-only API cũ. Bật true tạo SUB/auth/exact binary filter/connect **trước** Hello/GetSnapshot. Owner thread hiện có giữ cả SUB và DEALER; không có thread callback nhận mutable Runtime state. Subscriber vẫn được poll trong khi chờ RPC/backoff.

`QueryClient::view()` trả `ConsumerView` gồm state, shared_ptr<const Message> và evaluated_ns. Sample chỉ có khi Synced/fresh ở thời điểm đánh giá. `usable(ResourceKey)` dùng kiểm quality/age/progress/membership của codec, không cấp ready_for_control. Caller phải lấy view mới trước mỗi lần sử dụng; giữ pointer không gia hạn freshness. Terminal snapshot có thể đọc như history khi stream còn synced nhưng resource không usable. `status_metrics()` chỉ có counters/flags/budget/buffer count, không key/raw payload.

Getter lấy OS clock **ngoài state lock**, sau đó pin immutable state. ClockGuard thread-safe, source sample phải hỗ trợ concurrent call. Nếu owner đã admit event mới hơn timestamp mà getter vừa lấy, getter trả tạm không có current; không latch resync nhầm do hai thread lấy mẫu theo thứ tự khác nhau. Clock unavailable/discontinuity/identity mismatch thật vẫn latch, getter vô hiệu ngay và owner đóng consumer; không reset baseline chỉ bằng Hello.

State machine thuần `transport/status_state.*` chỉ làm admission/cursor/time với input đã có auth/correlation; không tự cấp quyền hoặc truy cập OS. Các trạng thái:

| State | Ý nghĩa và current |
| --- | --- |
| Disconnected | Chưa bootstrap, transport mất hoặc owner dừng; không current |
| Bootstrapping | Hello hợp lệ, đang lấy base snapshot; không current |
| Synced | Base đã xác minh, cursor liên tục, clock/freshness hợp lệ; quality từng resource vẫn cần kiểm |
| Desynced | Gap, silence, stale hoặc lỗi admission/resync; không công bố current |
| NoView | Producer báo không có DTO an toàn; phải GetSnapshot trước khi dùng view trở lại |

Bootstrap/resync buffer chỉ giữ một event mới nhất, timestamp nhận ban đầu được giữ khi reconcile. Event bằng/cũ hơn cursor bị bỏ và không refresh liveness; cùng cursor đổi known payload/capture time là lỗi. RPC cũ sau event mới không kéo cursor lùi. Gap cần snapshot; đổi boot/server/epoch/generation/profile cần Hello/bootstrap lại. Không so cursor giữa hai server instance.

G0.3.5 R2 kiểm envelope/clock/server rồi bỏ RPC older-cursor trước freshness/view của candidate thay thế, để stale reply cũ không làm mất current mới. R3 xử lý mất binding ở cả public và automatic RPC trước trả kết quả; public snapshot VIEW_UNAVAILABLE chuyển NoView, còn VIEW_CHANGED do expected_view riêng của request không phá stream đang hợp lệ. Fatal protocol/clock kết thúc owner có failed flag; clean stop vẫn phân biệt riêng. Các regression trực tiếp này đạt trong nhóm 9/9 CP0.

O2 dùng candidate nội bộ dạng incoming Message hoặc shared_ptr<const Message>: event mới chỉ cấp shared ownership khi cần giữ; buffered event được promote bằng pointer, tránh deep-copy DTO và giữ received_ns gốc. Lifetime/reorder/silence cases cùng CP3 Debug/Release/ASan/TSan đã đạt theo [báo cáo G0.3](../releases/g0.3-native.md), không nhận tỷ lệ giảm CPU chưa đo.

Idle/receive/send/admission/getter kiểm clock/age; effective snapshot age tối đa 1000 ms. Silence >1500 ms làm Desynced. RPC periodic mỗi 1000 ms bắt cả mất event cuối; **RPC success không reset PUB silence timer**. Sau silence, snapshot RPC đơn độc không làm current trở lại; cần progress PUB phù hợp và base resync. NoView không được đổi thành snapshot rỗng khỏe mạnh.

Một auto resync in-flight, backoff lỗi 1000/2000/4000/5000 ms + jitter 0..100 ms, tổng không quá 5000 ms; NoView hợp lệ probe lại mỗi giây. Jitter không là credential. Public mailbox tối đa 4 context gồm active; subscription giữ một slot cho resync, public query admission còn 3. Public query ở chế độ này dùng wire deadline không quá 500 ms hoặc mốc resync tiếp theo, nên có thể timeout sớm hơn upper deadline caller; không kéo dài absolute deadline hoặc replay request cũ. Query-only mode vẫn cho deadline tối đa 5 s và retry hai attempt như G0.3.3.

Malformed multipart drain hữu hạn như query; mất framing không phục hồi được thì client đóng owner/socket và hủy mailbox, cần instance mới. Không tiếp tục dùng stream mất framing. Consumer stop/lỗi không gọi Runtime.stop.

## Quota và đo đạc

Transport server/client dùng **process ledger chung** 2 MiB, reserve control 16 KiB; `ByteBudget` dùng atomic admission để nhiều owner không cộng thành nhiều quota 2 MiB riêng. Fixture có thể dùng ledger riêng để đo một scenario. Credit cấp trước allocation/receive, sống đến sau giải phóng buffer. Hết receive credit thì nhường cho send/expiry hoặc chờ hữu hạn, không giữ thêm frame rồi mới kiểm quota. Request không có credit trả BUSY. Metrics encoded_live/peak là process total **ở lần owner báo cáo gần nhất**, có thể bao gồm IPC owner khác trong cùng process. Sau khi owner dừng, metrics đó không tiếp tục cập nhật; kiểm hết buffer phải join cả server/client rồi đọc ledger thật, không suy từ bản metrics đã đóng băng của riêng server.

SUB HWM 2 và bounded batch 16/frame size 256 KiB; RPC dùng cùng ledger, incoming/drain scratch có credit. Decoded DTO/Protobuf, retained view của caller, routing/session metadata, allocator và queue/kernel/crypto libzmq nằm ngoài encoded quota; không nhận hard total RSS bound từ HWM/quota này. CURVE MAXMSGSIZE vẫn plaintext cap +33, codec giữ cap plaintext.

### Status trên profile 256 MiB

Khi Runtime dùng `ResourceProfile::low_memory_256_mib`, server không tạo `status.sock` và không dựng buffer cho event PUB. Hello từ client yêu cầu status stream nhận `unsupported_feature`. Composition của profile này đọc snapshot theo chu kỳ qua RPC, giữ deadline và backoff khi mất kết nối. Caller phải áp freshness và quality của từng snapshot. [Technical Runtime query](ipc-query-transport.md#profile-256-mib).

## Lab và checkpoint

`sbk-edge-ipc-lab serve` bây giờ có hai endpoint. Consumer tương tác: `watch ENDPOINT_DIR KEY_DIR allowed`; stdin `stats`, `clock-fault`, `quit`. JSONL chỉ có metadata/state/quality/counters. Key vẫn được tạo ở directory tạm ngoài repo bằng `keys KEY_DIR`; credential lab không dùng cho sản phẩm. `query` và CLI `sbk-edge-runtime` cũ được giữ, lab mới không có install production.

Pure tests dùng thời gian giả lập cho gap/duplicates/late RPC/silence/identity/age/backoff. Native tests dùng LabRuntime cho auth, bootstrap/late/restart, reset hai listener, clock/stop/churn. Negative PUB auth kiểm monitor HANDSHAKE_FAILED_AUTH/status 400 cho key lạ hoặc thiếu role, failure event cho sai pin, đồng thời có positive frame của reader hợp lệ; không chỉ dựa vào chờ không nhận frame. `ScriptedFeed` là producer tổng hợp xác thực để giữ RPC sống trong khi dừng PUB hoặc chèn gap; không là bằng chứng worker/target. Full-size PUB pressure dùng một field metadata unknown để đạt 256 KiB, đo riêng libzmq/app budget và FD/RSS với 8 subscriber không đọc, 1/2 principal. Không tạo inventory giả lớn hơn schema vào Runtime API.

CP0 incremental/focused; CP1 component/process; CP2 một lượt Debug đầy đủ, Release nonroot và sanitizer subset liên quan. Build G0.3.4 riêng khi đổi cache sang Linux persistent, tránh reuse CMakeCache có source directory khác. Giới hạn GCC upstream UBSan/Protobuf ABI theo codec vẫn áp dụng. Kết quả thực, hash và phần chưa kiểm chứng ghi ở [báo cáo G0.3.4](../releases/g0.3.4-status-native.md) và [SESSION](../../SESSION.md); CP3 toàn G0.3, QEMU/board/HIL, production isolation/ACL/key provisioning và OTA vẫn là gate sau.
