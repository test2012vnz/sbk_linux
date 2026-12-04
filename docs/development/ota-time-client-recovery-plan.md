# RL09 — chẩn đoán và khôi phục time IPC consumer sau lỗi sampling

Ngày04/12/2026. Trong P0 tự lập kế hoạch/tự triển khai đã được người dùng duyệt;
tiếp sau QEMU health-capacity r1 thất bại step2. Không tự commit/push, không
ghi board/host block device; giữ QEMU256MiB/haiWAN-LAN/tunnel sau.

## Bằng chứng và giới hạn kết luận

R1 đã terminal exit1/753,528s, không timeout/disk guard/orphan. Step0/1 verified;
cold boot step2 cũng có actual native health confirmation/receipt, sau đó
Connector `time_ready=false` quá6s trong lúc Manager time_valid còn healthy.
Lỗi xảy ra ở InstalledHealth.settled sau action cài generation2, chưa full
five-boot pass. Không sửa/khởi động lại hoặc nhận r1 là pass.

Mã hiện tại latch ClockFailure sau3missing/overwide samples; ManagerConfig
client worker dừng. TimeClient giữ client đã dừng mãi và không có diagnostics
để phân biệt transport/snapshot. Đây là thiếu lifecycle recovery có thể chứng
minh bằng deterministic injected clock, **chưa đủ log nói đó chắc chắn là nguyên
nhân r1**. Cần ghi thêm failure diagnostics rồi dùng checkpoint mới xác nhận.

## Phạm vi và cách sửa

1. Public readonly ClockFailure diagnostic enum/getters cho manager IPC client/
   server, dùng chính atomic failure hiện có; giữ các giá trị/latched guard,
   bracket1ms/discontinuity5ms, identity/nonce/deadline và wire protocol.
2. TimeClient chỉ retire/stop client cũ và tạo session mới với bounded backoff
   khi nguyên nhân là sample_unavailable/bracket_too_wide. Tối đa4consecutive
   restart/incident; fresh accepted TimeStatus mới reset budget. Không tự phục
   hồi identity/discontinuity/invalid sample/unknown fault. Xóa published view,
   giữ anti-replay latest để equal/older sequence không hồi trust; không replay
   queued control. Time consumer chỉ GetTimeStatus và archive catalog.
   ArchivePublisher nếu attach được tạo lại cùng real worker/hardware binding,
   không giữ clock guard đã fail, không mở DB/transport thứ hai ngoài owner.
   Giữ một continuity guard/boot+namespace anchor xuyên suốt lifetime consumer,
   kể cả lúc thay Client/Publisher; transient sample không xóa baseline. Vì vậy
   suspend/identity thay đổi trong recovery window vẫn fail closed. Phân loại
   cả publisher clock failure trước khi cho phép thay publisher.
3. Thêm bounded metadata diagnostic trong fixture CLI của Connector/Manager và
   failure observer của LAB: errors/clock cause/restarts/sample age/sequence,
   Manager time status/transport và archive publisher. Không log key/config
   bytes, không nới deadline6s/validity1500ms để nhận pass.

Files: libs/ipc/time.hpp, transport/internal.hpp, manager_config client/server
headers/cpp; apps/connector/time_client.hpp/main.cpp, apps/manager/config_ipc_lab.cpp;
tests/unit/connector hoặc IPC target +CMake include đúng tầng, integration
gateway_action_health.py/gateway_image_boot.py và observer tests. Technical/
SESSION cùng batch. C++ static consumers rebuild theo dependency, không đổi
schema/feature negotiation/production command API; CLI diagnostics chỉ LAB.

## Checkpoint và triển khai tiếp

Gom code/tests rồi CP0/CP1 targeted native consumer/IPC diagnostics và existing
time process tests; clock injection missing/overwide hồi bằng fresh session,
fatal identity/discontinuity không hồi, equal sequence không refresh, quota/
backoff/stop, attached publisher lifetime và failure observer không đổi cutoff.
Memory/lifetime changes chạy ASan subset phù hợp, không full matrix mỗi file.
ARM build only affected app/helpers, tạo package mới có provenance, fresh r2
images/frozen source/cohort (không sửa r1 hoặc dùng lại source seal cũ). Xác định
r1 cause từ diagnostics/controlled repro, không gán nguyên nhân từ suy đoán.
Quiescent audit r1 trước các thay đổi tiếp và r2 sau terminal; RL09/P0 vẫn mở.

Headroom trước sanitizer/ARM/cohort mới: cache ASan hiện gần10GB, trong đó
test executables cũ chiếm phần lớn. Theo scope dọn build đã được ủy quyền,
chỉ copy/hash/verify các regular top-level sbk-edge-*-tests executables không
đang mở/chạy sang archive riêng trên D, rồi unlink đúng bản đã xác minh. Giữ
root-reader-source, manager-config, connector-time, mọi LAB actor và toàn bộ
.o/.a/dependency/source/cache flags. Không đổi path/source/dependency; CMake
sẽ relink executable đã dọn khi target đó được yêu cầu lại, không clean object.
Không coi ext4 reclaimed là Windows C reclaimed; đo actual C trước mỗi job,
giữ floor6GiB và bounded growth. Không compact/admin/block-device ở bước này.

R2 prepare dùng budget2,5GiB/floor6GiB: R1 đo actual Windows growth2.382.053.376B
(2,219GiB); budget2,5GiB còn khoảng288MiB trên số đã đo, có thể abort nếu vượt.
Không hạ floor hoặc sửa guard để nhận pass. Source/package thay đổi nhỏ; measure
package và toàn bộ16ARM artifacts trước/sau. Run QEMU vẫn floor6GiB/budget2GiB.
