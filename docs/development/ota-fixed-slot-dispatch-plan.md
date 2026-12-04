# RL09 — nối dispatch protocol2 vào fixed-slot journal

Ngày04/12/2026. Bước tiếp sau [adapter](native-journal-fixed-slots.md), theo
ủy quyền tự động P0. Đây là kế hoạch; implementation/evidence thực tế tại
[technical](native-fixed-slot-dispatch.md), không suy plan thành capability.

## Kết luận khảo sát

`rauc_install_guard::write_guarded` gọi before_send, kiểm lại nguồn/lease/NOR/
deadline rồi mới gửi Parent grant. `rauc_activation_guard` dùng callback này
để publish durable dispatch pending. Raw FD của DispatchReservation hiện nằm
trong Journal để giữ/check inode và rename receipt, không truyền vào child
như một grant. Vì vậy implementation fixed-slot có thể dùng durable append-only
dispatch lineage, nhưng phải giữ nguyên thứ tự và ý nghĩa no-grant/recovery;
không đơn giản bỏ guard hoặc coi DTO/unused bytes là no-effect proof.

## Mục tiêu và triển khai

1. Nối actual prepared resource từ RootJobRecordSession vào native Journal,
   bằng private concrete handle giữ scope/root/lock/file inventory và lifetime.
   Recheck actual unused extent/deadline trước marker; không subclass lease
   luôn-true, không nhận serialized inventory làm effect authority. Storage
   handle vẫn không thay native source/Parent/config activation proof.
2. Marker protocol2 và terminal receipt dùng hai physical slots đã giữ từ
   trước effects. Marker immutable bind exact activation intent hash; receipt
   immutable bind intent/readback như codecs hiện có. Không in-place overwrite
   consumed envelope, không rename/tạo tên operation sau grant. Actual original
   inode/capacity giữ trong resource handle và recovery inventory.
3. Adapter project internal dispatch marker thành logical receipt.next cho
   HistoryIndex/reader inventory. Chỉ ẩn staging khi có exact matching terminal
   receipt và complete bound marker; giữ cả hai physical records để audit.
   Từ chối duplicate/partial/unknown marker, receipt không có marker và foreign
   lineage. Không cho generic publish/caller tạo tùy ý virtual staging.
4. before_send phải nhận write/fsync/directory-confirmation thành công của
   actual marker rồi recheck private context. Lỗi/partial/cancel không gửi
   grant. Marker hiện diện dù chưa gửi grant vẫn đi observe-only; thiếu ACK
   không cho phép retry effect. Exact intent/no-marker retry cần cùng native
   boot/source/reset/readers/window và actual no-grant path đã kiểm chứng.
5. Recovery kiểm full store + marker/receipt binding, actual quiescence/NOR và
   strict resource identities. Completed bytes không thay durability confirm;
   không suy zero/thiếu file đơn độc thành no-effect. Giữ legacy raw dispatch
   bank/reader riêng, không đổi mode5 hoặc capability notes trước rollout.

Files dự kiến: Root job record prepared-resource API nếu cần; native publisher,
slot adapter/install journal/activation guard/recovery và tests. Technical docs
và SESSION cập nhật cùng code. Global owner còn phải compose đủ install/source/
reset/readers/metadata và Manager broker trước enable COW writer.

## Checkpoint

Chốt implementation trước source: thêm explicit adapter Profile::dispatch_v2
với hai dedicated keys journal-dispatch-marker/receipt (4096payload mỗi key),
binding version2 và tối đa124 generic slots để giữ trần127data+manifest. Profile1
vẫn nguyên request/binding và deny protocol2. DispatchResource có constructor
private chỉ concrete slot adapter được mint; không cho fake Publisher tạo
resource từ DTO. Handle pin actual two inventory identities và liveness của
adapter/session, không outlive owner bằng raw dangling pointer. Native Journal
có open_mapped_dispatch riêng để không bỏ qua raw-bank FD arguments của API cũ.
RootJobRecordSession check/put/capture đã đủ, chưa cần thêm application API.

Work/deadline/stop/admission context chỉ mượn trong từng call, không lưu callback
context qua lifetime resource. Marker/receipt được kiểm và sync bằng native
session thật; no-grant/activation proof vẫn thuộc private native guard. Native
Journal phải yêu cầu resource cho mọi terminal protocol2 của profile mới,
kể cả retry; no-effect recovery phải publish marker sau actual quiescence
trước receipt, không tự gửi grant. Virtual .next chỉ tồn tại trong adapter
projection, generic publisher không nhận virtual staging hoặc terminal2.

Gom implementation trước build nhóm native. Regression phải kiểm actual inode,
marker-before-grant ordering, lỗi write/fsync/close/extent, deadline/owner loss,
cut trước/sau marker và receipt, restart/duplicate/foreign scope, protocol2
activation/readback và legacy compatibility. Có positive path dùng resource
thật, không fake grant. UID không đặc quyền + ASan theo boundary sau native
ổn định; chưa QEMU tới khi foreground/global owner đã nối. R→W rollout và
QEMU256MiB/hai WAN-LAN/cuts/COW/fallback vẫn là nghiệm thu sau, không nhận CP1
là production hoặc HIL pass. Không tự commit/push hoặc đụng board/block host.
