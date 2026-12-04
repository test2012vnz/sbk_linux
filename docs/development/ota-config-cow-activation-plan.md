# RL09 — Manager proof và pre-effect activation gate

Trong ủy quyền tự động, sau [Root publication](config-branch-root-publication.md).
Không bật COW runtime chỉ từ metadata hoặc wire bool. Mục tiêu toàn RL09 vẫn
bao gồm actual boot/reader floor/foreground/reset/GC/reservation và QEMU.

## Đợt triển khai

1. Update-agent có PreparedBranchClient dùng actual ZeroMQ Client, bắt buộc
   branch feature, query-only. Canonical plan/hash/operation/job/source/target,
   all target versions, limits, worker producer/sample và clock boot/namespace/
   suspend phải khớp. Private observation constructor, bounded immutable copy,
   expiry theo worker sample (≤1s), không đổi sampled time thành receive time.
   Error/cancel/stop/producer change hoặc capture mới làm observation cũ hết giá
   trị. Không deserialize reply DTO thành install authority.
2. ConfigBranchActivationGate ghép actual prepared capture với Root binding lấy
   từ installed/activation journal (generation/job/release/op/boot/slot/hashes).
   Bắt buộc trusted live lease pin maintenance/source/readers/whole-job reserve;
   interface default deny, chưa có production issuer trong đợt này. Query lại
   actual Manager sau metadata publish, giữ producer/record identity; result
   metadata complete đơn lẻ không tạo permit. Late check clock/lease/proof.
3. Nối gate vào callback thực của rauc_activation_guard ngay sau durable intent
   trước NOR grant. Legacy mode giữ nguyên; explicit required mode thiếu gate
   phải reject. Slot lấy policy logical ID, stable install operation lấy từ
   installed.job của RAUC adapter; activation nonce lấy intent đã persist,
   không dùng Manager prepare operation. Không mở host block
   device hoặc thêm positive production enable khi provider còn thiếu.
4. Tests native ghép actual Manager worker/IPC +Root publisher; explicit Lab
   lease chỉ ở test. Kiểm wrong job/hash/source/versions, revoke/expiry/clock/
   missing feature, source/owner change hoặc tamper sau publish đều không permit.
   Root lab target phải compile/check contract; không nhận native pass là NOR
   effect hoặc QEMU boot pass. Recovery của pending activation intent không
   mint lại operation; actual resume/privileged foreground nối tiếp.

Files: update-agent header/cpp/CMake, Root lab activation header/target CMake,
native Manager/IPC tests và focused gate tests khi cần, technical/SESSION.
Giữ JSON/IPC version hiện có; chưa thay legacy record hoặc actual reader marker.
Source provider/source maintenance broker và metadata registry whole-job reserve
phải được nối trước writer activation. Gom incremental component +Root lab build
và direct tests tại CP1; không full matrix mỗi file. QEMU256MiB/haiWAN-LAN và
image disk gate6GiB giữ nguyên, tunnel/board/Git scope mới để sau.

Kiểm slow metadata: snapshot đầu phải fresh lúc admission; metadata I/O tiếp tục
trong native job lease/window dù snapshot này đã age. Không dùng receipt cũ để
activate: sau commit bắt buộc query mới. Final metadata recheck chỉ read-only
khi permit đã pin successful durable publication; không fsync lại trên mỗi
check. Kiểm TTL ngắn đi vào deadline của NOR child, không chỉ check ở Parent.
