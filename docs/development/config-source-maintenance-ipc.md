# Source maintenance qua Manager IPC

Theo [plan](ota-config-source-maintenance-ipc-plan.md), mở rộng
[native maintenance](config-source-maintenance.md). CP1 native ngày04/12/2026
đã đạt; production provider và QEMU vẫn là gate riêng bên dưới.

Feature `manager.config.source-maintenance.v1` cần branches.v1/offer20KiB;
client/server opt-in mặc định false và role512 source_maintenance_operator riêng.
Role256 branch_operator hoặc network_owner không tự có quyền này. Peer512 có
base framing nhưng không được prepare/query branch cũ nếu không có role256.
Native authority còn phải cấp default-deny hold/release và kiểm lại trong I/O.
Authenticated peer không tự có reader-floor2 hoặc Root job authority.

Giữ payload tags62/63, thêm actions4/5/6 hold_source/release_source/query_maintenance
chỉ dưới feature mới. Request fields6 registry_revision/7 active_expected chỉ
cho hold/release; reply fields8 registry_revision/9 maintenance chỉ cho actions
mới. Golden/header/minor/tag legacy giữ nguyên; old decoder không bị gửi payload
mới trước negotiation. Descriptor thay đổi có chủ đích.

Hold có canonical plan/hash, operation=plan.operation, trace, registry revision
CAS và active expected=plan.source. Release có operation/trace riêng, active
expected có thể là child B. Query không có plan/trace/revision/active_expected,
có optional expected hash. Nó trả current record: inner operation có thể khác
outer correlation ID khi không pin hash; consumer phải so job/plan trước dùng.
Prepare/recover cùng plan giữ actor/source/trace của hold; transport request ID
có thể đổi. Không tự mint durable trace mới khi retry/reconnect hoặc chuyển
từ hold sang prepare. Release có durable trace riêng.

Admitted chỉ enqueue, không là hold persisted. Query đợi native write cùng Owner
hoàn tất; trả original worker sample/producer, registry revision, actual active
branch/version và durable hold/release metadata. source_verified chỉ true khi
source=active branch, expected=actual version, store/bundle ready, không blocked
và chưa release. B release A trả actual B, held source A, source_verified=false.
Không có raw config/secret/path/serialized lease trong reply.

Reuse native-write4/pending-query8, Owner mutation4/completion16/payload512KiB;
request20KiB/plan16KiB/reply4KiB và TTL5s. Native metadata job admission5s.
Closed socket/lost reply/timeout không release. Pending query bind principal/
auth/transport/request/payload/deadline và final admission; restart đổi producer.
Worker sample không được thay bằng polling time. libs/ipc không phụ thuộc
Manager/storage, adapter ở apps/manager chuyển request vào serial worker.

Observation chưa là Root lease. Production job/readers/whole-job reservation/
fresh source proof/provider/privileged foreground/reader floor2/pending intent
recovery và ARM/QEMU còn mở. CP1 sẽ gom codec/role/negotiation/descriptor/golden,
actual ZeroMQ hold→prepare→Root publish→release, reconnect/restart/revoke/source
mismatch/child release và native regression. Lab Root lease không là NOR effect,
boot A/B hoặc board/HIL pass.

## Kết quả CP1 ngày04/12/2026

**315/315 native**: Manager IPC110/Owner157/registry24/publisher14/bootstrap10;
schema contract1/1. Group build295,204s; IPC13,929s, Owner32,233s. UID65534
rerun63/63 (wire16/Owner branch47), không cộng thành distinct cases mới.
Actual ZeroMQ profile256MiB kiểm hold→prepare→Root metadata gate→release,
socket/Owner restart, revoked RPC mapping, wrong source version và child B
release A bằng actual B version. Root gate authority trong fixture vẫn explicit
Lab lease, không positive NOR effect hoặc production provider.

Legacy hello/golden và decoder tests đã chạy trong IPC110. New actions/fields
chỉ selected khi có feature/role riêng. Protoc36.2 đã kiểm theo CMake contract;
SHA92255836... và schema/source manifest tại
`build/evidence/config-source-maintenance-ipc/schema/`. Whole descriptor SHA
`accbf13250e691502413fd790f7569dc56ead466151772859e1b1092651a8b60`.
Source32 SHA/cache/artifact/XML/log và nonroot report ở
`build/evidence/config-source-maintenance-ipc/attempt1/`, source không đổi.

Native group disk guard floor3,75GiB/growth16MiB không dừng; C trong group từ
4.067.102.720B đến4.070.395.904B. Đây là guard giới hạn tăng nhỏ hơn, không hạ
floor hoặc image/QEMU6GiB gate. Nonroot chỉ chạy binary cũ, không build/image.
Không full matrix/ASan/TSan/ARM/QEMU/CI/commit/push mới. RL09/P0 vẫn mở:
actual Root job/readers/reservation provider, privileged foreground và pending
activation-intent recovery phải nối trước tích hợp/boot nghiệm thu code mới.
