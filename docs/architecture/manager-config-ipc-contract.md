# Manager config IPC — PL06.5

RL09 bổ sung [source maintenance IPC](../development/config-source-maintenance-ipc.md):
feature riêng `manager.config.source-maintenance.v1`/role512, actions4–6 và
optional fields dưới branches framing. Native hold/release vẫn cần trusted
reader-floor2/Root job authority; authenticated transport không tự cấp quyền.
Legacy payload/golden và feature behavior giữ nguyên. Checkpoint feature mới
ghi riêng trong technical component, không suy từ kết quả PL06.5 lịch sử.

Ngày 26/11/2026. Contract thiết kế v0.1 của [kế hoạch source D1–D4](../development/pl06.5-manager-config-ipc-plan.md), sau [factory reset C1–C3](../releases/pl06.4-factory-reset-native.md). Hành vi của source hiện tại và cách kiểm thử ghi tại [technical Manager config IPC](../development/manager-config-ipc.md). Giữ [Runtime read-v1](ipc-contract.md) và [quy tắc evolution/OTA](service-evolution-ota.md).

## 1 Phạm vi và ownership

RL09 thêm [wire/transport nhánh cấu hình](../development/config-branch-ipc.md)
opt-in `manager.config.branches.v1`, role256 và tags62/63. Legacy Hello cap4KiB
giữ, offer20KiB qua optional field6 riêng. Native job Handler đã đạt CP1; chưa
bật production composition/actual writer floor/selection. Không mở quyền
mutation cho catalog_reader.

Manager là owner duy nhất của desired config persistent bằng file. Consumer nhận projection immutable qua IPC, không đọc config-root, không sửa JSON/binding/route/firewall từ handler. Config save vẫn dùng API/CAS của ConfigOwner; PL06.5 chưa mở remote save/provision/upgrade/confirm/factory_reset, Web/login hoặc command arbitration.

Baseline đã có site/network schema A, ConfigOwner B và reset C. Required apply slots hiện là **manager.site** và **net_agent.network**; Runtime chưa có devices/polling/control config applier. Không đổi slot site thành Runtime để đủ quorum. Trong PL06.5:

| Consumer | Projection/quyền | Mức chứng minh |
| --- | --- | --- |
| Runtime observer | Site summary +desired identity/readiness được cấp quyền | Nhận/validate/freshness; không receipt applied cho polling/device/control |
| Manager site participant | Local adapter được composition cấp, qua API B | Chỉ phần site mà adapter thực sự sở hữu; lab adapter khai báo, không default success |
| net-agent participant | Network projection và remote apply/receipt cho đúng slot | Lab applier kiểm projection/sentinel; chưa đổi NIC/route/firewall/IPsec của host/board |
| Status reader | Status đã redacted, không payload config | Quan sát; không cấp quyền tham gia apply |

Khi có devices/time/VPN/profile mới, thêm schema/projection/required capability và participant tương ứng qua plan riêng. Số cổng Ethernet và binding vẫn từ hardware inventory/port ID; không mặc định hai cổng. WAN/LAN là desired role, DHCP chưa là actual lease. Chưa có field applier, health/probation hoặc production-ready bằng việc truyền nhận IPC thành công.

## 2 Family, framing và evolution

Family mới `sbk.edge.ipc.manager_config.v1`, RPC major1/minor0. Envelope có common Header tag1, required-by-validation `family_marker="sbk.manager.config.v1"` tag2, một known payload. **Không sửa common/v1/header.proto hoặc runtime_read/v1/runtime_read.proto**; common generated translation unit chỉ compile một lần, descriptor/golden Runtime v1 giữ nguyên.

Payload tags đề xuất: HelloRequest32/HelloReply33, GetOwnerStatus34/OwnerStatus35, GetDesired36/Desired37, OpenParticipant38/ParticipantSession39, GetApply40/ApplyDelivery41, SubmitReceipt42/ReceiptAck43, CloseParticipant44/CloseAck45, Unavailable46/Error47. Tags16–63 là closed payload range: unknown member hoặc nhiều oneof/singular field bị reject trước dispatch. Manager dùng32–47 để Runtime parser hiện có từ chối unknown payload, không vô tình hiểu Manager Hello thành Runtime Hello. Manager decoder cũng từ chối body Runtime16–23 dù header hợp lệ. Family marker/endpoint/ZAP domain đều phải đúng, không dựa một lớp duy nhất.

Header giữ UUID16 byte, hash32 byte, boot/clock identity, request/client/server correlation và monotonic deadline của contract chung. OwnerId32 lowercase hex chuyển tường minh sang16 byte; ConfigVersion đầy đủ gồm store/binding/config_epoch/revision/generation. Wire revision là uint64 nonzero; JSON persistent vẫn decimal string, không đổi representation trên disk. Owner instance, IPC server instance, participant session và config epoch có vòng đời riêng; không dùng một nonce thay cho tất cả.

