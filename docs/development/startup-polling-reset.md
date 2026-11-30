# Startup theo LAN và factory reset nhóm cấu hình

Theo [kế hoạch](startup-polling-reset-plan.md) ngày 30/11/2026. Composition development native/QEMU 256 MiB, hai Ethernet WAN/LAN, production guard giữ nguyên và tunnel hoãn. Kết quả thực tế ghi riêng trong plan/SESSION.

## Startup và gate mạng

Service có optional `requires` là danh sách ID phải ready trước lần start. Validate ID thiếu/trùng/cycle trước spawn bất kỳ child. Runtime mẫu chờ Manager; Connector chờ Runtime. Đây là dependency startup, không dừng service đang khỏe chỉ vì dependency restart. IPC quality/epoch tiếp tục xử lý mất nguồn dữ liệu.

Validation luôn hoạt động, kể cả Python `-O`/`PYTHONOPTIMIZE`. Deployment tối đa 256 KiB; marker tối đa 8 KiB; cả hai phải là regular file và leaf không là symlink. Một `flock` trên file `<maintenance_file>.lock` (hoặc `<status_file>.lock` nếu không có maintenance) giữ ownership suốt vòng đời supervisor và teardown child. Không xóa lock file để đổi owner. Config/status/marker không được trùng đường dẫn chuẩn hóa. Thư mục chứa các file này là private của deployment; đây chưa là sandbox production.

Optional `network_ready` gồm interface và IPv4 canonical. Supervisor chỉ đọc `SIOCGIFFLAGS`/`SIOCGIFADDR`, yêu cầu interface UP và primary IPv4 đúng, kiểm khoảng 100 ms. Chưa có LAN thì không spawn, không tiêu restart budget. Gate mất thì SIGTERM service, sau tám giây mới kill nếu cần; chỉ start lại khi gate đúng. Chưa hỗ trợ chọn secondary IPv4.

Kết quả gate được dùng chung cho các service có cùng interface/address trong một vòng lặp, không cache qua vòng sau. Khi start child mới, provider phải còn process sống, không pause/terminating và gate còn đúng; readiness cache riêng không đủ. Chỉ stdout được cập nhật readiness/reset proof, stderr là log. Runtime status phải có đủ năm trường uint64; event thiếu/sai field làm mất readiness thay vì làm supervisor thoát. Runtime có active revision và đã recovery sang confirmed vẫn ready dù desired không apply được (`applied=0`); failures/recoveries và desired/active revision vẫn giữ riêng để consumer thấy lỗi cấu hình mới.

WAN DHCP không là dependency của listener LAN. Supervisor không sửa NIC/route/firewall; gate không chứng minh policy hoặc TLS đã nghiệm thu. Connector vẫn kiểm interface/address và bind zone như trước. Deployment materialize tên interface từ binding; tên trong sample không là hard-code business logic.

## Maintenance qua restart

Deployment reset có `maintenance_file` trên volume data private, cùng đường dẫn Manager. Trusted control pipe nhận `{"action":"maintenance","enabled":true,"services":["runtime","connector"]}`. Supervisor tạo token mới, atomic write/fsync marker và directory **trước** khi dừng child. Marker không phải file status ephemeral.

Marker `held` lưu schema/token/services. Tất cả child pause đã thoát thì ghi `quiesced` với boot ID và PID supervisor. Khi supervisor/guest restart, các service đó vẫn pause từ bootstrap; proof được cập nhật cho boot/PID mới khi không có child đang chạy.

Intent còn lưu boot gốc và PID/start-time từ procfs của các child cần dừng. Supervisor mới trong cùng boot phải chờ các identity này thoát trước khi nhận marker và start Manager; tránh công bố quiesced khi child cũ còn shutdown sau parent-death signal. PID trùng nhưng start-time khác không được coi là owner cũ. Đổi boot loại identity của kernel trước. Không gửi kill theo PID cũ; orphan không chịu thoát giữ fail-closed để operator xử lý. Proof được persist trước khi Manager mới có thể đọc nó.

Chỉ output `factory_reset` của `reset_owner` (mặc định Manager), đúng token và outcome completed/aborted mới cho phép `enabled:false`. Pending không release. Xóa marker và sync directory trước resume. Token cũ không release maintenance mới. Đây là trusted local protocol, chưa là Web API hoặc permission model production.

