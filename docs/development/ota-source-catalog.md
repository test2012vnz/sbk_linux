# C4B2 — actual source capture của updater

Đã chốt CP1 Debug ngày01/12/2026 theo [kế hoạch](ota-source-catalog-plan.md).
Đây là metadata contributor cho OTA, chưa là production admission, complete
catalog, physical pin hoặc A/B backend. Kết quả host, sanitizer và guest được ghi
riêng; checkpoint này không có lượt ASan/ARM/QEMU mới.

## Startup receipt

`config::describe_startup(raw, schema_id, schema_version)` tạo metadata nhỏ có SHA256
của đúng raw bytes, cap16KiB/ID64/version1..65535. Helper không tự validate JSON,
business config hoặc quyền owner. Caller parse/validate cùng bytes trước khi publish.
Manager run-config, Runtime service và Connector thêm `startup` vào READY với ba
field schema_id/schema_version/sha256; không read file lần hai hoặc export nội dung/
path/secret. IDs main config là sbk.manager.run-config1..2, sbk.runtime.run-config1
và sbk.connector.run-config1. Runtime startup version phải integer, không nhận1.0.

Supervisor chỉ nhận receipt từ stdout READY đúng component/child đang chạy, kiểm
closed shape/type/schema/hash và giữ theo PID hiện tại. Clear khi launch/start
failed/exit/restart; stderr không cấp receipt. Status có metadata nhưng receipt
không tự làm health/ready tốt lên. Legacy READY không receipt vẫn chạy; source
capture yêu cầu startup thì unavailable. Applied startup hash chưa chứng minh
persisted file không thay sau đó, không bao phủ bindings/device profile/credential
hoặc update-platform. Target/prepare phải kiểm persisted inventory và file pins.

Root Supervisor status thêm sampled_ms integer monotonic tại lúc publish registry.
Consumer cũ vẫn đọc các field hiện hữu; mode source capture mới yêu cầu field này,
không thay bằng receive time khi nguồn cũ thiếu. Timestamp của service health trong
services giữ nguyên. Original registry sample nói Supervisor vừa quan sát mapping
child/receipt, không nói worker vừa tiến triển I/O hoặc thiết bị vừa có telemetry.

## File backend metadata

`FileTrialBackend::inspect_storage(window)` dùng ledger hiện tại/cùng serial owner
và root lock, không gọi open/reconcile có cleanup/sync. Chỉ current ready, root có
đúng owner.lock/backend.json, không backend.next/unknown object; đọc bounded4KiB,
kiểm envelope/checksum/typed exact current/fingerprint và platform context trước/
sau. Trả format1/revision/phase/raw record SHA/canonical admitted-content SHA và
sample/deadline≤500ms. Raw whitespace đổi record SHA nhưng typed current giữ.
Mất/corrupt/foreign older/temp/unsafe làm không có metadata, không tạo hoặc xóa
file. Expired/cancel/suspend/changed context không có metadata. No write/cleanup/
fsync hoặc confirm/rollback side effect; file marker vẫn là LAB model.

## Collector và projection

`StorageSourceCollector` sở hữu một sequence/instance, mượn cùng ManagerCatalogClient,
TrialJournal, FileTrialBackend và control-root adapter của updater. Caller serialize,
các dependencies sống lâu hơn collector. Một existing Manager connection require
archive và managed time-policy; không context/thread/listener riêng cho mỗi source.
Bounded read journal/backend trước và sau remote capture, exact revision/raw SHA
không đổi; đọc lại control/admission.json và exact typed content khớp immutable
admission/fingerprint của ledger, lấy raw SHA riêng. Không ghi dữ liệu ở capture.

Original window tổng≤500ms, cancellation và boot phải đúng. Startup source lấy từ
trusted local Supervisor input, bind supervisor instance/PIDs/healthy ready và
original registry publication sampled_ms; registry sample≥500ms cũ không được dùng
lại. Đây là nguồn metadata cấu hình theo child lifetime, không thay timestamp/progress
của worker. Heartbeat các service phát1s và vẫn giữ timestamp/age/timeout riêng;
không lấy min heartbeat để ép ba worker đồng pha trong500ms. Remote deadline
trừ thời gian local reads và rounding, không renew500ms sau I/O. UpdateWindow::contains
cho phép dùng chung clock policy với sample/live; collector so cả original issued
và sample trước/sau để bắt clock regression/discontinuity. valid_until là min của
mọi nguồn và original deadline. Kernel I/O không bị cưỡng bức ngắt khi deadline hết.

Projection nhận active metadata và, từ C4C2, required actual config inventory từ
owner: sbk.config.site/network, sbk.polling, sbk.config.time. Archive gồm schema/
lineage, updater state gồm journal/ledger/admission. Cross-check config/data binding
với Supervisor context chỉ để phát hiện CAS mismatch; health hash không thay actual
storage facts. Missing/unknown/extra document/schema/source hoặc binding lệch không
thành partial success. Không suy operations/binding/reset/retained format từ active
store version: [C4C2](ota-inventory-ipc.md) scan trên worker và chuyển actual
min/max hoặc known absence qua negotiated feature; legacy pure projection thiếu
summary vẫn không thành physical-inventory proof, collector mới không chấp nhận.

## Development command

```text
sbk-edge-update-lab --development-file-backend CONTROL JOURNAL BACKEND [--enroll] [--fault-after-effect] [--catalog-config FILE]
```

