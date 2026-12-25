# Contract IPC chỉ đọc và threat model

Phiên bản thiết kế 1.3, cập nhật 24/11/2026, kế thừa G0.3.1/[review](../development/ipc-contract-review.md), [A auth spike](../releases/g0.3.2a-zap-spike-native.md) và [mở rộng service/OTA](service-evolution-ota.md). Schema/codec, [query](../development/ipc-query-transport.md) và [PUB/subscription](../development/ipc-status-subscription.md) đã chốt [CP3 G0.3 native](../releases/g0.3-native.md), gồm sửa R1–R6/O1–O2. Báo cáo đối chiếu scenario thực với giới hạn thiết kế. Chưa có security implementation sản phẩm hoặc hard process budget được chứng nhận; wire source 1.0 đã khóa baseline, chưa phát hành/deploy.

Phạm vi là Runtime lab và consumer local đọc trạng thái. V1 chỉ có Hello, GetSnapshot, GetServiceStatus và status feed. Không có command, config write, scan, request_probe, OTA hoặc network operation. Danh tính peer không được cấp quyền điều khiển vì có thể đọc status. Domain/core vẫn độc lập ZeroMQ/Protobuf và Runtime giữ duy nhất ownership thiết bị.

## 1 Nguồn dữ liệu và ownership

IPC adapter lấy một `RuntimeCore::view()` rồi giữ shared immutable `HardwareViewEnvelope` qua toàn bộ capture/encode. Registry/status phải cùng epoch/generation từ envelope đó; không gọi hai nguồn rồi ghép, không giữ mutable pointer, không lấy logical ID từ vị trí collection. Encode/send nằm ngoài state lock, không gọi probe hoặc mở transport thiết bị.

`RuntimeCore::diagnostics()` dùng riêng cho GetServiceStatus. Instance phase của diagnostics không phải lifecycle của published view: Created/Starting/Stopped trước commit có thể chưa có view. GetServiceStatus và GetSnapshot là hai phép quan sát khác nhau, không hứa atomic transaction giữa chúng. `view()==nullptr` trả VIEW_UNAVAILABLE, không tạo registry rỗng/healthy để thay thế.

Một process có một ZeroMQ context. Thread IPC sở hữu các socket ROUTER/PUB hoặc DEALER/SUB của process; thread ZAP sở hữu REP riêng trong cùng context. Core/coordinator/worker không sử dụng socket này. IPC stop, lỗi peer hoặc mất consumer không gọi Runtime stop; composition root phải khai báo riêng nếu ứng dụng tương lai bắt buộc IPC để startup. V1 không đổi lifecycle/readiness của engine chỉ vì socket đã kết nối.

## 2 Endpoint và bind owner

Runtime bind hai pathname endpoint local: `/run/sbk-edge/runtime/query.sock` và `/run/sbk-edge/runtime/status.sock`. Lab dùng hai basename này trong thư mục tạm riêng do harness tạo; đường dẫn đầy đủ lấy từ bootstrap tin cậy. V1 không nhận TCP, abstract socket, wildcard hoặc endpoint được gửi trong payload. Pathname tối đa 100 byte UTF-8, absolute/canonical, không NUL; parent phải tồn tại và có owner/mode đúng.

