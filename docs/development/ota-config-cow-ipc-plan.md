# RL09 — IPC chuẩn bị nhánh cấu hình

Theo ủy quyền tự động đang active. Nền native prepare/query/recover đã đạt
[checkpoint](config-branch-recovery.md); batch này nối đường service, không
cấp boot selection và không bật writer-floor giả trong production.

## Thiết kế và thứ tự

1. Wire/transport: capability `manager.config.branches.v1`, role riêng
   `branch_operator`, envelope tags62/63 mới, không đổi tag hoặc nghĩa cũ.
   Request prepare/recover mang operation, trace ổn định, SHA và canonical plan
   v1 tối đa16KiB; query chỉ operation và optional expected SHA. Actor/source
   luôn từ trusted authorization. Wire chỉ kiểm framing/bounds; adapter phải
   decode canonical plan, hash và binding operation trước submit.
   Legacy request4KiB giữ nguyên, cả Limits trong Hello ban đầu. Offer20KiB nằm
   trong optional HelloRequest.branch_request_bytes6 để old server bỏ qua nếu
   feature không required, không fail trước negotiation do Limits quá lớn.
   Chỉ peer thương lượng capability mới có cap20KiB. Reply branch tối đa4KiB;
   request/reply mới dùng closed protobuf scan.
2. Adapter riêng chain vào Handler: socket thread chỉ bounded resolve/submit/
   poll, không I/O. Prepare/recover trả admitted sau owner enqueue; đây là
   admission volatile, không phải prepared hoặc durable begin. Tối đa4 native
   jobs có deadline riêng≤2phút; không kéo dài TTL transport5giây. Query lúc job
   đang chạy trả BUSY, khi xong phải gọi actual owner query; không refresh cache
   thành proof. Disconnect không cấp quyền mới hoặc replay control. Revalidate
   session/owner/deadline và lifetime; stop/drain trước hủy composition.
3. Query/result: producer instance và sampled time từ owner, operation/action/
   plan digest correlation, optional metadata record/reset generation và
   prepared evidence gồm versions/reserved bytes/quota/recovered provenance.
   Không truyền document, secret, path hoặc serialize lease. Admitted/unknown
   không có prepared evidence. Verified bắt buộc eligible+prepared; receipt
   không là quyền activation/install. Query ACL actor/source kiểm tại worker.
4. Ghép với actual trusted reader/maintenance/writer-floor provider và private
   root factory, Root install/selection/startup ở batch tiếp theo. Feature mới
   mặc định disabled đến khi composition có đủ provider; không đổi refusal
   branch_proof_required thành compatible dựa vào khai báo client.

## Phạm vi file và tương thích

Schema manager_config/v1, types/codec/projection/wire-budget, server/client và
options; Manager adapter/header/owner sample khi nối stage2; test IPC/Manager,
CMake, descriptor baseline đã review, technical và SESSION. Không bump marker
v1 vì extension opt-in; old reader từ chối tag mới và required capability mới.
Không nâng generation_count8 trong catalog cũ; capacity16/reader rollout cần
capability riêng và kiểm actual baseline reader trước writer activation.
Không đổi TTL chung, queue budget, crypto, tunnel, image hoặc physical board.

## Checkpoint

Gom stage1 codec/transport rồi incremental một target manager-config test,
roundtrip/adversarial raw protobuf/role+feature negotiation/cap/correlation và
descriptor contract. Legacy codec/transport cùng binary phải chạy để kiểm
regression. Stage2 native Manager filesystem và IPC integration sau khi nối
adapter; CP2 mới kiểm concurrency subset, ARM/QEMU256MiB/hai WAN-LAN NIC sau
protected selection/reader rollout đã nối. Không full matrix mỗi file.
Technical và SESSION ghi rõ stage nào thực sự chạy; source hash/evidence và
disk guard4GiB/256MiB cho native-only, không coi ext4 freed là Windows reclaim.

## Kết quả stage1

Đã đạt104/104 native (branch10+legacy94) và schema contract1/1. Final Hello
optional field6 giữ base Limits4096; dynamic old descriptor đọc được frame mới,
audit bỏ additions cho phần còn lại byte-identical baseline cũ. Evidence
`build/evidence/config-branch/ipc-wire-cp1/attempt4/`, chi tiết và hạn chế tại
[technical](config-branch-ipc.md). Stage2 Handler/actual provider/selection và
QEMU của code mới vẫn mở, không gọi wire/transport pass là migration pass.

## Stage2 — batch worker bridge