FILE là JSON closed schema_version1/hardware/endpoint/keys, cap8KiB, absolute
canonical paths. Nó là local LAB bootstrap, không API ghi hoặc update-platform
production. Stdin `storage-catalog` trả event update_source_catalog với request
input_sequence; trước healthy/enrolled sources hoặc khi thiếu config/source thì
ready:false. Report thành công giữ updater instance/sequence/boot, Supervisor/PIDs,
Manager instance, raw local hashes, startup metadata và exact known format facts.
Không document body/key/secret hoặc lệnh điều khiển. Mỗi capture là giá trị riêng,
không cache success cũ; caller phải revalidate lifetime/CAS trước mọi effect.

`manager-catalog` trả event update_manager_catalog theo formatter/capture bốn nguồn
của standalone mode, dùng **cùng ManagerCatalogClient** trong file-backend process.
Nó đọc được trước health/enroll vì không cần mở journal để query Manager. Thông tin
startup `storage_catalog_enabled` chỉ nói bootstrap có collector, không cấp authority.
Khi Manager capture lỗi, storage-catalog thêm manager_failure để phân biệt đúng tầng.

Profile256MiB giữ một session/principal. Oracle tích hợp dùng chung updater transport
thay vì mở thêm catalog process cùng key, nên diagnostic query và composite capture
tuần tự qua một session. Sau process restart, parent fixture retry metadata qua
healthy() bounded8s cho old idle session hết5s; mỗi capture riêng vẫn≤500ms, không
tăng cap, renew request hoặc lấy cache cũ làm success. Chế độ standalone cũ giữ
nguyên cho các component tests. Khi shared mode, hai trường PSS updater/catalog
trỏ cùng PID và không được cộng như hai process độc lập.

Fixture unified launch dùng đúng catalog identity đã provision: UID21005,
supplemental group21001 để traverse Manager endpoint0750, capabilities rỗng và
no-new-privileges. Default file-only vẫn groups rỗng. Không mở rộng ACL/key vault
hoặc cho updater tự nâng quyền. Probe endpoint không server phân biệt được lỗi
quyền trước/sau; positive IPC được kiểm bằng gateway thật. Transport hiện gộp
exception lúc mở endpoint thành clock_unavailable, nên nhãn clock ở trường hợp
thiếu group không chứng minh clock discontinuity. Hạn chế diagnostic này còn mở;
clock guard, deadline và session cap không được nới để vượt lỗi.

`catalog_complete:false`, `persisted_startup_verified:false`, `install_authority:false`
luôn giữ. C4C2 thành công mới trả `control_and_retained_inventory:true` cùng actual
config inventory hashes/counts/ranges; failure giữ false. Main receipts
và năm owner không thay protected required-source policy/reader floors/retention/
stable updater lineage/platform/signed installed current-fallback proof. C4C và
maintenance/prepare/admission/U3D real inactive install/trial/rollback vẫn còn mở.

## Checkpoint

Source/test/technical của cả nhóm được viết trước incremental Debug build và
unit/process/gateway subset ở CP1. Compile/test lỗi được sửa rồi chỉ rebuild/rerun
phần bị ảnh hưởng; không lặp matrix cho mỗi sửa nhỏ. [Final verification](../../build/evidence/ota-c4b2-source-catalog/verification.json)
khóa559 source inputs SHA`e66fced809316b0303fb185235b2eaedf77c0c52f66ebd1c2ed2ae0f17ddc288`.
**126 unit và tám process/gateway cases** đạt theo các snapshot liên quan:113 unit
không đổi dùng lại r2, source12/session1 dùng r4, Supervisor3 dùng r3, legacy IPC3
dùng r4, updater/default và gateway dùng r5. Collector đối chiếu inputs/binary
hash trước/sau; đây không phải một lượt full CTest trên toàn cây hiện tại.

Gateway native đạt104,249s: năm owner, startup schema/raw SHA/PID so với actual
Supervisor và file cấu hình đã launch; journal/backend/admission/config hashes
được đối chiếu độc lập. Hai pha enrolled/process_resumed đạt; updater instance
đổi sau restart, lost ACK exit86 phục hồi từ receipt với zero confirm dispatch.
UID/group/cap/NNP và bảy permission denials giữ; archive fault0/quota=false.
Sampled updater PSS12241KiB trên native host, không là reservation/peak hoặc bằng
chứng RAM256MiB guest/board. Mọi job/collector đã terminal, source freeze đã nhả.

Chưa chạy ASan/TSan/ARM/Release/full Debug/QEMU guest hoặc signed16 mới ở đợt này;
gom theo boundary ở CP2 khi target integration ổn định. Golden storage MODEL mới
có physical IDs đúng owner hiện tại và updater ledger/admission, startup
declarations6; raw fixture/bundle/signature evidence4 declarations của C4A giữ
riêng, không sửa lại kết quả cũ. [Chính sách gom kiểm thử](testing-checkpoints.md).

Manager legacy facts là immutable active owner metadata. [C4C1 actual storage inventory](ota-config-inventory.md)
đã có scan read-only FileConfigStore; [C4C2](ota-inventory-ipc.md) nối worker/IPC/
collector với required capability cho ba config owners. Whole-catalog vẫn thiếu
protected required-source/platform và signed installed current/fallback, persisted
startup, retention/pins/maintenance/prepare/U3D. Kết quả CP1 C4B2 phía trên giữ
snapshot lịch sử, không thay kết quả kiểm source C4C2.
C4C1 đã gom tối ưu parse startup cùng nhóm inventory: file-only bỏ lần parse
startup thừa, unified dùng validated inventory context khi có; parse fail/legacy
vẫn theo service_context. Native updater/gateway regression trên binary mới đạt,
không claim benchmark tốc độ từ việc bỏ parse này hoặc guest mới pass.