Marker rỗng, falsy JSON hoặc token/phase/member sai đều chặn startup; không coi như maintenance vắng mặt. Reset owner không được nằm trong danh sách pause. Marker chỉ đổi trong memory sau durable write thành công. Lỗi write/fsync/rename/unlink/sync-directory là lỗi supervisor: teardown child và giữ đường phục hồi, không trả như control command bị từ chối rồi chạy tiếp với trạng thái durability chưa rõ. File tạm dùng full filename thêm `.new`, tránh va chạm do cùng stem khác suffix. Proof terminal lặp đúng token không ghi marker lại.

Status thêm `paused` mỗi service và `maintenance` ở cấp deployment. Status không fsync heartbeat; deployment mẫu đặt file này ở `/run` để tránh ghi định kỳ vào eMMC. Harness có thể đặt trong scratch workspace. Maintenance cần volume data bền vững, chỉ ghi khi transition.

## Polling participant và journal

`PollingConfigOwner` triển khai `ResetParticipant` cùng Handler IPC. Session gắn owner instance. `step()` enqueue/poll một job trên disk worker serial, không I/O trong callback. Queue giữ cap bốn job; reset control lock ngắn, không chờ fsync.

Quiesce dựng fence chặn save/Get/receipt mới, drain job đã nhận. Purge dùng `FileConfigStore::prepare_reset/advance_reset` trên cùng root/lock. Secondary journal gắn operation của reset cha, parent store/old/new epoch qua catalog digest; target là epoch mới của cha, revision 1. Factory polling phải validate theo hardware/catalog. Không unlink root hoặc overwrite file active để mô phỏng reset.

Backend reset v3 dọn generation/confirmed/pin/operation cũ. Verify kiểm completed/current epoch và confirmed rỗng. Mở lại secondary pending giữ fence và resume đúng parent operation/epoch với session/attempt mới. Sai linkage không dùng journal cũ để reset dữ liệu mới.

`finish_attempt(pending)` giữ fence. Completed chỉ mở view sau publication trên worker; abort trước intent chỉ mở lại khi backend không pending. CAS/receipt trước reset không áp dụng sang epoch mới. Immutable pointer lịch sử caller đã giữ vẫn giữ lifetime, không bị sửa thành payload epoch mới.

Completion dùng một control slot riêng có giới hạn, không cạnh tranh credit với queue bốn disk job. Worker drain job đã nhận rồi xử lý completion. Mỗi quiesce mới tăng generation; completion cũ kiểm generation trước và sau publication nên không clear fence của attempt mới. Purge/verify phải có quiesce thành công với cùng operation/attempt/manager/store/epoch; step enum lạ bị từ chối. Save đang fenced trả maintenance ngay, đồng thời worker vẫn kiểm lại fence để chặn race sau enqueue. Disk I/O/publication không chạy trong reset state lock. Contract caller vẫn là coordinator serial; `finish_attempt` không phải API cho callback tùy ý từ nhiều transaction đồng thời.

Cap vẫn bốn generation. GC trước prepare giữ active/confirmed/pin, dọn generation không tham chiếu để có chỗ stage factory. Save capacity được GC/retry tối đa một lần với cùng CAS/operation ID. Không tăng quota hoặc xóa confirmed để né lỗi. Lỗi GC/store giữ unavailable/fence theo backend, cần recovery.

## Entry point và scope reset

Manager foreground development có `maintenance_file` dùng `GatewayResetEnvironment`. Catalog gồm config_store/runtime_safety/polling_store; site/network và polling là dữ liệu reset. Hardware/catalog/binding, identity/keys và archive giữ nguyên trong scope này. Reset archive/account/credential hoặc toàn sản phẩm cần owner/catalog bổ sung.

CLI local `factory-reset` đọc proof bounded, kiểm boot ID, supervisor PID bằng PID cha hiện tại, token và cả Runtime/Connector trong danh sách pause. Admission cache là atomic permit, callback không đọc file trong state lock. Safety participant dựa proof supervisor đã dừng child. Operation/trace dùng token để tránh trùng ID qua reboot.