Triển khai ConfigBranchIpcOptions/Handler riêng trong apps/manager, chain fallback
và local bounded owner/auth providers. ConfigOwner không link IPC; bổ sung
producer identity vào diagnostics và worker branch result, timestamp worker cùng
store_outcome để phân biệt actual unknown với I/O failure. Final admission lease
giữ trong in-process result để kiểm revoke trước RPC reply; không serialize nó.
Không sửa wire v1.

Adapter giữ tối đa4 write handles và8 pending query. Reserve vector capacity
trước admission, canonical decode/hash/op/trace trước submit; native job deadline
riêng≤2phút, không lấy deadline RPC để cắt copy khi client vừa nhận admission.
Query khi write đang chạy trả BUSY, duplicate admission active cũng BUSY; không
dựng prepared proof từ write completion. Sau đó query phải vào worker, kiểm
expected SHA và producer/sample/request window; đổi auth session/owner/deadline
hoặc stale result phải từ chối. Unknown chỉ từ StoreOutcome::not_initialized,
không biến I/O/recovery_required thành unknown. Query metadata vẫn qua ACL của
worker trước mở target. Optional receipt chỉ export sau field/hash validation.

closed() bỏ pending reads, giữ tracked writes tới terminal để không reset quota
qua restart cùng adapter; native owner/deadline/lease tiếp tục sở hữu mutation.
Hủy adapter chỉ bỏ completion references; composition phải stop/drain owner
ngoài socket thread trước khi hủy provider. Không có default production writer
lease hoặc factory, không tự bật capability trong foreground deployment.

Files: new Manager header/cpp/CMake; config_owner.hpp/.cpp; regression thêm vào
fixture BranchOwner hiện có, Harness giữ shared ownership thật để provider
không alias con trỏ owner không được sở hữu; test executable link adapter riêng. Gom native
adapter + real Linux filesystem + ZeroMQ scenario, rồi một incremental owner
test target, chạy legacy Owner và branch tests; reuse stage1 khi wire/dependency
không đổi. Fault coverage canonical/hash/ACL, async/busy/deadline/revoke, target
tamper, missing record vs corrupt registry, owner/session change, restart/query
và complete-target recovery không replay. Cập nhật technical/SESSION cùng đợt.

Native preflight đầu bị chặn trước compile vì C dưới4GiB+256MiB. Lượt incremental
owner/adapter này siết growth budget còn128MiB, giữ floor4GiB, guard2giây và
terminate đúng process group khi vượt trần. Không nới điều kiện QEMU hoặc tạo
image, không coi đây là reclaim dung lượng Windows.
Thư viện native đã build, fixture unique/shared cần sửa. Lượt chỉ recompile
fixture và link lại siết growth còn96MiB khi C đo4.414.021.632B; floor4GiB và
guard process group giữ. Các preflight thiếu margin không tạo compiler process.

### Boundary phát hiện ở actual ZeroMQ

10/12 IPC case đầu đạt; real transport trả unverified vì process umask0177 của
socket làm mkdir0700 thành0600 cho child directories. Bổ sung Linux DurableFiles
create_directory: sau exclusive mkdir mở/pin directory no-follow, kiểm owner/type/
private bits, fchmod0700 trên descriptor rồi revalidate parent/name/inode. Existing
path vẫn trả exists, tuyệt đối không chmod/repair existing object; lỗi fail closed,
durability vẫn do caller fsync. Public API không đổi. Thêm platform regression cho
umask0177/nested directories và existing unsafe directory không bị sửa; rerun
platform cùng Owner/IPC batch, cập nhật technical. Query fixture đổi gate read
sang list vì empty registry trả not_initialized trước read; không đổi production
query semantics để test pass. Stage này vẫn không bật production writer floor.

Sau preflight96MiB bị chặn, TRIM filesystem WSL chạy thành công nhưng không
nhận số logical trimmed là Windows reclaim. VHDX vẫn dense; không compact hoặc
shutdown distro. Lượt incremental trước39,870s chỉ giảm C6.963.200B; phần compile/
link còn lại dùng growth budget32MiB chặt hơn và giữ floor4GiB, guard2giây.
Nếu guard dừng thì checkpoint không được báo pass; không mở QEMU với margin này.

## Kết quả stage2 CP1

Native143/143 (IPC12 + Owner103 + platform28) đạt, directory test non-root65534
đạt1/1 riêng. Final incremental24,886s, guard không dừng, source26 hashes khớp.
Actual ZeroMQ qua stop/restart owner+server đã verified từ files thật; lỗi umask
đã sửa, không repair existing unsafe path. [Technical/checkpoint](config-branch-ipc.md#cp1-stage2--04122026).
Chưa production composition/actual retained reader rollout/protected boot selection,
global retained reset/GC/whole-job reservation hoặc QEMU của code mới. Tiếp tục
actual factory/reader proof rồi selection; không coi stage2 CP1 là chốt RL09.