Manager RPC không dùng Runtime Message/Query/Payload hoặc `assess_received()` vốn có rule Snapshot/stream riêng. Codec/validator/session riêng có thể dùng helper common sau khi tách có regression. Header stream_sequence absent trong RPC này; owner status revision nằm ở body, không mượn cursor Runtime hoặc revision config làm status revision.

Hello bootstrap1.0 thương lượng minor/features/limits riêng family. Features baseline: `manager.status.v1`, `manager.desired.site.v1`, `manager.desired.network.v1`, `manager.apply.network.v1`; feature không cấp role. Required feature thiếu thì chặn session, không silently strip. Capability/schema mới không được bật trên peer cũ bằng cách bỏ field nghiệp vụ lạ. Không Any/opaque command/JSON extension tùy ý. Unknown enum/presence/mandatory projection profile giữ unsupported, không biến thành healthy/disabled/success.

VP02.2 thêm capability tùy chọn `manager.desired.network.v2` và `manager.apply.network.v2` trên cùng minor và family. Client offer v2 theo opt-in của caller, cùng các capability v1 nền. Feature đọc và apply được xác minh riêng. Network v2 active làm yêu cầu đọc network, mở slot và delivery/receipt của peer thiếu feature tương ứng trả `UNSUPPORTED_FEATURE`. Reader có role site tiếp tục nhận site v1 từ cùng owner. [Technical VP02.2](../development/manager-config-ipc.md#network-v2-của-vp022).

## 3 Endpoint, auth và ZAP process owner

RPC ROUTER/DEALER một application Protobuf frame, routing frame riêng ≤64 byte. Endpoint ở **private directory riêng cho Manager family**, dùng `<manager-config-directory>/query.sock` và lock/inode ownership của IpcEndpoint hiện có; không dùng lại directory Runtime, không TCP hoặc endpoint do peer cung cấp. Path/mode/UID/key pin/umask0177/no-follow/cleanup theo G0.3 native. Chưa cấu hình ACL đa UID production; nonroot test cùng UID không thay OS deployment policy.

Khảo sát source: shared_context() hiện dùng một context/process; ZAP::Zap bind cố định inproc REP và chỉ hiểu hai domain Runtime. Tạo ZAP thứ hai cho Manager trên cùng context sẽ tranh endpoint. **D2 phải triển khai một auth broker/context trước khi nối Manager transport**, không tạo context thứ hai để né invariant.

Broker sở hữu REP duy nhất, immutable policy theo domain và registration lease/generation. Runtime giữ domain rpc/status và semantics cũ; thêm `sbk-edge.manager.config.v1.rpc`. Tối đa4 domain,8 peer/domain; domain registration trùng/lỗi/policy thiếu bị chặn trước bind listener. Không tự hợp nhất role giữa domain hoặc nhận role từ JSON/Hello/routing ID. Broker pool/command queue hữu hạn; allowlist/key change dùng maintenance close/re-register, chưa hot-revoke.

Registration tồn tại tới sau CLOSED của mọi listener/monitor của domain trong deadline1000ms. Đóng Manager không unbind REP khi Runtime listener còn sống. Broker auth fault latch chung, báo tất cả registration đóng listener trước khi teardown; không gỡ REP để thử mở lại trong cửa sổ fail-open. Không xác minh được closure thì giữ fail-closed policy đã chốt G0.3. Context lifetime không kết thúc trước broker/listener leases; max_sockets64 không tự tăng theo service mới, startup thiếu credit trả unavailable.

Manager peer policy ánh xạ CURVE key→principal→closed role set `status_reader`, `site_reader`, `network_owner`. Runtime observer dùng status_reader/site_reader. network_owner chỉ mở/nhận/receipt slot network; không được chọn site hoặc tự nhận actor/source. Unknown key/domain bị ZAP deny; known principal thiếu operation role nhận FORBIDDEN sau authenticated User-Id/correlation check. Quyền Runtime read/status trước đây không tự cho Manager access.

Web Mạng dùng role `network_reader` (4096). Role này cấp
`GetDesired(network)` theo feature đọc đã thương lượng và
`GetNetworkObservation` khi bật feature observation bên dưới.
Không cấp `GetOwnerStatus`, site, mở/đóng phiên
participant, lấy delivery hoặc gửi receipt. ConfigOwner cấp role
qua allowlist CURVE theo key riêng. Wire và capability đã phát hành
giữ nguyên. [Adapter Web](../development/web-ui-v14-foundation-api.md#mạng).

### Quan sát IPv4 từ net-agent

Feature opt-in `manager.network.observed.v1` thêm payload 26–29
(`PublishNetworkObservation`, ACK sequence, `GetNetworkObservation`,
view) trên cùng endpoint Manager Config IPC. Quyền publish thuộc
`network_owner` với CURVE principal, transport session và participant
còn hiệu lực. Manager chỉ nhận version đã có receipt applied của
chính phiên đó, cùng hardware hash và port ID trong cấu hình đã pin.
Quyền đọc thuộc `network_reader`; yêu cầu phải chỉ rõ ConfigVersion
đã lấy từ `GetDesired`. Publisher không gia hạn lease participant qua
snapshot và ACK snapshot không đổi trạng thái apply.

Manager giữ một snapshot RAM mỗi phiên, nhận sequence mới và
timestamp tăng. Replay chính xác nhận lại ACK. Publish và view tối đa
8 KiB để mang đủ 64 port ID theo profile chuẩn. DNS tối đa 4 server.
Các request hiện hữu giữ cap đã thương lượng. Cache mất hiệu lực khi phiên đóng,
owner/version đổi hoặc mẫu quá 3 giây. View stale chỉ giữ thời điểm lấy
mẫu. Giá trị có lease quá hạn theo BOOTTIME bị bỏ khỏi view cùng DNS
gắn với cổng đó. Peer cũ chỉ dùng feature đã thương lượng; bốn tag mới
không đổi kiểu/tag của payload hiện hữu.
[HTTP Mạng v2](../development/web-ui-v14-foundation-api.md#mạng-v2-và-dữ-liệu-đang-chạy).

### Thao tác cấu hình WAN

`manager.network.wan-operation.v1` là feature opt-in với hai tag 30
và 31. Role CURVE `wan_writer` (8192) có quyền đọc
`GetDesired(network)` và gửi `WanOperationRequest`. Request chứa
operation ID và tài khoản đã xác thực tại Web. Nhánh ghi thêm ETag
32 byte và đúng một cổng Ethernet WAN theo DTO typed. Reply lặp lại
operation ID và mang phase cùng revision ứng viên/phục hồi nếu có.
Role `network_reader` tiếp tục đọc projection/observation. Role WAN
dùng key riêng và đi qua ConfigOwner để CAS, apply và rollback.
Peer chưa có feature này vẫn dùng các request/tag cũ như trước.
[Vòng đời WAN và cấu hình key](../development/network-wan-write.md).

Đường ghi WAN schema 2 cần `manager.network.policy-proof.v1`, tags
20–21. Chỉ peer `network_owner` đã thương lượng apply schema 2 và
quan sát mạng mới gửi được proof. Proof dùng version/hardware/sequence
của quan sát hiện có cùng apply ID và trạng thái tunnel đã kiểm. Adapter
kiểm cả phiên IPC, participant epoch, receipt, apply ID hiện hành và
chế độ IPsec của chính sách được lưu. Net-agent gửi sau ACK terminal,
commit backend và đọc lại firewall/XFRM. Peer cũ tiếp tục gửi observation
v1 riêng. Đường đọc trả biểu diễn observation cũ.

Manager Config client dùng một completion có mutex và condition variable
cho mỗi call đang chờ. Worker trả kết quả qua completion khi nhận reply,
khi quá hạn hoặc khi dừng transport. Caller trả về khi hết deadline và
worker giữ ownership của completion nếu cần xử lý nốt. Giới hạn credit
và deadline của RPC giữ theo policy hiện tại.

Bridge tạo AuthContext local có scope cho principal đã xác thực qua trusted composition. OwnerAuthority vẫn kiểm backend; adapter không dùng allow-all để vượt quyền bị revoke. Actor/secret/context persistent không đi vào desired projection. Không gửi key/private path/login/session token hoặc exception text qua wire/metrics.

## 4 Operations và projection

| Operation | Hành vi |
| --- | --- |
| Hello | Family/minor/features/limits/build, server clock identity; owner instance optional khi owner chưa có view. Không mở apply participant như side effect |
| GetOwnerStatus | Fresh sanitized owner lifecycle/readiness/status revision, current ConfigVersion khi authoritative, apply/reset phase và evidence được role cho phép. Không raw diagnostics/context/filesystem paths |
| GetDesired | Chọn projection từ role đã cấp và supported profile, optional full expected token; mismatch→VIEW_CHANGED. Chưa ready/reset pending→Unavailable, không empty config/defaults |
| OpenParticipant | Chỉ network_owner; fresh owner instance/session admission. Server sinh opaque participant epoch, register qua OwnerAction::register_session; chỉ reply success sau owner accepted |
| GetApply | Đúng participant session; trả existing delivery immutable hoặc explicit no_pending. Không tự start_apply hoặc biến desired thành lệnh apply |
| SubmitReceipt | Validate toàn identity/target/session/deadline/sequence; enqueue OwnerAction::receive_receipt. ReceiptAck chỉ sau owner xử lý, ack nghĩa receipt_registered, không physical effect |
| CloseParticipant | Idempotent exact session revoke; stale close không xóa session mới. Không cho client close role/slot khác |

Site projection gồm site_id nullable/display_name/description và projection schema1; network projection gồm đủ logical Ethernet IDs, desired role và IPv4 branches của schema A. Hash của **projection đã canonicalize theo profile wire v1** khác content_digest của full file bundle; ghi riêng projection_profile/schema/digest, hardware_profile_digest và full ConfigVersion. Không hash protobuf bytes chưa có canonical rule rồi coi mọi implementation tương đương: golden canonical representation theo field/value/order định trước, reject duplicate keys/IDs, sort Ethernet theo ID, giữ DNS order và presence của optional fields.

Canonical digest v1 là SHA-256 của UTF-8 JSON do encoder dựng từ DTO đã validate, không nhận JSON text từ peer. Root exact keys `hardware_profile_sha256` (lowercase hex64), `payload`, `projection_profile` (`manager.site.v1` hoặc `manager.network.v1`), `schema_version` (integer1). Payload là document site/network schema A, gồm schema_version1; sort key ASCII lexicographic ở mọi object, indent2/LF và một LF cuối, Unicode UTF-8 nguyên codepoint không NFC/ASCII-escape, slash không escape, integer decimal không leading zero/float. Ethernet sort port_id; DNS giữ priority. site_id luôn hiện diện null/string; description/DNS optional giữ absent khác present, không tự chèn defaults. Digest không chứa ConfigVersion; full target/owner/apply/session identity bind riêng trong delivery/receipt. Golden độc lập ghi cả canonical bytes/digest, không chỉ serialize rồi hash lại bằng cùng hàm.

Projection v2 dùng tag 7 trong oneof `Projection.payload`, profile `manager.network.v2` và schema integer 2. Tags v1 giữ nguyên. Network v2 dùng Ethernet typed hiện có cùng các message typed cho protected prefix, firewall, ACL và tunnel. CIDR mang số nguyên 32 bit theo ý nghĩa octet mạng và prefix 0..32. Trình quét wire từ chối unknown field trong subtree v2, trường singular/oneof lặp và future projection tag 8–15. Canonical digest dùng cùng root với profile/schema v2, `payload` là tài liệu network v2 tái dựng. Mảng policy sort theo DTO và DNS giữ thứ tự. Parse vẫn xác minh hash và ngữ nghĩa bằng validator dùng chung, còn consumer đối chiếu inventory tin cậy trước khi dùng. [Schema và validator](../development/site-config-validation.md#network-v2-của-vp021).

DTO/wire không mang raw store manifest/generation/ChangeContext, không trộn site+network cho observer không có quyền. IPv4/DNS/role branches và bounds theo schema A; receiver kiểm supported projection version, grammar/shape/semantic và profile port membership trước handing to applier. D3 lab nhận projection từ validated Manager snapshot, vẫn có negative fixtures cho invalid/missing/extra port, unsupported branch, digest/profile mismatch. Real net-agent phải kiểm thêm OS capability/apply/readback/probation ở scope riêng.

Manager typed projection pinned từ một OwnerView duy nhất; không ghép status/version và payload từ hai acquire khác nhau. Borrow trong ViewLease, encode/project ngoài owner lock, không trả nested pointer. Mutable config source không được lộ qua RPC. GetDesired chỉ đọc desired; không có control setpoint hoặc replay lease trong schema.

Error mapping giữ common enum đã có: BAD_REQUEST cho representation/business invalid và receipt_stale/receipt_conflict, UNSUPPORTED_OPERATION/VERSION/FEATURE cho capability chưa hiểu, FORBIDDEN cho principal/role/session không được cấp, VIEW_CHANGED cho expected ConfigVersion sai, SERVER_CHANGED cho IPC/owner instance binding mất, DEADLINE_EXPIRED/BUSY/RESOURCE_LIMIT theo boundary. Reason là closed constant token, không echo field/exception. Chưa có owner view thì Unavailable với reason owner_bootstrapping và owner_instance/config token absent; không tạo UUID zero hoặc lifecycle giả. Sau valid owner view, readiness maintenance/recovery/unsupported được báo tường minh, không dùng Error như success payload.

## 5 Session, delivery và receipt

Transport Hello session bind principal/key policy generation +client UUID +routing ID +server instance +clock. Participant epoch khác transport Hello session và khác consumer process UUID. Một active network session/slot, idle lease3000ms; authenticated participant poll/receipt hợp lệ mỗi≤1000ms mới giữ lease. Traffic reader/Hello/receipt invalid không gia hạn participant hoặc apply deadline.

Fresh OpenParticipant được trusted session-admission cấp khi slot empty/expired hoặc composition đã authorize takeover; client UUID/`force=true` không tự đá owner đang sống. Duplicate Open cùng live Hello trả cùng epoch sau khi registration đã accepted. Reconnect/server/owner instance đổi phải Hello/Open mới; stale route/session bị revoke, bỏ pending/outbound/results cũ. Revoke chính xác token qua owner queue, không làm stale close thu hồi session mới.

`ConfigOwner::take_apply()` hiện move lease khỏi mailbox. Bridge phải **giữ một ApplyLease/delivery cache cho mỗi slot đang dispatch** tới terminal receipt/deadline/session close; không nhả ngay sau send rồi mất delivery khi reply rơi. GetApply retry cùng live session/apply/version trả cùng body/projection/deadline. Encoded RPC wrapper/correlation có thể mới, apply identity không đổi. Slot lease giữ cả queued/taken/retired credit của B; không tạo cache thứ hai để vượt pool.

Delivery bind manager-owner instance, IPC session/server identity, apply ID, full token, participant/epoch, projection/profile/digest và **deadline monotonic gốc**. Consumer không apply từ GetDesired hoặc status “pending”. Start-apply vẫn từ trusted Manager policy/local API B; after reconnect/timeout có thể tạo **transaction mới** sau fresh admission, không tự replay transaction cũ từ transport.

Receipt accepted/applied/failed và sequence nonzero tăng trong apply/slot; applied là kết quả của applier đúng projection/version, không là recv/decode/enqueue. Duplicate exact **latest registered receipt** được bridge dedup bằng full tuple/digest và trả ack cũ, không gửi owner lần nữa. Cùng sequence khác body→BAD_REQUEST/receipt_conflict, older sequence→BAD_REQUEST/receipt_stale; sequence max không wrap. Cache1 latest receipt/slot, nằm trong bound; không hứa dedup vô hạn/reboot. Lost ack retry dùng request_id mới nhưng cùng receipt identity/sequence trước deadline; không dùng retry để cấp lại quyền hoặc kéo dài deadline. Auth/role/live-session/deadline vẫn kiểm trước dedup ack, kể cả cache hit.

Owner deadline30s của B và RPC deadline≤5s là hai mốc khác nhau. Receipt tại/qua apply deadline không được nhận dù RPC header còn hạn. Dùng clock/age margin của G0.3, kiểm tại receive/enqueue/dispatch/result admission. Nếu timeout sau enqueue, caller không được suy receipt đã bị hủy; query status/GetApply hoặc retry exact latest receipt trong session, không bịa applied.

Confirm không mở qua IPC D1–D4. Chỉ local trusted confirmation gate sau đủ required receipts/health; lab grant không là network probation hoặc product health proof. manager.site local participant phải đăng ký và thực hiện phần site rõ ràng, không synthesize receipt cho Runtime chưa có applier. Required slots không được bỏ để đủ quorum.

## 6 Consumer freshness, reset và reconnect

RPC polling trước, **chưa có Manager PUB feed**; khác Runtime status subscription hiện có. Consumer states Disconnected→Hello→Observing/ParticipantReady, hoặc Maintenance/Desynced/Unsupported/Stopped. GetOwnerStatus/GetDesired bootstrap authoritative snapshot; periodic status≤1000ms, liveness hết1500ms không có reply hợp lệ thì mất live readiness. Request lấy desired dùng expected token khi đã bind; đổi desired/epoch/profile khiến invalidate/re-fetch, không tiếp tục dùng pointer cũ như fresh.

Automatic liveness RPC deadline≤500ms và một mailbox credit riêng; public request đang chờ không chặn poll/scheduler. Network participant poll GetApply≤1000ms kể cả no_pending để duy trì participant lease; observer poll GetOwnerStatus. GetApply response, kể cả no_pending, kèm owner stamp (instance/status revision/readiness/current token nếu authoritative) từ cùng một captured view để phát hiện đổi epoch/config. BUSY/error không tự là desired/current hợp lệ; invalid/expired poll không renew lease. Thời gian500/1000/1500/3000ms là baseline phải kiểm quiet/load scenarios, không hứa realtime trên target chưa đo.

Freshness ở đây là “vừa kiểm owner/service session”, không lấy ngày lưu config làm age telemetry. Persistent desired có thể không đổi nhiều tháng. Giữ last-known bytes để diagnostic được qua history API/lease, nhưng expired/maintenance/clock fault không có current usable. GetDesired thành công không gia hạn apply deadline hoặc chứng minh link/health thiết bị.

Clock guard dùng cùng host boot/time namespace, MONOTONIC/BOOTTIME fixed baseline, bracket≤1ms, offset discontinuity>5ms, event/getter/idle checks≤100ms và age margin7ms. Không dùng UTC/NTP để reset deadline, không tự fallback host_boot_only trên kernel không hỗ trợ. Suspend/clock namespace/server reset invalidate session/current và cần bootstrap mới; fail-closed không tự stop Runtime core hoặc đổi network policy.

Clock wrapper dùng chung thử tối đa ba mẫu liên tiếp nếu nguồn tạm không trả mẫu hoặc bracket quá 1 ms. Mỗi lần kiểm dùng mẫu mới hợp lệ cùng baseline và identity. Mẫu không hợp lệ, offset discontinuity hoặc thay đổi boot/time namespace chốt lỗi ngay. Hết ba lần vẫn thiếu mẫu hợp lệ cũng chốt lỗi. Chẩn đoán nội bộ phân biệt nguồn mẫu không trả kết quả, bracket quá rộng, mẫu không hợp lệ, discontinuity và lỗi identity. Wire, deadline và các ngưỡng trên giữ nguyên.

Owner restart có thể không đổi IPC listener: owner_instance đổi vẫn làm revoke session/drop delivery/evidence. IPC restart giữ owner sống vẫn đổi server_instance và bỏ transport/participant binding cũ. Config epoch đổi do reset vô hiệu mọi intent/receipt cũ dù revision số học trùng. Readiness maintenance/reconcile/recovery/profile mismatch không xuất desired cũ như usable; no-view không tạo token zero hoặc topology rỗng khỏe mạnh.

Reset pending chặn receive/apply flow. PL06.5 chỉ truyền status/fence quan sát; **không cung cấp remote ResetParticipant quiesce/purge transport**. Last poll/“đã nhận maintenance” không là reset safety proof. C reset production vẫn cần đủ reset owners/guard thật; không mark reset completed dựa polling IPC. WAN/LAN/IPsec firewall vẫn do net-agent sau này sở hữu, không fallback plaintext vì IPC mất.

Consumer API trả move-only immutable ConfigViewLease, tối đa4 external leases qua recreate client cùng pool; getter đánh giá freshness mỗi lần và không trả bare payload shared_ptr. Một current +≤4 historical lease; không cưỡng bức free khi timeout. Consumer/apply adapter không giữ mutable pointer vào Manager. Runtime observer không gọi start_profile/stop/probe/device write từ config IPC callback.

## 7 Limits và flow control

| Boundary | Trần thiết kế ban đầu |
| --- | --- |
| Manager RPC plaintext request/reply | 4KiB/128KiB; effective limits là minimum hai phía; oversize không truncate |
| Header/session/features | UUID16/hash32, features≤32, bounded IDs64; one known body; request deadline tối đa5s |
| Wire parse | Depth16, fields4096/unknown64; repeated cap theo descriptor policy: Ethernet64, DNS theo A, không dùng default32 cho mọi list |
| Principal/session/pending | 8 principals/domain;4 transport sessions/principal;4 pending/principal,32 tổng |
| Client mailbox | 4 kể cả active, reserve1 cho liveness/session refresh; mỗi owner thread độc quyền socket |
| Bridge owner operation handles | Tối đa4 active receipt/session calls, control/query mailbox8; không giữ32 completion của Owner pool16 |
| Delivery cache | 1 lease/required slot hiện hành; required slots hiện2; không tăng pool envelope4 của B |
| Encoded application ledger | **2MiB/process dùng chung mọi family/client/server**,16KiB control reserve như G0.3 |
| Decoded projection retention |≤1MiB charged payload/string bytes/process cho family, max5 live generations/client; metadata/session caps riêng; không gọi đây là hard RSS |
| Socket queues | ROUTER HWM4; DEALER thường HWM4, credential client HWM1; IMMEDIATE/MANDATORY, linger0; MAXMSGSIZE plaintext+33; HWM tính theo message/pipe, không nằm trong ledger 2MiB |

Application ledger giữ giới hạn2MiB cho vùng encoded memory mà app đang sở hữu; bộ đệm reply chuyển lease vào callback-backed `zmq::message_t` để không nhả credit trước khi libzmq giải phóng backing. Tuy nhiên, libzmq có thể copy bytes sang transport queue/kernel rồi giải phóng backing trước khi peer đọc. Do đó ledger không phải giới hạn tổng byte reply đã enqueue và cũng không phải hard process-memory cap. HWM là message count theo pipe: ngay cả phép tính cơ sở 8 route × ROUTER SNDHWM4 × reply256KiB đã là8MiB payload; RCVHWM peer và message đang truyền còn ảnh hưởng queue thực tế.

CP0.1 đo trực tiếp transport không có ledger: 8 CURVE/ZAP peer, ROUTER HWM=4, DEALER HWM=1, reply160KiB, 56 reply chưa đọc (9,175,040 byte payload), RSS mẫu tăng9,088–9,292KiB qua10 lần. CP0.2 đo lại với backing có charge: 10/10 lần, 35–36 reply chưa đọc (5,734,400–5,898,240 byte), app ledger luôn1,966,080 byte, RSS mẫu tăng6,056–6,088KiB; mọi route bị app-budget rejection trước khi ROUTER HWM bị chặn. Kết quả xác nhận 2MiB ledger giới hạn phần app đang giữ, còn transport/kernel giữ thêm payload. Các phép đo chỉ là ROUTER fixture, chưa gồm full Manager/Runtime, crypto overhead toàn hệ thống, allocator và kernel socket buffer. Khi cấu hình memory production, phải tính riêng hàng đợi theo `số route tối đa × effective HWM mỗi pipe × negotiated reply cap`, cộng overhead và message đang truyền; effective HWM phụ thuộc SNDHWM/RCVHWM hai đầu, nên số liệu hiện tại chưa đủ để chốt RSS envelope production.

CP0.3A bổ sung một fixture combined trong cùng process: Manager và Runtime RPC dùng hai ROUTER listener, cùng context/ledger; mỗi family dùng 7 slow principal + 1 fast principal (tổng 8, giới hạn của ZAP), reply cap 160/256KiB, ROUTER SND/RCVHWM4 và DEALER SND/RCVHWM1. Test đạt 10/10 và focused pressure/credential-slot đạt5/5. Tổng payload được chấp nhận khi slow peers không đọc là4,390,912–5,832,704 byte/lượt; app-ledger peak1,966,080–2,064,384 byte; RSS delta lấy mẫu mỗi10ms là0–7,484KiB; FD baseline5, peak71, cuối5. HWM rejection có thể cùng xuất hiện với app-budget rejection; hai counter được tách riêng. Hai fast peer đều phản hồi. Lượng reply giữa Manager và Runtime không cố định, cho thấy shared ledger hiện không bảo đảm fair-share giữa family. Đây vẫn là raw transport fixture, không chạy service handler/session/pending gate; RSS là process sample không tách kernel socket memory. CP0.3B–E ở dưới bổ sung multi-process, route tối đa và PUB/SUB evidence; board envelope vẫn chưa chốt.

CP0.3B đo Manager/Runtime ở process riêng, 8 route/domain, 10/10: accepted unread payload Manager 5,242,880 byte, Runtime 6,029,312–7,077,888 byte; ledger peak1,966,080/1,835,008 byte; fast peers hai bên hoạt động; child FD ổn định. `ss`/cgroup là snapshot WSL, không phải process cap.

CP0.3C đo RPC policy max 8 Manager/32 Runtime route, 10/10. Manager giữ 32 reply/5MiB; Runtime 80–90 reply/20–22.5MiB unread. Ledger peak1,966,080/1,835,008 byte; app-budget refusal 7/28 slow route; HWM refusal0; fast peers phản hồi. Test raw transport, không chạy Hello/session admission.

CP0.3D đo PUB/SUB 32 subscriber: 31 slow route giữ 62–63 frame 256KiB (16,252,928–16,515,072 byte), fast route nhận đủ16 publication, không drop trong 10/10. RSS delta30,844–32,652KiB, app-ledger peak1,310,720 byte. HWM có thể giữ message đang truyền. Số32 chỉ là workload tham chiếu: status PUB hiện không enforce session/subscriber count; không được xem đây là topology cap.

CP0.3E kết hợp trong cùng Runtime process/ledger: 32 RPC +32 SUB route. Slow SUB giữ62 frame; 8 status publication không drop; fast SUB nhận warm-up và 8 event. Trong cùng áp lực, RPC chấp nhận34–48 reply lớn (8.5–12MiB unread), sau đó budget từ chối cả28 slow route; fast RPC đáp ứng. Ledger1,835,008 byte, RSS delta10,736–11,892KiB, FD server84→84; pass10/10. Đây vẫn là fixture, không service handler/session logic; không chứng minh fair-share hoặc cap subscriber.

Khi cấu hình memory production, phải tính riêng hàng đợi theo `số route tối đa × effective HWM mỗi pipe × negotiated reply cap`, cộng overhead và message đang truyền; effective HWM phụ thuộc SNDHWM/RCVHWM hai đầu. CP0.1–0.3E bổ sung Linux fixture evidence nhưng chưa chốt RSS envelope/reservation cho board, vì chưa có RAM target, OS/cgroup/socket configuration hoặc admission cap được xác nhận. QEMU/HIL vẫn là gate riêng.

Tách shared context/auth broker/clock/encoded-budget khỏi Runtime-specific payload/service assumptions. Manager transport không được tạo2MiB ledger riêng cùng process. Không I/O chậm/callback ngoài trong queue/state lock; bridge enqueue và poll handle, không đợi fsync trong ROUTER loop. GetDesired trả snapshot mới nhất khi đã validate/ready, không queue telemetry/config history vô hạn. Busy/retry exponential250/500/1000/2000ms, capped2000ms và jitter0..100ms trong deadline; không renew absolute apply lease.

### Profile 256 MiB

Manager dùng profile qua `ServerOptions::resource_profile`. Tối đa 8 principal, 1 session mỗi principal, 8 request đang chờ tổng và 1 request đang chờ mỗi principal. Session mới có thể nhận `busy` trong lúc session cũ còn hiệu lực. Reply thường tối đa 32 KiB, hoặc mức thấp hơn do client thương lượng. Reply vượt cap trả `resource_limit`. Khi đã thương lượng credential delivery, Hello vẫn báo cap 160 KiB cho multipart credential. Các reply thường của session đó vẫn áp trần 32 KiB. Giới hạn một bundle chờ ACK áp dụng trên toàn Manager. [Technical Manager IPC](../development/manager-config-ipc.md#profile-256-mib).

## 8 Kiến trúc tích hợp và chốt native

C4C2 thêm opt-in `manager.config.storage-inventory.v1`, cùng role catalog_reader64
và tags58/59: request flag nested3, reply inventory nested11. [Contract actual inventory](../development/ota-inventory-ipc.md)
giữ byte cũ khi extension absent, original worker begin/sample/expiry, hash/count/
actual format ranges và known absence; không payload/secret. Envelope4096bytes,
queue/credits/HWM/session caps giữ. Time-policy inventory cần cả time-catalog và
storage-inventory features, server kiểm độc lập query/reply kể cả raw peer; không
dựa vào client preflight. Đây là storage contributor, không complete target hoặc
quyền install OTA. Checkpoint lịch sử bên dưới giữ phạm vi từng mốc.

C3B4 T3A thêm opt-in `manager.config.time-catalog.v1`, owner3 của cùng tag58/59,
role64 và cap4096 như [contract time-policy](../development/ota-time-policy-catalog-ipc.md).
Client pre-send gate/Server role-feature-reply gates độc lập; primary/polling bytes
giữ nguyên. Đây mới wire boundary, chưa advertise từ Manager executable hoặc reader
required-time/capture active owner, không là catalog completeness/install authority.

U3C2C2A bổ sung feature opt-in `manager.config.catalog.read.v1`, role riêng64 và typed request/reply tag58/59 theo [contract metadata OTA](../development/ota-config-catalog-ipc.md). Chỉ đọc metadata, giữ original worker progress, trần4096byte; chưa nối owner adapter/admission ở checkpoint wire. Giữ tags/features cũ và không link IPC ngược Manager/storage.

Mở rộng ngày 30/11/2026 thêm capability opt-in `manager.polling.v1`, role Runtime và protobuf tag 52–55. [Contract polling](../development/manager-runtime-polling.md#ipc-apply-và-recovery) quy định version/attempt/deadline, confirmed recovery và epoch khi restart. Owner nằm trong apps/manager; libs/ipc giữ ranh giới với storage. Nội dung D4 bên dưới ghi phạm vi checkpoint lịch sử.

Graph đề xuất: ipc-common (pure clock/wire helpers) → manager-config codec/wire; transport-common (context/ZAP/domain/budget/socket helpers) → Runtime transport cũ +Manager transport mới. Apps Manager bridge link ConfigOwner +Manager IPC; **libs/ipc không link ngược apps/manager/storage**. ConfigOwner không nhận protobuf/ZeroMQ dependency. Runtime core không link Manager/store hoặc có config applier mặc định; lab dùng generic consumer ở process riêng.

Manager IPC có thể Hello/status trước owner ready; optional owner-instance absent tới khi OwnerView hợp lệ. Bridge pin lifetime owner qua trusted local handle/provider, không giữ raw pointer qua owner replacement; stop admission/socket/bridge handles trước hủy owner, không blocking dưới provider lock. Completed owner handle chỉ công bố result sau matching immutable view, giữ invariant sửa ở C.

D4 chỉ nghiệm thu file backend thật, Manager bridge, Runtime observer và net-agent/local-site test adapters. Wire/golden/descriptor riêng, hai chiều capability fixtures, auth-domain isolation/coexistence, drain/stop/reset/clock/queue/lifetime và process reconnect/lost reply/receipt cần evidence. G0.3 descriptor/golden/CLI semantics không đổi; cả Runtime và Manager server đồng process phải test shared broker/ledger và đóng một không làm hở auth bên kia. Chưa production permissions/provisioning, field network/control, signed OTA/health, QEMU/board/HIL hoặc Manager config save/reset endpoint.
