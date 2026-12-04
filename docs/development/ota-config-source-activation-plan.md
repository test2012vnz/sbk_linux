# RL09 — actual source proof trong Root activation

Ngày04/12/2026. Theo ủy quyền tự động P0/OTA, tiếp nối
[maintenance IPC](config-source-maintenance-ipc.md). Không tự commit/push.

## Mục tiêu, phạm vi và cách triển khai

Không dùng riêng lease boolean để suy nguồn còn bị khóa. ConfigBranchActivationGate
phải lấy actual source-maintenance observation qua authenticated Manager IPC,
so với prepared receipt và Root binding lấy từ durable install/activation intent.
Source còn thiếu/released/mismatch/aged/restarted thì không có activation permit.

Gom update-agent config_branch_activation.hpp/.cpp, native Owner/IPC integration
tests và technical/SESSION. Thêm SourceMaintenanceClient sở hữu cùng một Root
transport cho orchestration call và private typed capture. Mọi call/capture mới
invalidate source observations cũ; không mở nhiều session cùng principal để né
profile256MiB. Reuse clock/provenance implementation với prepared client, không
clone clock logic. Source capture bắt buộc features branches+maintenance.

Source proof pin canonical plan hash/op/job/source/actual version, active hold,
worker producer, boot/time-namespace/reset/generation và actual actor/trace.
Gate đối chiếu source trace/reset/producer với prepared receipt. Giữ source và
prepared observations trong private permit, deadline là min hai expiry/window.
Query lại cả hai sau metadata publication và kiểm lại trước NOR grant. Metadata
I/O có thể vượt first reply age dưới actual stable lease, nhưng không được grant
bằng aged first reply. Final metadata equality read không fsync lại.

ConfigBranchActivationLease vẫn default deny và phải pin actual Root job/readers/
reset/whole-job reserve; permits nhận cả hai observations để bind stable scope.
Không thêm permissive production issuer. Native tests dùng actual source hold và
IPC cho mọi positive COW gate; explicit Lab lease chỉ đại diện phần chưa nối.
Root foreground/reader floor2/reservation/pending-intent recovery tiếp tục riêng.

## Tương thích và checkpoint

Experimental native Gate constructor/lease interface thêm mandatory source client/
proof; không có overload bỏ qua. Các caller hiện có được cập nhật cùng batch.
Không đổi persistent schema/wire hoặc legacy Root mode, không migration file.

CP1 gom incremental Owner/publisher/bootstrap và Root lab compile/host-refusal;
không full matrix từng file. Kiểm source release/stop/revoke/unknown/mismatched
tuple/actor trace/reset/producers, stale/future samples/suspend/time namespace,
renew sau slow metadata và child deadline; Root authenticated hold→prepare→gate.
UID65534 subset. Chỉ chạy build khi đủ native disk margin, không nới floor để
lấy pass. ARM/QEMU256MiB/haiWAN-LAN ở CP2 khi composition đủ và disk gate6GiB
đạt; native permit không là NOR effect/boot A/B/board/HIL pass.