Trước bind, bootstrap giữ exclusive process lock trong directory do Runtime sở hữu. Supervisor và lock phải bảo đảm single instance, không dựa vào bind để phát hiện owner thứ hai: ZeroMQ pathname IPC có thể thay binding hiện có. Chỉ inspect/cleanup endpoint cũ sau khi đã có lock và kiểm loại/owner; không unlink tùy ý theo PID hoặc chuỗi từ client. Tham chiếu [ZeroMQ IPC](https://zeromq.github.io/libzmq/zmq_ipc.html).

Production layout dự kiến: directory Runtime mode 0710, owner service Runtime, group reader được supervisor quản lý; socket mode 0660, peer không có quyền ghi directory. Lab directory/khóa riêng mode 0700/0600 dưới UID thử, không chmod rộng `/run`, `/tmp` hoặc directory của người dùng. Dùng umask an toàn trước bind và xác minh mode trước công bố endpoint. User/root hoặc process cùng UID có thể phá lock/key; đó không phải boundary mà pathname hay CURVE giải quyết được.

Addendum development provisioning 30/11/2026: hỗ trợ filesystem opt-in directory 0750/socket 0660 cho client UID khác, group không có quyền sửa directory. Key vault vẫn 0700/0600 đúng UID từng service; public key copy riêng, không chia private server key. Server giữ ownership/primary GID và lock; client kiểm owner/group/mode trước connect, pin CURVE không đổi. 0750 là policy đã triển khai cho development; thiết kế production 0710 ở trên vẫn cần gate riêng, chưa tự bật. [Contract triển khai](../development/gateway-provisioning-permissions.md).

## 3 Peer authentication và authorization

Chọn CURVE hai chiều về danh tính khóa: client pin public key server, server dùng ZAP allowlist `(domain, client public key) → principal, roles`. Không dùng routing ID, PID do client khai, actor trong Protobuf hoặc profile hash làm credential. Key service IPC riêng với identity Cloud/VPN và signing key OTA. Hướng này yêu cầu libzmq có CURVE và provider được khóa phiên bản; G0.3.2 phải đánh giá/pin libsodium cùng dependency nếu dùng provider đó.

Hai domain là `sbk-edge.runtime.read.v1.rpc` và `sbk-edge.runtime.read.v1.status`. Role v1 duy nhất là `status_reader`, được Hello/GetSnapshot/GetServiceStatus/subscribe; default deny. Server lấy principal từ ZAP `User-Id` của message/connection, không chấp nhận metadata tự khai thay thế; dùng tên property ổn định, không cần constant draft. Public key lạ, sai domain, thiếu User-Id ở RPC hoặc client pin sai server key phải không nhận dữ liệu. Tham chiếu [CURVE](https://zeromq.github.io/libzmq/zmq_curve.html), [ZAP](https://rfc.zeromq.org/spec/27/) và [message metadata](https://zeromq.github.io/libzmq/zmq_msg_gets.html).

ZAP handler bind trước socket phục vụ và giữ REP **bound đến sau khi ROUTER/PUB và listener đã đóng**. Lỗi xử lý policy phải trả deny hoặc giữ socket bound ở trạng thái từ chối/chờ đóng listener; không unwind làm mất ZAP binding trong khi PUB còn phục vụ. Startup chưa có authenticator sẵn sàng thì không bind public endpoint. Shutdown đóng socket phục vụ trước, chờ observation listener closure (spike dùng stable monitor `ZMQ_EVENT_CLOSED`), sau đó mới cho handler đóng REP và terminate context. `zmq_close()` trả về riêng nó không đủ chứng minh listener đã đóng; phải có deadline và policy xử lý khi không quan sát được closure, không tháo auth rồi tiếp tục phục vụ. Core giữ việc chạy độc lập theo policy composition.

Nhánh legacy trong [CURVE server 4.3.5](https://github.com/zeromq/libzmq/blob/v4.3.5/src/curve_server.cpp) đã được [spike trên đúng pin](../releases/g0.3.2a-zap-spike-native.md) xác nhận: PUB thiếu ZAP, hoặc raw unbind khi PUB còn sống, cho client key ngoài allowlist handshake và nhận fresh nonce dù domain nonempty. Established peer cũng tiếp tục nhận nonce sau unbind; không coi tháo handler là live revoke. `ZMQ_ZAP_ENFORCE_DOMAIN` nằm dưới draft guard trong [header 4.3.5](https://github.com/zeromq/libzmq/blob/v4.3.5/include/zmq.h); v1 không bật draft hoặc tự định nghĩa option number để né hạn chế. Metadata guard của RPC không bảo vệ được PUB nếu lifecycle authenticator sai.

[G0.3.2A](../development/g0.3.2a-zap-spike-plan.md) đã thử bare PUB/SUB + ZAP trên libzmq 4.3.5/libsodium 1.0.22 stable pin: positive delivery, thiếu handler, key lạ, error/stall, sai pin và handler unbind; controller quan sát listener đóng trước REP đạt trên native. Test kết hợp handshake/ZAP trace/fresh nonce, không chỉ no-delivery timeout. Đây là auth feasibility, chưa thay integration I05/I06/I14 cho ROUTER/PUB sản phẩm; RPC principal/role và các domain negative vẫn phải kiểm sau. Nếu integration phá invariant, phải sửa auth design trước phát hành.

Allowlist và key được nạp từ bootstrap tin cậy trước bind, không đọc file/callback chậm cho mỗi request hoặc ZAP exchange. Private key mode 0600 dưới owner riêng; client pin và allowlist không cho reader sửa. Lab sinh key tạm riêng từng run, không dùng credential sản phẩm, không commit test private key vào repo hoặc ghi secret qua CLI/log/export. V1 thay key/role bằng maintenance + đóng/restart context, ngắt phiên cũ; chưa hứa live revoke trên kết nối đang mở.

## 4 Framing và serialization

RPC client là DEALER, gửi đúng **một frame** chứa Protobuf Envelope. ROUTER nhận `[routing_id][Envelope]`, không có empty delimiter của REQ; phản hồi cùng route, một body frame. Không proxy/multi-hop hoặc client REQ trong v1. Routing frame tối đa 64 byte, chỉ phục vụ routing, không giữ vai trò auth.

Status feed dùng PUB/SUB, một frame gồm prefix byte `sbk.runtime.status.v1` + byte NUL + Envelope. SUB filter gồm cả NUL; parser kiểm chính xác prefix trước decode. Trần frame bao gồm prefix. Không multipart body, compression, chunking hoặc pagination trong v1; vượt trần trả RESOURCE_LIMIT thay vì cắt danh sách resource. PUB không phải durable log hoặc ACK.

Protobuf proto3 dùng explicit presence cho scalar bắt buộc/nullable và oneof cho payload. Mỗi enum có UNSPECIFIED=0; semantic validator không chuyển missing/unknown thành giá trị domain hợp lệ. C++ enum được map tường minh, không `static_cast` ordinal: ví dụ wire ResourceKind 1..7 lần lượt RS485, ETHERNET, WIFI, BLUETOOTH, CELLULAR, RTC, WATCHDOG, còn domain bắt đầu từ 0. Resource ID giữ ASCII stable ID tối đa 64 byte, singleton dùng empty ID cùng kind riêng. Xem [field presence](https://protobuf.dev/programming-guides/field_presence/) và [proto3 compatibility](https://protobuf.dev/programming-guides/proto3/).

Wire đầu tiên major=1, minor=0. Hello/HelloReply và lỗi của Hello dùng bootstrap schema/envelope 1.0 cố định cho family v1; body thương lượng minor chung cao nhất được local policy cho phép. Không có giao nhau thì UNSUPPORTED_VERSION. RPC sau Hello dùng minor đã chọn; STATUS_EVENT dùng version của feed profile đã chọn, không mặc định bằng RPC minor. Hai bên không gửi tính năng chưa thương lượng. Trường mới optional/additive có thể mở minor sau này; client cũ bỏ unknown field trong size/depth budget, không round-trip unknown field vào domain. Unknown kind/health/outcome/error không coi là healthy/success. Đổi ý nghĩa, đơn vị, mandatory field hoặc framing phải major mới. Tag/name đã phát hành không reuse, field xóa reserve cả tag/name; tag cụ thể được đóng băng khi tạo `.proto` G0.3.2. Không hash Protobuf serialization như canonical business identity.

### 4.1 Mở rộng và tương thích OTA

Schema common chứa header và quy ước lỗi; Runtime read có envelope/oneof payload riêng, không import mọi operation Manager/net-agent/updater vào một global union. G0.3.2B hiện thực phần common + Runtime read trước. Source domain không phụ thuộc generated code; từng binary giữ generated Protobuf C++ và runtime cùng exact version. Tương thích wire giữa process khác với ABI thư viện trong process; packaging phải giữ dependency closure hợp lệ.

Hello có supported minor range, `supported_features`/`required_features` và frame limits cục bộ của client; reply có selected minor/features, feed profile/version, limits hiệu lực và bounded build ID. Từng frame limit chọn minimum của hai offer, không vượt cap implementation; client phải kiểm reply không tự nới offer đã gửi. Feed chung hiện yêu cầu đủ budget 256 KiB: peer có limit nhỏ hơn vẫn query, nhưng không chọn optional `status.subscribe`; nếu required thì UNSUPPORTED_FEATURE. Không encode feed riêng theo từng peer hoặc giảm inventory cho peer nhỏ. Feature catalog local gắn stable ID với minor/message/role; unknown required hoặc required thiếu trong tập được chọn trả UNSUPPORTED_FEATURE, optional unknown không được chọn. Mỗi danh sách tối đa 32 ID ASCII, mỗi ID tối đa 64 byte, không duplicate; required phải nằm trong supported của bên yêu cầu. Build ID tối đa 64 byte, không credential; toàn bộ message vẫn theo cap mục 9. Capability không cấp role và không cho hạ clock/auth policy. Session/reconnect integration thuộc G0.3.3–4; B kiểm representation và negotiation bằng input thuần.

**Base status feed cố định wire 1.0** với prefix hiện tại và cache baseline chung. Một PUB feed không có per-subscriber negotiation/encoding; Hello khai báo feed version riêng. RPC minor mới không tự nâng minor của frame PUB. Feed mới cần profile/topic/encoder và budget riêng hoặc major migration được duyệt; không âm thầm bỏ resource khỏi full snapshot cho peer cũ. Khi kind/required semantics mới không biểu diễn được trong baseline, tổ hợp release phải bị chặn hoặc nâng nhóm phụ thuộc, không map unknown thành healthy.

Chính sách old/new service, signed manifest, config migration và rollback software/data pair ở [thiết kế mở rộng và OTA](service-evolution-ota.md). IPC metadata chỉ hỗ trợ admission/diagnostic; không biến read-only contract thành OTA/config/control API. B đã hiện thực representation/pure validators; OS/session admission và OTA thực thi còn scope sau.

## 5 Envelope chung

| Field | Presence và kiểu nghĩa | Validation v1 |
| --- | --- | --- |
| protocol_major, protocol_minor | Có mặt, unsigned 32-bit | Hello/HelloReply/error Hello ở bootstrap 1.0; RPC sau Hello theo minor đã chọn; event theo selected feed version |
| message_kind | Có mặt, REQUEST / REPLY / STATUS_EVENT | Payload phải thuộc loại cho phép ở mục 6 |
| request_id | 16 byte cho RPC, absent ở event | Nonzero, client tạo mới mỗi attempt; reply echo chính xác |
| client_instance_id | 16 byte cho RPC, absent ở event | Nonzero, đổi khi client restart; không là credential |
| expected_server_instance | Có ở request sau Hello; absent ở Hello | 16 byte nonzero, khớp server hiện tại |
| server_instance_id | Reply và event | OS entropy 16 byte nonzero, tạo lúc IPC bootstrap, đổi khi restart/reset IPC sockets |
| host_boot_id | Có mặt mọi message | 16 byte UUID decode từ trusted host boot ID; khớp local host |
| clock_identity | Có mặt mọi message | CLOCK_MONOTONIC + mode tường minh: time_namespace kèm dev/inode, hoặc host_boot_only theo profile được duyệt; không auto-downgrade |
| sampled_mono_ns | Có mặt mọi message, integer 64-bit không âm | Request: thời điểm tạo; snapshot/event: capture tick; service reply: sample tick; không dùng UTC |
| deadline_mono_ns | Có cho RPC request/reply, absent ở event | Reply echo deadline gốc; không kéo dài theo retry/reconnect |
| stream_sequence | Có cho snapshot reply/status event, absent ở Hello/service/error reply | Unsigned 64-bit ≥1, thuộc server_instance_id, không wrap |
| payload | Đúng một known body | Không payload/control field tùy ý hoặc opaque command |

Server instance khác RuntimeEpoch: IPC reset có thể đổi instance mà core/view còn sống. RuntimeEpoch/registry_generation chỉ xuất hiện trong Snapshot khi có committed view. Không tạo epoch zero để biểu diễn “chưa có view”. Boot ID, instance ID và profile hash không phải secret hay quyền truy cập.

## 6 Operation và payload

| Request hoặc event | Body và response | Semantics |
| --- | --- | --- |
| Hello | Supported minor range/features, required features và client limits → minor/features đã chọn, feed profile/version, server instance, clock identity, limits minimum hai phía và bounded build ID | Bootstrap 1.0; thiếu required feature không tạo session thành công. Không trả key/secret hoặc registry giả. Auth/clock check vẫn bắt buộc; trạng thái chưa startup không cản Hello |
| GetSnapshot | Optional expected `(runtime_epoch, generation, profile_hash)` → Snapshot hoặc error | Lần bootstrap không có expected view; sau bootstrap mismatch trả VIEW_CHANGED, không tự ghép topology khác |
| GetServiceStatus | Không filter/command → instance lifecycle, startup_finished, cleanup_complete, primary/cleanup failure đã redacted | Không có worker vector/raw profile diagnostics; không suy view tồn tại từ phase của instance |
| StatusEvent | Full Snapshot hoặc ViewUnavailable | Có sequence cho cả hai loại. ViewUnavailable xóa current view ở consumer, không gửi một snapshot healthy rỗng |

Snapshot chứa RuntimeEpoch 16 byte, generation ≥1, profile SHA-256 raw 32 byte, profile ID/revision/schema_version, status_revision ≥1, view lifecycle, snapshot_age_ns và một collection ResourceRecord. Mỗi record ghép declaration/status theo cùng ResourceKey: kind/ID, required, resolution outcome/reason, availability, health/status reason, observation_age_ns, optional last_progress_age_ns và optional simulated_link. Collection đầy đủ, không key trùng/thừa/thiếu; encode sort theo logical kind/ID, thứ tự không là identity.

P3 có composition query-only thương lượng `linux.ports.read` và
`snapshot.full` ở minor 2. Snapshot Linux dùng tag 14
`linux_observer`. ResourceRecord dùng tag 11 `admin_up`, 12
`observed_carrier` và 13 `node_present`. Nguồn Linux luôn giữ
`ready_for_control=false`, không gửi health/progress điều khiển.
Tuyến status và telemetry tiếp tục dùng contract cũ. Xem
[contract quan sát Linux](../development/p3-linux-ports-vmware.md).

P3 production công bố `production.ports.read` cùng `snapshot.full` ở
minor 3, với tag Snapshot 15 `production_ports`. Hai marker
`linux_observer` và `production_ports` loại trừ nhau. Snapshot production
chỉ gồm Ethernet và RS485 theo ID logic. Ethernet dùng tag 11/12 cho admin
up/carrier, RS485 optional chưa có backend giữ reason và bỏ trống dữ liệu
live. Source query-only không cấp service status, feed hay telemetry.
Runtime thu hồi quyền xuất snapshot khi lifecycle rời Running/Degraded,
startup config đổi hoặc shutdown. [Bootstrap IPC và vòng đời](../development/runtime-core-variants.md#6-ipc-trạng-thái-cổng-production).

Horus dùng IPC minor 4 với `snapshot.full`, `production.ports.read` và
`production.uart.read` bắt buộc. Giữ descriptor Protobuf. Tag 13 trong
bản chụp production chỉ được dùng từ minor 4, trên hàng RS485.
`true` đi cùng binding UART khỏe và timestamp progress. `false` chỉ
ứng với `resource_not_found`. Trường vắng mặt khi nguồn không xác minh
được. Ethernet giữ cặp admin/carrier và không mang tag 13. Endpoint
Horus từ chối thương lượng với client minor 3. Endpoint config v1 giữ
hành vi minor 3. Khi chuẩn bị reply UART và trước gửi, broker giữ bản
chụp bất biến và đối chiếu epoch, resolution/health admission qua view
hiện tại. Binding đổi làm reply đang chờ trở thành unavailable.

Không xuất raw `hardware.json`, selector/device path/MAC, backend context ID, physical handle hoặc credential trong v1. Profile metadata và reason dùng tên/enum đã chốt; không xuất exception text. `simulated=true`, `resources_verified=false`, `ready_for_control=false` bắt buộc trong G0.3 lab. G0.3 không có Point telemetry; một resource health view đọc được không tự trở thành Point GOOD hoặc control permission.

Core hiện chỉ có monotonic observation/progress. V1 không tự sinh UTC observation timestamp từ lúc nhận IPC; UTC/quality của Point hoặc protocol ở đợt sau cần contract riêng. Revision/generation/hash từ view được giữ nguyên, không thay bằng thời gian local của consumer.

Snapshot có `snapshot_max_age_ns=1000 ms` và `resource_max_age_ns` lấy từ heartbeat policy thực của Runtime, trong bounds 1..5000 ms, không do consumer tăng tùy ý. Nếu policy thay đổi thì metadata cùng snapshot phải đổi từ cùng owner cấu hình; IPC không giữ policy/count inventory độc lập. Lifecycle/health/reason/absent progress phải bảo toàn [contract registry](resource-registry-contract.md), không suy resolution hoặc receive thành availability.

## 7 Clock, age và deadline

V1 giới hạn cùng host/boot và clock mode do trusted bootstrap chọn. Mode không phải quyền peer hoặc fallback được yêu cầu qua Hello. [Linux clock](https://man7.org/linux/man-pages/man2/clock_gettime.2.html), [time namespaces](https://man7.org/linux/man-pages/man7/time_namespaces.7.html), [kernel boot ID](https://www.kernel.org/doc/html/v6.15/admin-guide/sysctl/kernel.html#random).

| Mode | Admission và identity |
| --- | --- |
| time_namespace, mặc định | Boot UUID + CLOCK_MONOTONIC + dev/inode `/proc/self/ns/time` phải match local identity của mỗi peer; thiếu hoặc lỗi quyền không chuyển sang mode khác |
| host_boot_only, compatibility có điều kiện | Boot UUID + CLOCK_MONOTONIC/BOOTTIME; namespace identity absent. Chỉ deployment bare metal/kernel không virtualize hai clock, không container/time namespace/migration, có kernel/config/launch profile được duyệt rõ trước enable |

Hai peer phải cùng mode được cấu hình local; không đàm phán downgrade qua payload. Với host_boot_only, uname thấp hoặc ENOENT/EACCES không đủ làm evidence; cần provenance kernel/config/feature, tính đến vendor backport, và supervisor không đưa process vào container/namespace. Kernel có TIME_NS giữ mode mặc định, không dùng compatibility để né thiếu quyền. Target chưa có evidence/profile thì chưa admitted cho mode này; không cản host development. Codec phải có cả representation/validation trước đóng băng `.proto`, OS admission kiểm ở G0.3.3/target gate.

Bộ **board mẫu** TL536 đã được đọc hai boot image standard/RT: Linux 5.10.198 và 5.10.198-rt97, embedded CONFIG_TIME_NS=y/CONFIG_NAMESPACES=y. Chi tiết/hash tại [review kernel](../development/ipc-contract-review.md). Đây không xác nhận board đang boot hay kernel production cuối cùng; target thật vẫn cần preflight config/proc/clock. Không hard-code model TL536 hoặc số version làm nhánh business logic.

Không serialize raw C++ time_point epoch. Capture lấy wire monotonic tick T **trước** khi pin envelope và lấy domain `now`; sau đó tính age của status/resource/progress bằng duration trong cùng domain steady clock. Tick và domain sampling phải nằm trong một khoảng đo ≤5 ms; quá budget thì bỏ capture/thử lại trong deadline, không giữ core lock để chờ.

V1 không hỗ trợ tiếp tục dữ liệu qua suspend/container migration. Clock guard áp dụng cho cả hai mode, đo MONOTONIC M1 → BOOTTIME B → MONOTONIC M2; bracket M2−M1 phải trong [0,1 ms], offset interval I=[B−M2,B−M1]. Baseline I0 cố định từ bootstrap **trước Runtime start hoặc consumer nhận current**, không cập nhật trôi; attach IPC vào core đã chạy mà không có baseline an toàn cần restart/first-progress lại.

Đo lúc bootstrap, trước mỗi capture và successful enqueue/send, trước accept successful reply/event, trước mỗi đánh giá cached usability, cùng timer idle 100 ms. Không dựa vào timer để bảo vệ đường nhận/gửi nếu scheduler làm timer trễ. Boot/mode/namespace cũng được kiểm ở các điểm đó. Sample/read/overflow lỗi làm clock unavailable và current không usable, không reuse “healthy” của lần trước.

Latch discontinuity khi `I.lower > I0.upper + 5 ms` hoặc `I.upper < I0.lower − 5 ms`; equality không latch. Threshold 5 ms cộng hai bracket tối đa 1 ms cho guard 7 ms: producer thêm 7 ms vào mọi age khi seal, consumer thêm 7 ms khi tính effective age. Không reset baseline để che nhiều suspend nhỏ; tổng offset từ bootstrap vẫn được đối chiếu. Các phép tính đều checked; điều kiện bracket ≤1 ms độc lập capture budget ≤5 ms phía trên.

Client phát hiện discontinuity xóa current/pending ngay; server latch clock failure và ngừng cấp snapshot usable. Không chỉ Hello lại rồi coi progress trước suspend là mới: cần restart Runtime/IPC và required first-progress mới; old pinned view chỉ còn historical. Guard bù phần dịch chuyển nhỏ chưa đủ ngưỡng, không là chứng minh hỗ trợ suspend/HIL. Nếu môi trường không có clock capability của mode đã chọn thì từ chối admission, không bỏ kiểm.

Consumer dùng `elapsed = local_monotonic_now - T`, reject T tương lai hoặc arithmetic overflow. Wire age đã gồm producer guard; effective age là `wire_age + elapsed + 7 ms`, kiểm overflow. Vì age được đo sau T, cách cộng này bảo thủ và tính cả thời gian encode/queue/transit. Guard được áp dụng đúng một lần mỗi bên, không cộng dồn vào cached packet mỗi lần đọc; nhận lại payload không reset tuổi. `last_progress_age` absent là chưa có progress, không là zero; future/negative domain observation bị từ chối khi capture. Clock guard/capture cần boundary và OS integration tests, không suy từ tên steady_clock.

Ví dụ raw snapshot/progress age 20/450 ms: producer seal thành 27/457 ms. Client xử lý ở T+200 ms có effective age 234/664 ms, gồm consumer guard 7 ms. Snapshot dưới 1000 ms nhưng progress vượt heartbeat 600 ms nên không usable. Nhận lại cùng sequence ở T+300 ms cho 334/764 ms, không về raw age hoặc cộng guard nhiều lần. Đây là phép tính contract, không phải runtime test.

RPC mặc định TTL 500 ms, tối đa 5000 ms. Server kiểm auth/header/clock và deadline khi nhận, trước lấy view và trước đưa successful reply vào send queue; `now >= deadline` là hết hạn. Deadline future quá 5 s bị BAD_REQUEST, không clamp âm thầm. Error sau deadline có thể không còn gửi được hoặc bị client bỏ; client kiểm lại deadline khi nhận và không yêu cầu nhận được error mới kết luận timeout. Timeout sau query không khẳng định server chưa đọc view. Không có side effect thiết bị để replay/reconcile trong v1.

Query được retry tối đa hai attempt tổng cộng, backoff 50 ms nếu còn budget, cùng absolute deadline và request ID mới. Pending duplicate cùng principal/client_instance/request_id không enqueue thêm; reply hợp lệ đầu tiên cho một pending ID được nhận, duplicate/late reply bị bỏ. Duplicate sau khi server đã bỏ pending có thể đọc snapshot mới; không hứa stable cached result hoặc exactly-once. Rate limit vẫn tính mọi request. Reconnect không làm request cũ còn hạn lại; peer/server/boot đổi thì bỏ pending cũ.

## 8 Publisher cursor và consumer state

IPC owner tạo cache sample tối đa 5 Hz (chu kỳ 200 ms); mỗi lần capture/publish attempt có sequence mới. Cache giữ duy nhất sample mới nhất, full snapshot hoặc ViewUnavailable. GetSnapshot trả cùng sample/cursor đang cache; trước trả nếu cache quá 200 ms thì refresh trong deadline. Query không tự tiêu thụ một sequence riêng ngoài feed; status revision có thể nhảy vì coalescing các update core 20 ms.

Sequence tăng kể cả PUB send bị drop/EAGAIN; send thành công không là subscriber ACK. Cùng sequence phải giữ capture tick và known payload semantics; không reseal snapshot cũ với tuổi zero. Sequence/revision/generation không wrap; khi sequence sắp hết thì restart IPC với server instance mới theo maintenance, không reuse cursor. GetServiceStatus không tham gia stream sequence.

Bootstrap theo thứ tự: SUB cấu hình auth/filter và connect, DEALER Hello, GetSnapshot, validate base cursor, sau đó xử lý buffered event mới hơn. Không chờ SUB ACK vì không có bảo đảm đó. Buffer bootstrap chỉ giữ một event mới nhất có giới hạn; không tích lũy lịch sử.

```mermaid
sequenceDiagram
    participant C as Consumer
    participant I as IPC owner
    participant R as Runtime immutable view
    C->>I: Auth SUB connect và Hello RPC
    I-->>C: Server instance, clock, version, limits
    C->>I: GetSnapshot trong deadline
    I->>R: Pin một envelope
    I-->>C: Full snapshot và cursor S
    I-->>C: Status event S+1
    C->>I: Resync khi gap, đổi epoch hoặc stale
```

Consumer có Disconnected, Bootstrapping, Synced, Desynced và NoView. Trước base snapshot hợp lệ không công bố current. Cùng stream/version: event sequence bằng/cũ hơn cursor bị bỏ; lớn hơn đúng một thì apply full sample; gap chuyển Desynced và RPC resync. Reply cũ đến sau event mới không được kéo cursor lùi. Boot/server instance/runtime epoch/generation/profile hash đổi thì invalidation, Hello/bootstrap lại; không so sequence giữa hai server instance.

Sự cố hoặc silence quá 1500 ms chuyển Desynced; resync định kỳ 1000 ms bắt cả mất event cuối mà chưa có gap. Duplicate/old cursor không reset silence timer hoặc tuổi; RPC liveness không chứng minh PUB vẫn hoạt động. Resync tối đa một job in-flight và không quá một lần/giây khi lỗi liên tục: app backoff 1000, 2000, 4000 rồi tối đa 5000 ms, cộng jitter 0..100 ms nhưng không vượt 5000 ms. Backoff này khác reconnect của libzmq và retry hai attempt trong một query deadline. Buffer event trong resync vẫn chỉ một mới nhất. ViewUnavailable đưa về NoView, hủy current resource usability; có view lại cần GetSnapshot trước khi trở về Synced.

Chỉ dùng resource status khi Synced, cùng clock/identity, view Running/Degraded, snapshot effective age ≤1000 ms, resource available/healthy, không reason và có progress; effective observation/progress age phải ≤resource_max_age. NotApplicable giữ riêng. Liveness của IPC, freshness của snapshot và progress của worker là ba phép kiểm khác nhau. Terminal Stopped/Failed vẫn đọc được như history nhưng không usable; không dựa terminal PUB đã tới nơi, timeout phải tự vô hiệu cache.

## 9 Giới hạn tài nguyên và shutdown

| Giới hạn lab v1 | Giá trị và cách xử lý |
| --- | --- |
| RPC request / reply | 4 KiB / 256 KiB mỗi frame; request oversize reject trước parse; không gửi partial snapshot |
| Status frame | 256 KiB gồm prefix; tối đa 133 ResourceRecord theo upper bound schema v1, không phải số cổng cố định của board |
| Parse | Recursion tối đa 16; bytes/string/repeated có semantic cap; unknown fields cũng nằm trong byte budget |
| Auth principals | Allowlist tối đa 8; role/domain tường minh; đây không phải hard limit transport connections |
| Pending request | Tối đa 4/principal và 32 tổng context; không cam kết 32 encoded reply 256 KiB đồng thời; byte admission có thể BUSY sớm hơn |
| App encoded buffer | 2 MiB mỗi process, gồm cache/request/reply/scratch/copy/candidate đang giữ; control/error reserve 16 KiB nằm trong trần. Reserve actual size/capacity trước allocate/encode/enqueue, hết credit thì BUSY hoặc bounded drop |
| Rate | Mỗi principal 5 RPC/s, burst 10; log lỗi rate-limited, không echo payload |
| Socket queue | RPC SNDHWM/RCVHWM 4; PUB SNDHWM 2, SUB RCVHWM 2; HWM không bao giờ 0 |
| Transport | ROUTER inbound MAXMSGSIZE 4 KiB; DEALER/SUB inbound 256 KiB; ROUTER_MANDATORY=1, DEALER IMMEDIATE=1, send nonblocking; EAGAIN/EHOSTUNREACH không thành success/ACK |
| Handshake/reconnect | Handshake 1000 ms; reconnect backoff 100..1000 ms; RPC deadline luôn độc lập |
| Stop | LINGER=0, dừng accept, hủy pending, close phục vụ → close ZAP → terminate context; target IPC cleanup ≤2000 ms |

Các socket option theo [setsockopt](https://zeromq.github.io/libzmq/zmq_setsockopt.html), capability kiểm bằng [zmq_has](https://zeromq.github.io/libzmq/zmq_has.html). Đây là lựa chọn budget dự án; phải kiểm compile/runtime khi pin dependency. Frame/body type đúng nhưng semantic vượt trần cũng reject, không giảm topology/default.

Codec B làm rõ cap parser trước allocation: tối đa 4096 field và 64 unknown field trên toàn envelope, repeated/string theo cap cụ thể; duplicate singular/oneof, group wire type và unknown payload tag 16..63 bị từ chối. Unknown optional metadata ngoài namespace payload được bỏ trong budget. Khi thêm field, compatibility không chỉ là parser đọc được: projection cho negotiated minor cũ và feed nền không được tự thêm feature/field mới làm vượt budget peer, đặc biệt với full inventory 133 resource. Chi tiết ở [technical codec](../development/ipc-codec.md); không hứa round-trip unknown field qua domain.

Số pending và byte credit là hai gate đồng thời. Mỗi reply charge riêng theo actual encoded storage/capacity, không giả định shared cache hoặc ZeroMQ zero-copy; copy/scratch cũng phải reserve. Credit chỉ nhả khi buffer không còn được app giữ; zero-copy handoff có allocation còn sống phải theo lifetime/free callback, không nhả chỉ vì send thành công. Không allocate 32×256 KiB rồi mới kiểm quota. Ví dụ cache 256 KiB + reserve 16 KiB, không có buffer khác, chỉ đủ 6 reply 256 KiB; reply tiếp theo BUSY tới khi có credit. Xem [ledger review](../development/ipc-contract-review.md).

Capture chỉ commit cache nếu cả wrapper RPC và prefix/frame PUB đều encode được trong trần, không chỉ kiểm riêng body. Nếu không biểu diễn an toàn được thì GetSnapshot trả RESOURCE_LIMIT/INTERNAL và feed phát ViewUnavailable có reason tương ứng; không giữ sample healthy cũ như current. ViewUnavailable là không có current DTO an toàn cho consumer, không khẳng định core không còn view.

Malformed multipart được drain tối đa 8 extra part, 256 KiB tổng và 5 ms, không gom toàn bộ các part vào vector hoặc chờ blocking. Nếu không thể khôi phục framing trong budget thì owner reset các socket IPC, đổi server_instance_id, bỏ pending/cache và bootstrap lại; không chạm owner thiết bị. Cần test invariant ZAP lifetime trong reset. Không có stable API được giả định để disconnect một peer ROUTER chỉ từ routing ID.

Libzmq queue nằm ngoài 2 MiB app. Cho kịch bản 8 RPC connection, ROUTER SNDHWM 4 × 8 × 256 KiB = **8 MiB** payload danh nghĩa; PUB SNDHWM 2 × 8 SUB connection × 256 KiB thêm **4 MiB** nếu không dựa vào sharing. Đây không phải RSS hard bound hoặc số đo: HWM là message/peer, một principal có thể có nhiều physical connection; chưa tính header/kernel/allocator/crypto/parser hoặc queue phía consumer. G0.3.3 bắt buộc đo peak RSS/FD và app ledger với full-size reply, reader không đọc, số connection/principal thay đổi và malformed multipart.

HWM/MAXMSGSIZE/app quota không chứng minh tổng buffer nội bộ đã được hard-bound trước app receive. G0.3.3–G0.3.5 phải chốt process budget/supervision từ evidence; production cần isolation/hard budget riêng nếu phải chống compromised reader. Không công bố “consumer không thể làm Runtime OOM” chỉ từ các con số này.

Ghi chú integration G0.3.3: libzmq 4.3.5 kiểm MAXMSGSIZE trên encrypted ZMTP body trước CURVE unwrap. Transport đặt option bằng plaintext cap +33 byte overhead CURVE; codec vẫn chặn đúng cap payload 4 KiB/256 KiB. Đây không phải tăng frame limit hoặc đổi wire schema; xem [technical query](../development/ipc-query-transport.md).

## 10 Error contract

Error body có stable enum code và constant redacted reason, tối đa 128 byte. Request ID chỉ nằm ở Envelope và echo đúng request parse được, không thêm ID trùng ở body. Không traceback/raw value/key/path. Chỉ trả error sau auth, có valid bounded envelope và còn khả năng ghi; malformed/untrusted frame có thể bị drop, client thấy timeout. Error transport không đổi enum/exit code Runtime hiện có.

Error version/clock mismatch được đọc như diagnostic khi route/auth/request correlation hợp lệ; không lấy clock/age hoặc payload từ error để công bố current. Gate boot/clock/version vẫn bắt buộc trước mọi successful Snapshot/ServiceStatus.

| Code | Ý nghĩa và hành động |
| --- | --- |
| BAD_REQUEST / UNSUPPORTED_OPERATION | Header/body/presence/enum sai hoặc không nằm trong ba query cho phép; không side effect |
| UNSUPPORTED_VERSION / UNSUPPORTED_FEATURE | Không có major/minor chung hoặc thiếu required feature; không tạo session thành công, không đoán decoder hoặc âm thầm bỏ required semantics |
| CLOCK_DOMAIN_MISMATCH / DEADLINE_EXPIRED | Không so được clock hoặc hết hạn; không lấy/sử dụng current mới |
| SERVER_CHANGED / VIEW_CHANGED | Expected server hoặc binding epoch/generation/hash khác; invalidation và bootstrap |
| VIEW_UNAVAILABLE | Chưa commit hoặc store không còn current; NoView, không default resource |
| BUSY / RESOURCE_LIMIT | Pending/rate/size vượt budget; bounded retry trong deadline, không cắt payload |
| FORBIDDEN | Principal có xác thực nhưng không có operation role; ZAP auth fail thường không có app reply |
| SHUTTING_DOWN / INTERNAL | IPC đang stop hoặc lỗi nội bộ; đọc cache lịch sử chỉ với stale state, không coi success |

Enum 0 là UNSPECIFIED và không là successful reply. V1 có explicit response oneof Error hoặc payload thành công; không báo accepted/dispatched/applied cho query. Unknown error của major/minor tương thích được client giữ như opaque failure, không parse thành success.

## 11 Threat model và ranh giới

Tài sản là integrity/freshness/availability của status, key IPC và ownership của Runtime. Boundary là local process khác UID/quyền, client được cấp read role, kernel/IPC transport, decode/wire và core view. Supervisor/key provision/Runtime binary/kernel đáng tin; root hoặc process có quyền đọc memory/key của service không nằm trong bảo vệ của IPC này. Lab chạy cùng UID không chứng minh isolation khác service UID của sản phẩm.

| Threat | Biện pháp thiết kế | Gate hoặc residual risk |
| --- | --- | --- |
| Peer giả actor/route để lấy quyền | CURVE key + domain allowlist + User-Id/role, default deny | Key lạ/pin sai/spoof role không nhận RPC hoặc PUB data |
| Authenticator lỗi nhưng PUB còn phát | ZAP binding sống đến sau listener; fail path giữ bound/deny, không draft fallback | Negative test thiếu handler, handler error/stall, startup/reset/stop; RPC metadata guard riêng chưa đủ |
| Hijack/rebind endpoint | Parent không writable bởi peer, single-owner lock, pin server key | Same-UID/root có thể DoS hoặc đọc key; không claim chống nhóm này |
| Replay/late reply sau restart | Boot/clock + client/server instance + request ID/deadline + view binding | Reply/queued request cũ bị bỏ; không replay control vì wire v1 không có control |
| Stale data trông như mới | Age bảo thủ, sequence, bootstrap/resync và silence gate | Receive hoặc heartbeat PUB không làm worker progress mới |
| Parser/queue/log exhaustion | Frame/depth/pending/byte/rate caps, nonblocking send, redaction | Internal libzmq/connection/multipart budget và OS limit cần kiểm thực tế, không thay bằng HWM claim |
| Reader chậm hoặc crash | Coalesce full sample, bounded pending, finite stop | Gate load/restart và no worker progress starvation trong workload đã định |
| Raw metadata/secret lộ | DTO allowlist tối thiểu, key không wire/log, không raw profile/selector | Log/error/export phải kiểm redaction; public profile hash không cấp quyền |

Không có gateway network access, rootfs/OTA signing, control arbitration hoặc northbound client authorization trong threat model read-only này; các boundary đó vẫn theo contract riêng. Bảo mật IPC không thay service hardening/secure boot/credential provisioning.

## 12 Scenario và checkpoint triển khai

Các scenario dưới đây bao gồm codec, integration và target gate. [Báo cáo CP3](../releases/g0.3-native.md) ánh xạ evidence codec/native/process/spike và ghi rõ phần chưa kiểm như native legacy kernel, suspend thật, production UID/group ACL và global allocator faults. Không coi một pure case là toàn bộ integration scenario pass hoặc dùng G0.2 280/280 làm evidence IPC.

| ID | Scenario | Kết quả cần có | Mốc |
| --- | --- | --- | --- |
| I01 | Missing scalar vs explicit zero, unknown kind/body/version, malformed Protobuf | Không default thành hợp lệ; major không tương thích fail | G0.3.2 CP0/CP1 |
| I02 | Wire enum so với C++ ordinal, ResourceKey singleton/port, full/reordered 1/1 và 64/64 | Mapping tường minh, identity/hash/reason không đổi | G0.3.2 CP1 |
| I03 | Payload/unknown field/repeated/depth vượt cap; multipart thêm delimiter | Reject đúng budget, không truncated current hoặc unbounded drain | G0.3.2–3 CP1 |
| I04 | Clock namespace/boot sai; deadline equality/future/overflow; age absent/negative/future | Fail closed, không UTC fallback hoặc zero progress | G0.3.2–3 CP1 |
| I05 | Key lạ, sai pin/domain/role, spoof actor/User-Id, NULL/PLAIN client | Auth spike trước codec; integration không nhận snapshot/service/PUB data | G0.3.2A rồi G0.3.3 CP1 |
| I06 | ZAP chưa bind, handler error/stall/unbind và established/new peer | Bare library ghi thực tế, controller phải fail closed; nếu sai giả định thì sửa auth trước codec | G0.3.2A, lặp integration G0.3.3–4 |
| I07 | Hai bind owner, endpoint lạ/symlink/owner/mode sai, non-reader UID | Không replace owner hoặc unlink tùy ý; test riêng UID và lab | G0.3.3 CP1 |
| I08 | Client trước server, disconnect/late reply/duplicate/expired queued query | Bounded retry/pending; stale attempt không áp vào client mới | G0.3.3 CP1 |
| I09 | Slow/no reader, many principal/connection pressure, queue full | BUSY/drop có metric, app byte cap, đo RSS/FD và worker progress | G0.3.3–5 CP2/CP3 |
| I10 | Startup chưa commit, startup fail, stop-before-start, terminal/store closed | NoView hoặc diagnostics đúng scope; không healthy empty view | G0.3.3 CP1/CP2 |
| I11 | SUB late, PUB mất event giữa/cuối, gap hoặc silence, RPC/event reordered | Chưa bootstrap không current; cursor không lùi, resync hữu hạn | G0.3.4 CP1/CP2 |
| I12 | IPC restart giữ Runtime, Runtime epoch/gen/hash đổi, equal cursor khác payload | Invalidate và bootstrap; không giữ quyền hoặc ghép topology cũ | G0.3.4 CP2 |
| I13 | Repeated identical old sample, stale worker nhưng snapshot mới, terminal PUB mất | Effective age tăng; resource không usable, readiness lab false | G0.3.4 CP2 |
| I14 | Stop trong send/auth/resync, fault framing reset, key-policy maintenance | Đúng thứ tự socket/ZAP/context, bounded cleanup, không leak/lost owner | G0.3.3–5 CP2/CP3 |
| I15 | 32 pending, full-size replies, nhiều connection/principal và chậm reader | App ledger ≤2 MiB, BUSY trước allocate; đo riêng libzmq queue/RSS/FD, không giả định zero-copy | G0.3.3 CP1/CP2 |
| I16 | Offset equality/>5 ms, bracket equality/>1 ms, nhiều dịch chuyển nhỏ, timer trễ | Fixed baseline, guard age đúng, event path không bỏ check; suspend cần restart/first-progress | Codec G0.3.2B, OS G0.3.3 |
| I17 | TIME_NS available/disabled/permission lỗi; boot-only profile có/không duyệt, hai peer mode khác | Không auto-fallback/downgrade, legacy bare-metal admission có evidence; board thật kiểm riêng | Codec G0.3.2B, OS/target G0.3.3/P3 |
| I18 | Bootstrap Hello 1.0, minor range giao/không giao, client cũ/server mới và chiều ngược | Chọn version hợp lệ, không cần parser mới để báo mismatch; fixture future minor không là release compatibility evidence | B CP1, process matrix G0.3.3 |
| I19 | Optional/required feature unknown/duplicate/missing/over-limit; build ID/limit vượt cap | Không fallback required semantics, capability tự khai không cấp role hoặc nới clock/auth | B CP1, authorization G0.3.3 |
| I20 | RPC selected minor khác base feed 1.0; resource kind mới không biểu diễn được | Không phát event version RPC lên feed chung hoặc truncate full snapshot | B pure codec CP1, PUB integration G0.3.4 |
| I21 | Optional field additive, deprecated/reserved tag, unknown body/enum | Đọc known semantics đúng, không default thành success, không đổi đơn vị/identity | B CP1, release schema review |

A đạt gate auth feasibility, B đạt CP1 schema/codec, G0.3.3–4 đạt CP2 query/bootstrap/feed; G0.3.5/R1–R6/O1–O2 đã chốt CP3 native/lab theo báo cáo. Full matrix chỉ ở checkpoint phù hợp theo [testing checkpoints](../development/testing-checkpoints.md). Production/driver/QEMU/board/HIL không tự mở sau native pass.

## Time snapshot extension

Manager Config family thêm opt-in `manager.time.read.v1`, request tag56/reply57, role time_reader=32 cấp riêng qua peer key. JSON snapshot version1 cap2048 bytes có epoch/generation/sequence, state, UTC optional, TTL monotonic1500ms. Không thay network/polling wire; giữ namespace/boot/auth/correlation/budget. Required thiếu không fallback. RPC chỉ đọc; ownership/validity/lỗi/consumer ở [time service](../development/time-service.md).
