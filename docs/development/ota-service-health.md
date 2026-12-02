# OTA U2.2B1: chuyển health service thành proof

Ngày01/12/2026, theo [kế hoạch U2.2](ota-confirmation-owner-plan.md). Component development `sbk::edge::update_service_health` chuyển snapshot supervisor local sang `TrialHealthProof`. Chưa có file Backend/executable điều phối OTA, chưa cài slot/confirm bootloader hoặc RAUC; B2 còn mở.

## Nguồn dữ liệu và ownership

Manager/Runtime/Connector vẫn là owner của trạng thái tương ứng. Reporter stdout opt-in version1 bổ sung scope typed; supervisor chỉ đọc stdout của child đã launch, giữ sequence/sample gốc. Status schema1 thêm `supervisor_instance` (UUID ngẫu nhiên mỗi process) và producer `sequence` trong từng health. Không bỏ field cũ; reader cũ chưa opt-in không cần thay đổi. Không đổi IPC Protobuf, config store hoặc SQLite archive layout.

| Reporter | Trường bổ sung | Nguồn |
| --- | --- | --- |
| Manager | hardware_sha256, site_epoch/site_generation/site_revision | HardwareProfile đã validate và immutable primary Config owner view |
| Runtime | hardware_sha256 | HardwareProfile thực sự được Runtime start |
| Connector | archive_schema=1, archive_identity/archive_address/archive_profile | Station/schema/profile đã dùng mở archive và listener; faults của archive vẫn chặn health |

Các trường polling config_epoch/config_generation/revision, runtime_epoch và time_epoch/time_generation giữ nghĩa cũ. Site revision và polling revision thuộc hai owner/version riêng. Không lấy persistent config binding bằng cách tách chuỗi diagnostic `generation`.

Adapter serial, không thread hoặc I/O. Caller truyền bytes từ kênh local tin cậy và CLOCK_MONOTONIC/BOOTTIME cùng boot. Cặp adapter/owner nên cùng process lifetime; adapter không lưu high-water qua reboot. Caller phải dùng owner tick khi adapter trả duplicate, không observe lại proof cũ. Mọi rejection trả negative proof để xóa probation ngay, không cần chờ TTL. Negative proof thiếu reporter/graph hợp lệ có chủ đích: nó chỉ thu hồi health, không cấp permit.

Status file lab là nguồn test, không là API admit job. Production phải bảo vệ kênh/credentials/pinned instance và lấy expected binding từ trusted Backend/manifest/catalog. `service_context()` chỉ trích metadata đã kiểm kiểu/quan hệ; không cấp quyền OTA hoặc chứng minh chữ ký/compatible/fallback. Development probe `sbk-edge-ota-health-probe SNAPSHOT_FILE` chỉ đọc; không có Backend, journal hoặc action.

## Binding v1 và freshness

Hardware SHA256 Manager/Runtime phải bằng nhau. Manager/Runtime cùng polling epoch/generation/revision; Connector phải đọc đúng runtime_epoch/revision. Khi dùng time scope, Manager/Connector phải cùng epoch/generation; require_time=true cần Manager time_valid và Connector time_ready.

Digest SHA256 trên JSON array compact UTF-8 (không whitespace), thứ tự sau là contract của development adapter:

- Config: `["sbk.edge.ota-service-config.v1",site_epoch,site_generation,site_revision,config_epoch,config_generation,revision]`.
- Data: `["sbk.edge.ota-service-data.v1",archive_schema,archive_identity,archive_address,archive_profile]`.
- Graph: `["sbk.edge.ota-service-graph.v1",supervisor_instance,["manager",pid,scope],["runtime",pid,scope],["connector",pid,scope]]`; scope object serialize theo thứ tự key của nlohmann/json.

Config/data này phủ các owner đã có trong composition lab; chưa là full migration/rollback catalog production. Immutable generation là identity phiên bản cấu hình đã commit, không hash lại mutable file của service khác. Data digest gắn schema/station/profile, không hash nội dung telemetry/cursor đang đổi. Không dùng digest lab này để mở install production.

Parser cap16KiB, depth12, ba component required, tối đa8 service/16scope/16check, kiểm duplicate JSON key, integer/hex/identity/profile/sample bounds; lỗi fail closed. Clock/sample không lấy UTC. Original sample của proof là **min ba producer samples**; không thay bằng lúc supervisor publish hoặc updater đọc. TTL exclusive theo TrialPolicy, tương lai bị từ chối. Producer sequence phải tăng, timestamp không lùi; cùng sequence mà scope/check/sample đổi là replay. PID/supervisor instance mới nhận sequence mới, graph đổi bắt full probation.

