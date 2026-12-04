# RL09 — source maintenance qua authenticated Manager IPC

Ngày04/12/2026, tiếp nối [native hold/release](config-source-maintenance.md).
Ủy quyền tự động P0/OTA tiếp tục áp dụng, không cần duyệt lại từng file. Đây là
kế hoạch đã triển khai CP1 native; kết quả và giới hạn tại
[technical](config-source-maintenance-ipc.md). Production provider/QEMU chưa đạt.

## Mục tiêu và phạm vi

Updater/Root actor dùng actual Manager worker để giữ cấu hình nguồn qua OTA,
query trạng thái durable qua reconnect/restart và release sau terminal job có
quyền. Request/DTO không trở thành Root job authority hoặc NOR grant. Không bật
production writer trước reader floor2, reservation và foreground composition.

Gom cùng đợt: schema/types/codec + Hello/role/feature client/server + branch
worker adapter + native source-consistency projection + wire/integration tests,
descriptor fixture và technical docs/SESSION. Files dự kiến trong
schemas/ipc/manager_config/v1/manager_config.proto, libs/ipc manager_config
types/codec/projection/client/server và public options, apps/manager
config_branch_ipc/config_owner cùng header, unit IPC branch và Manager branch
tests, docs/architecture/manager-config-ipc-contract.md, technical component.
Giữ payload tags62/63 và legacy encodings; không tạo service hoặc queue riêng.

## Contract đề xuất để triển khai

1. Feature riêng `manager.config.source-maintenance.v1`, cần đồng thời
   `manager.config.branches.v1` và branch request offer20KiB. Client/server có
   opt-in mặc định false; không dispatch khi thiếu selected feature. Role riêng
   source_maintenance_operator, không tự cấp từ branch_operator/network_owner.
   Native authority vẫn phải cấp default-deny source hold/release methods.
2. Mở rộng enum BranchAction bằng hold_source/release_source/query_maintenance
   (4/5/6) chỉ dưới feature mới. BranchRequest thêm optional registry revision
   CAS và active expected Version. Legacy actions cấm fields mới. Hold phải
   bind operation=canonical plan operation và expected=plan.source; release có
   operation riêng, active expected có thể là child B. Query không mang plan/
   trace/expected/revision, được phép yêu cầu optional expected plan hash.
3. BranchReply thêm optional maintenance record và registry revision. Record
   gồm hold operation/job/source branch/full expected version/context/reset,
   optional release operation/trace. Reply query current có thể chứa receipt
   của job trước; outer operation là correlation, record có operation riêng.
   Có actual active branch/version và source_verified từ worker: true chỉ khi
   active branch=held source, actual version=expected và registry/source không
   blocked. Không suy source ổn định chỉ từ expected version trong ledger.
4. Admitted chỉ volatile enqueue, không báo hold đã persist. Query đợi same
   owner write hoàn tất; original worker sample/producer/final admission qua
   pending response, không stamp receive-time thành progress. Giữ queue4,
   pending query8, completion16, request20KiB/plan16KiB/reply4KiB. Reuse adapter
   lifetime/cancellation/revoke/owner-restart fences. Transport closed không
   cancel hoặc release durable native job.
5. Codec closed shape/enum và structural consistency: release không được có
   cùng operation hold; actor/source giữ nguyên; source_verified chỉ hợp lệ khi
   actual tuple đúng expected, active hold chưa release. Reply record khác kiểu
   BranchRecord cũ; legacy reply phải không chứa fields mới. Feature thiếu
   phải fail rõ, không downgrade sang prepare/query cũ.

## Kiểm thử và tương thích

CP1 gom incremental IPC/Owner/publisher/bootstrap targets, không full matrix
theo từng file. Test negotiation require/off/legacy, role separation, malformed
DTO/enum/unknown/oversize/duplicate, correlation và old golden giữ nguyên;
descriptor SHA theo generator/lệnh có thật của repo. Actual ZeroMQ low-memory
profile: hold→admitted→query observed→prepare→query→Root metadata gate→release;
lost reply/reconnect/restart không release, default-deny/revoke/old sample/
producer change chặn proof; child B release A đúng actual active tuple.
Rerun UID65534 theo boundary. Không coi native Lab Root lease là production
source/readers/reservation provider hoặc QEMU boot evidence.

Sau CP1 này còn nối Root authenticated job lease/provider, actual registry-v2
reader rollout, whole-job physical reservation, pending activation intent
recovery và privileged foreground. CP2 mới ARM/QEMU256MiB/haiWAN-LAN với code
đã tích hợp. Tunnel/board/HIL giữ riêng, không ghi block host/commit/push mới.