Admission và safety receipt kiểm operation đúng token. Lease giữ generation permit đã nhận; đổi token hoặc proof không hợp lệ thu hồi lease cũ. Refresh cùng token giữ lease hiện tại. Bootstrap chỉ phát completed nếu operation trong journal bằng token maintenance; kết quả completed cũ không xác nhận maintenance mới. Marker aborted chỉ được phục hồi release khi primary idle hoặc completed của operation khác, không mở pending journal. CLI retry khi primary pending và không còn authoritative view trả pending, không gọi accessor yêu cầu view rồi làm Manager thoát.

Business entry vẫn là **`ConfigOwner::factory_reset`**. Không thêm protobuf reset hoặc reset hai store tuần tự ngoài coordinator. Primary ghi intent/epoch, gọi quiesce/purge/verify polling rồi mới completed. Polling publication được chờ trước reply. Local site session được register lại; harness stop/recreate network participant trước apply mạng sau reset.

Primary pending khi bootstrap thì Manager chỉ báo listening sau recovery completed. Supervisor giữ pause tới kết quả cuối. Secondary pending không được initialize lại để chữa lỗi. Proof/catalog/default sai giữ unavailable/maintenance.

Kết quả completed/recovered chờ polling publication có authoritative view trước khi trả, bao gồm bootstrap. Nếu publication không thành công, Manager restart/recovery thay vì báo success thiếu secondary state. Bootstrap và CLI cùng xuất site/polling epoch và polling revision để kiểm chứng liên kết hai store.

Khi maintenance marker còn tồn tại, polling owner bootstrap với fence kể cả secondary journal đã completed. Primary completed/recovered mới release publication. Test kill Manager sau completed nhưng trước release kiểm cửa sổ này. Polling tick loại slot/phase apply cũ khi fence hoặc version/epoch đổi; không giữ applied của epoch trước reset. Worker dùng một deadline ba giây cho cả lần tiến secondary journal, không gia hạn deadline sau mỗi phase.

Proof là claim của trusted development supervisor, chưa thay loại trừ OTA/trial/migration hoặc permission-separated production init. GPIO giữ 10 giây và board safety vẫn là scope board sau; hiện integrate hàm reset software.

## Kiểm thử

Unit `sbk-edge-polling-owner-tests` kiểm low-memory cap/nhiều revision, confirmed purge, stale CAS/receipt và I/O fault sau rename/reopen pending. `supervisor-startup-maintenance` kiểm dependency/gate/pause persistence/pending release. `gateway-startup-reset-process` kiểm apply/recovery cũ, maintenance, reset hai nhóm, epoch/revision mới và key bytes không đổi.

Review ngày 30/11 bổ sung `startup-reset-review-process`: Python optimized, marker malformed, controller trùng, stdout/stderr, partial status, fallback readiness, regular-file cap/FIFO và fsync trước/sau rename. Unit điều phối worker bằng semaphore tái hiện completion cũ xen quiesce mới và kiểm lease theo operation. Process native gây lỗi secondary store, retry pending rồi kill/reopen Manager để phục hồi; tiếp tục reset lần hai sau commissioning để bắt completed cũ.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --startup-polling-reset BUILD HOST_PROTOC HOST_PROTOC_SHA256
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --startup-polling-reset BUILD KERNEL_RELEASE NEW_EVIDENCE
```

QEMU dùng binary từ package, kiểm Connector chưa có PID/restart khi LAN chưa apply, LAN telemetry, WAN deny/down/up, LAN gate đóng rồi mở khi LAN được apply lại. Runtime giữ PID qua LAN mất/khôi phục. Boot đầu còn kill Connector khi Runtime dùng confirmed fallback, rồi reset hai lần với token/epoch mới; epoch/default cuối giữ ở boot sau trên cùng data image. Restart Connector do fault injection phải được tính riêng (một ở boot đầu, không ở boot sau); không tính lần stop/start có chủ đích vì LAN gate như crash. Gate RAM/không swap/OOM giữ nguyên. Reboot sạch không chứng minh mất nguồn eMMC, GPIO, board/HIL hoặc init production. Evidence của review nằm trong [báo cáo](startup-polling-reset-review-2026-11-30.md).