Scope key ngoài tập hỗ trợ phải nâng adapter trước khi sử dụng; không tự nhận owner mới. Check boolean bổ sung có thể được transport giữ lại nhưng giá trị false luôn thu hồi health, kể cả adapter chưa biết tên check; riêng time_valid/time_ready tuân theo require_time đã admit. Review có regression tái hiện việc bỏ qua check mới bị lỗi và scope chưa hỗ trợ, sau đó sửa fail closed. Hash failure cũng trả negative thay vì giữ permit trước đó.

T2B2 thêm optional Manager-owned full tuple time_policy_store/epoch/generation/revision,
chỉ hợp lệ khi có boolean time_policy_applied; true bắt buộc đủ tuple. Revision là
integer dương, IDs32hex/nonzero. Partial/wrong producer/type reject. Khi có tuple,
service config digest append `["sbk.edge.time-policy.v1",store,epoch,generation,revision]`;
raw legacy digest giữ nguyên. False/pending revoke dù require_time=false; chất lượng
UTC đổi generation không đổi policy digest. Field support và digest này chưa là
time-policy storage catalog/reader-floor/physical pin hoặc install authority.

Chỉ phát healthy proof tiếp khi cả ba producer đã tiến triển so với lần emit trước (hoặc graph/instance đổi hợp lệ). Poll trùng/tiến triển một phần trả duplicate và không tạo sequence/sample mới. Negative hiện tại (maintenance/paused/not ready/unavailable/check false/time mismatch), missing/malformed/context mismatch hoặc replay đều thu hồi probation. Adapter đối chiếu expected hardware/config/data của binding được inject; không tự sửa binding để làm vừa snapshot.

## Kiểm thử và giới hạn

`ServiceHealthTest.*` kiểm duplicate/partial sequence, min sample/TTL, replay, restart/graph/probation, maintenance, binding/time/storage mismatch và parser bounds. `service-health-contract` kiểm typed scope/sequence được supervisor giữ nguyên. `gateway-ota-health-process` dùng actual Manager/Runtime/Connector với UID riêng, đọc snapshot thật qua probe C++, đối chiếu config/data digest độc lập bằng Python, kiểm time expired/invalid, SIGSTOP Manager/Runtime, fallback/reset/restart. Probe đọc mỗi pha riêng; full temporal window được unit kiểm, chưa là owner/Backend chạy cùng service.

Lệnh native:

```sh
cmake --build NATIVE_BUILD --target sbk-edge-ota-service-health-tests sbk-edge-ota-health-probe sbk-edge-manager-config-lab sbk-edge-runtime-service sbk-edge-connector -j2
ctest --test-dir NATIVE_BUILD -R '^ServiceHealthTest|service-health-contract|gateway-ota-health-process' --output-on-failure
```

Test process cần root trong Linux lab để drop UID, nonroot skip77, không sửa account database/mạng/clock host. Evidence `build/evidence/ota-u22-service-health/`; chỉ ghi kết quả sau khi thực chạy. B2 sẽ nối journal/ConfirmationOwner/file Backend, recovery/lost ACK/reboot và package/QEMU256MiB hai Ethernet; chưa nhận B1 pass là U2.2 hoàn tất. Tunnel/board/real A/B tiếp tục hoãn.

Checkpoint B1: Debug13/13 (12 unit+1 supervisor contract), ASan/UBSan12/12 halt-on-error; gateway-ota-health-process source cuối1/1,82,24 giây, không skip; ARM64 Release adapter/ba executable compile đạt. Process kiểm7 phase healthy+2 fallback từ chối và4 fault (time expired/invalid,Manager/Runtime stall), gồm typed metadata từ actual DB/config/profile owners. Hai regression source trước sửa fail đúng, sau sửa pass. Không chạy full matrix hoặc QEMU cho B1; B2 mới gom integration/full Debug/package/QEMU.

Source manifest16 input SHA256 `75008005e5c4f9d15f0e8189f3cef0425c5290ab22155daa4a0998ec16766928` đã verify16/16; `artifacts.sha256` lưu checksum binary Debug/ARM64 đã build. HEAD nền7be9156 với local changes, chưa commit/push/hosted CI mới. Artifact ARM64 ở mốc này là compile output, chưa là package hoặc guest runtime evidence.
