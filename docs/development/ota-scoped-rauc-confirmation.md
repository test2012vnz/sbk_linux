# Scoped RAUC confirmation writer trong LAB

Đợt C2B2A triển khai phần writer/record để Root engine ở bước sau có thể dùng
window và operation thực từ updater. Nó chưa là whole Root broker hoặc bằng
chứng actual main→RAUC. [Plan C2B2](ota-scoped-rauc-confirmation-plan.md) vẫn giữ
engine, composition, QEMU/fault/repeated boots là đầu ra bắt buộc.

## Đường writer mới

Instance thêm hai effect riêng healthy_a/healthy_b. Chỉ mark_scoped được phép
dùng chúng; mark legacy không tự cấp window5s cho đường này. Root caller phải
đưa canonical main confirm request, Root admission snapshot, native-proof digest,
requester PID/birth/UID/GID và health reporter/graph/sequence/sample/valid_until,
cùng một callback native/health không rỗng.

Writer kiểm schema/context, current native slot/boot và original clock window.
Nó pin pidfd của updater gốc, đối chiếu actual /proc fdinfo/Pid, birth, credentials,
CapEff/CapPrm0, NoNewPrivs1 và time/mount/PID namespaces. Không thay cancellation
fd bằng pidfd của backend script RAUC. Root caller còn phải chứng minh expected
main executable và authenticated channel/role; DTO requester không tự cấp quyền.

RAUC phải được prewarm trước mark_scoped. Issued MONOTONIC/BOOTTIME giữ nguyên;
deadline chỉ có thể clamp ngắn hơn theo Root health, không renew. Sau intent fsync
và trước gửi grant, kiểm lại native boot/source rồi callback native/health và
requester liveness. Guard v3 tiếp tục kiểm original window/preimage/requester/
lease trước erase. Đường scoped dùng marker SBK_HEALTH, reset đúng counter của
slot hiện chạy về3 và giữ BOOT_ORDER cùng counter slot kia. Đây là closed QEMU
LAB policy, không phải production adapter cho board tùy ý.

## Journal v4

V2/v3 giữ closed fields/actions cũ. V4 riêng healthy-A/B (tên action thực
`rauc-healthy-A`, `rauc-healthy-B`) thêm context ở cả intent và receipt. Context
chứa toàn bộ canonical request và admission wire documents, native admission
digest, kernel requester identity và health proof scope. Binding/operation/boot/
slot/policy/begin phải tương ứng; không được gia hạn issued/deadline hoặc dùng
health đã hết hạn. Tổng record vẫn≤4096B, depth4/events128, không key lặp/extra.

Receipt lấy từ child đã quiesce và exact raw-sector readback; observed_exit0 cho
normal completion. Reconcile không ghi lại effect, giữ nguyên context và ghi
observed_exit:null/reconciled:true. same_operation v4 so cả context, không chỉ
operation/boot/after. Receipt success không là production install authority.

## Giới hạn và phần còn mở

Record/parser hoặc scoped API không tự chứng minh native admission/health. Root
engine chưa nối kênh C2B1 ở checkpoint writer này, chưa có callback assembler
được chạy trên actual signed image. Không gọi compiled API hoặc synthetic scope
unit test là actual NOR/RAUC pass. Pending/expired scoped intent không được tự
cấp window mới; recovery/retention thuộc Root engine và các fault checkpoint sau.

Cancellation sau grant đã gửi, owner crash/reply-loss v4, redundant NOR/powercut,
native boot/image/data/readers admission, Root effect-owner handoff và repeated
healthy A/B boots vẫn phải kiểm tiếp. Callback trước grant không thay kiểm chứng
cancel sát first erase. Mode file backend/wire channel1/config/IEC104 không đổi.

Chưa có persistent migration ở checkpoint này vì chưa dispatch v4. Khi nối engine,
phải khai báo reader v4 trong cặp software/data tương ứng, kiểm current/fallback
đều đọc được retained records; binary reader v2/v3 cũ sẽ không tự hiểu v4.

Build/test tập trung: sbk-edge-boot-effect-tests, các actual RAUC/boot helper
targets và contract test từ chối ngoài LAB; ARM compile cùng nhóm. Kết quả thực
tế tại [checkpoint C2B2A](ota-scoped-rauc-confirmation-checkpoint.md): native33 unit,
bốn process contract cases trong hai CTest groups, ASan/UBSan8 scope cases và
ARM helper compile đạt. Không tự full matrix, host block I/O hoặc board.
