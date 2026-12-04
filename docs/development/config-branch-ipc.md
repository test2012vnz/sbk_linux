# IPC nhánh cấu hình — wire/transport

Mở rộng kế tiếp [source maintenance](config-source-maintenance-ipc.md) dùng
feature và role riêng, default off, không mở hold/release cho ordinary branch
operator. Trạng thái triển khai/kiểm thử ghi ở tài liệu đó; các CP1 stage1/2
bên dưới là checkpoint lịch sử riêng.

Theo [plan](ota-config-cow-ipc-plan.md). Stage1 wire/transport native đã đạt
**104/104 test** và schema contract. Stage2 Handler worker đã đạt native CP1
**143/143 trực tiếp** ở checkpoint riêng; chưa composition production bật feature, chưa QEMU
của code này. Native storage/worker recovery riêng theo
[technical](config-branch-recovery.md).

## Capability, quyền và kích thước

Family marker/minor hiện hữu giữ nguyên. Envelope62 là BranchRequest,63 là
BranchReply; hai tag này lấp hết vùng payload32..63. Mở rộng tương lai phải
review family/version/reader floor, không tự thêm tag ngoài vùng mà old reader
biết từ chối. Tất cả field/tag/type cũ được giữ.

`manager.config.branches.v1` chỉ chọn khi server enable_config_branches, peer
có role branch_operator256, client offer_config_branches và optional
HelloRequest.branch_request_bytes6 bằng20KiB. Limits trong Hello ban đầu vẫn
4096B để server cũ không từ chối trước negotiation. Old reader bỏ qua field6;
offer không required có thể dùng tiếp capability cũ, required feature thiếu
làm handshake thất bại. HelloReply chỉ báo request20KiB khi feature đã chọn;
client kiểm cap theo optional offer riêng, không chấp nhận cap lớn chỉ vì server
tự khai báo. Catalog reader64
không có quyền mutation hoặc quyền query branch; ACL actor/source còn phải qua
ConfigOwner khi nối Handler. Server và client mặc định không bật capability.

Legacy request cap4096B giữ. Client đã thương lượng mới được request20KiB;
chỉ BranchRequest được dùng phần trần tăng thêm, payload cũ dù thêm unknown
padding vẫn cap4096. Plan opaque tối đa16384B, phải nonempty/no NUL; semantic
decode/canonical/hash/operation binding thuộc Manager, wire pass không chứng
minh plan hợp lệ. BranchReply tối đa4096B, kể cả unknown envelope fields.
Reply thường32KiB của profile256MiB và các cap credentials không đổi.

Listener nhận20KiB chỉ khi server opt-in, còn session/role/feature kiểm riêng
trước Handler. ROUTER HWM4 giữ; upper envelope bytes trong queues libzmq với
8peer là4×8×20KiB=640KiB, chưa gồm allocator/protocol overhead. Low-memory
pending tối đa8 envelope, mỗi peer1, upper160KiB request bytes, chưa gồm decoded
plan/string/object overhead. Process budget vẫn áp dụng; số này là bound theo
tham số, **chưa phải RAM đo được** hoặc reservation cho board. QEMU phải đo khi
Handler/selection đã nối, không thay bằng phép cộng trên.

## Thao tác và kết quả

Prepare/recover mang operation16B, trace16B ổn định, canonical plan bytes và
SHA25632B; query chỉ operation và optional expected plan SHA. Không có path,
actor/source do client khai báo, credential hoặc serialized lease. IDs phải
nonzero; enum/presence có kiểm. Query không được mang plan/trace để làm mutation
ẩn. Public ConfigVersion và semantics của protocol cũ giữ nguyên.

Reply pin action/operation/producer và sampled monotonic time. Disposition
admitted chỉ enqueue volatile, không có record/prepared evidence; observed/
indeterminate chỉ cho query. Unknown không có record hoặc plan SHA, vẫn phải
correlate được với query có expected SHA. Record nếu có phải kèm plan SHA,
job/trace/source+target branch/reset epoch/generation; verified chỉ khi eligible
và có prepared. Indeterminate không được verified. Receipt có inventory SHA,
actual reserved bytes, các StoreLimits, tối đa8 target versions và recovered
provenance; revision ban đầu1, binding/generation unique và cùng store/epoch.
Không có selected/activated/confirmed flag hoặc install authority.

Correlation giữ request/client/server/boot/clock/deadline cũ, thêm action/
operation/expected plan SHA và sampled time thuộc request→reply window. Producer
và sample phải từ actual worker trong stage2; socket thread không được refresh
receipt cached thành proof. Giới hạn TTL transport vẫn5giây. Handler sau này
phải dùng admission+query cho native job tối đa2phút, không mở rộng TTL chung.
Client chấp nhận deadline branch do caller chọn trong giới hạn5giây; các call
thường trước đó vẫn clamp500ms. Branch request được thêm vào whitelist riêng,
không mở public call() cho response payload hoặc credential request thô.

## Parser và tương thích

Pre-parser allocation-free đi theo descriptor, cấm unknown nested fields,
duplicate singular/oneof, bool ngoài0/1, sai wire type, version list>8, plan>
16KiB và digest>32B trước generated parser. Numeric sizes trong receipt chỉ là
metadata bounded; Manager/Root còn phải so với actual plan/platform và floor.
Không link libs/ipc ngược storage hoặc apps/manager.

Descriptor audit đã bỏ đúng5message/2enum mới, hai field62/63, optional
HelloRequest.field6 cùng synthetic oneof rồi so phần còn lại **byte-identical**
với descriptor cũ.
Before SHA `b659e94a0766ee76ab07ad3c6c70a8971ad17252eed7ce097c64b0f3b9b1baf6`.
Final SHA `c4adcdae051d62c0e657e997e7c25d8b7ae7ee65509d191a0a774fc1b2ff03e8`;
evidence `build/evidence/config-branch/ipc-wire-cp1/descriptor-compatibility-final.json`.
Checkpoint trung gian trước field6 có report riêng; không gán nó cho revision
cuối. Test dynamic descriptor dựng schema trước extension,
đọc Hello mới, kiểm field6 ở unknown fields và Limits vẫn4096. Đây là kiểm
descriptor reader, chưa là actual old service/QEMU Reader/Writer rollout pass.

## Checkpoint native stage1 — 04/12/2026

Final incremental29,530s, branch **10/10** (0,230s), legacy Manager IPC
**94/94** (13,244s) đạt; schema contract **1/1** (0,12s) đạt sau update baseline
đã audit. Source hash14file, XML/log/cache/disk guard và handoff report tại
`build/evidence/config-branch/ipc-wire-cp1/attempt4/`.

```sh
cmake --build /var/tmp/sbk-edge-iec104-linux-debug --target sbk-edge-manager-config-tests -j 2
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-manager-config-tests --gtest_filter=ManagerConfigBranch.*
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-manager-config-tests --gtest_filter=-ManagerConfigBranch.*
ctest --test-dir /var/tmp/sbk-edge-iec104-linux-debug -R '^manager-config-schema-contract$' --output-on-failure
```

Coverage mới: full16KiB plan qua actual ZeroMQ ở low-memory profile, dedicated
role/feature/enable/default refusal, raw peer bypass bị chặn, exact query
correlation, admission không chứa proof, limits/versions/required presence,
duplicate/unknown/wrong bool/pre-parser bounds, legacy cap/TTL giữ và old
descriptor đọc Hello mới. Handler trong transport test là fixture tạo admission
metadata; **không** thực hiện physical prepare hoặc reader authorization.

Rà kèm sửa whitelist client còn thiếu BranchRequest và cap Hello khiến old
server reject trước negotiation. Fixture startup phải umask0177 khi tạo socket,
case legacy dùng principal riêng để không vi phạm one-session cap; old descriptor
fixture phải bỏ synthetic oneof cùng optional field6. Các failed/intermediate
attempts được giữ riêng; 103 test trước sửa Hello không được gán cho final.

Native disk margin4GiB/growth256MiB không bị guard dừng; C cuối4.708.581.376B.
Không tạo image/QEMU hoặc chạy ASan/TSan/full matrix, chưa commit/push/CI.
Stage2 nối admitted jobs≤4/deadline≤2phút và actual worker query, pin sample/
owner/auth/lifetime theo phần dưới; production factory/reader-floor/protected selection chưa nối.
Không đóng RL09/P0 từ stage1 và không coi cap16 trong receipt là catalog8 đã
được nâng reader capacity trên retained binaries.

## Stage2 — worker bridge

`sbk::edge::config_branch_ipc` là thư viện adapter riêng; ConfigOwner không
phụ thuộc protobuf/ZeroMQ. `ConfigBranchIpcOptions` chỉ có local owner/auth
providers, optional fallback Handler và execution_window dương≤2phút. Không có
path, quyền writer-floor hoặc default production factory được tạo bởi adapter.
Providers chạy trên socket-owner thread, bounded/non-reentrant/no I/O;
composition stop/drain owner ở ngoài thread này trước hủy hoặc thay provider.

Prepare/recover kiểm canonical decode/re-encode, SHA và operation binding; trace
ổn định do caller chọn, actor/source do native authority quyết định. Native
submit sở hữu bản sao plan/expected/context và authorization. Admission trả ngay
sau enqueue với producer từ immutable owner diagnostics; không chứa receipt.
Deadline native riêng≤2phút cho phép job đã nhận chạy tiếp khi RPC≤5giây kết thúc.
Write completion chỉ dùng giải phóng quota, không được đổi thành proof để trả
cho query. Duplicate đang chạy trả BUSY; sau terminal phải hỏi lại actual worker.

Mỗi adapter có tối đa4 tracked writes/8 pending queries, pre-reserve vector
capacity trước admission. Không giữ thêm bản sao plan trong write tracker. Query
trong khi owner còn tracked write trả BUSY. closed() bỏ pending reads nhưng giữ
tracked write handles tới terminal, để restart cùng adapter không reset quota.
Native owner/deadline/lease vẫn sở hữu mutation; destruction adapter không replay
hoặc cấp quyền mới. Native Owner queue/completion/result credits tiếp tục áp dụng,
không coi cap mỗi adapter là quota cộng dồn cho nhiều install owner độc lập.

Query phải submit `OwnerAction::query_branch`; ACL actor/source được worker kiểm
trước target open, không suy quyền từ catalog_reader. Pending request pin
principal/auth session/transport/request/deadline/owner instance và exact payload.
Thay session/owner hoặc đổi request khi pending bị từ chối; kể cả old owner đã
destroy, pending request không tự reissue vào owner mới. Hết deadline thì bỏ
pending read. Chỉ explicit StoreOutcome::not_initialized mới trả unknown;
corrupt registry/I/O/unsupported không bị biến thành missing record.

ConfigOwner bổ sung store_outcome, branch_producer, branch_sampled_at và final
in-process branch_admission lease vào actual result. Sample ghi trên serial
worker sau actual query/readback và final authorization, không refresh trên
socket. Adapter kiểm sample thuộc request→reply window, producer, expected plan
SHA, receipt plan SHA, live final lease và local authorization trước reply.
Diagnostics instance đọc từ immutable published view, không đòi quyền read_view
chỉ để lấy producer cho branch operator. Lease không bao giờ serialize ra wire.

Query trả actual record/reset epoch/generation và optional prepared receipt.
Receipt có thể còn trong record nhưng verified=false khi target bị đổi/mất file;
đó là receipt lịch sử, không phải nhánh có thể activate. Kết quả là point-in-time
metadata: reset/reader/selection authority vẫn phải revalidate trước install/boot.
Stage2 không chọn branch, confirm/apply config, mở rộng catalog generation_count8
hoặc thay refusal branch_proof_required của updater.

Regression dùng actual private Linux roots và mock authority khai báo rõ; test
Harness chuyển sang shared ownership thật để provider lifetime đúng contract.
### CP1 stage2 — 04/12/2026

Final incremental24,886s; IPC mới **12/12** (3,694s), Owner hồi quy **103/103**
(33,658s, gồm16 BranchOwner +87 legacy), platform **28/28** (0,322s): **143 trực
tiếp**. Ngoài ra chạy lại riêng regression directory dưới UID/GID65534: **1/1**
đạt, không cộng thành144 test khác nhau. Native target/commands và source26file,
XML/log/cache/binary SHA/handoff tại
`build/evidence/config-branch/manager-ipc-cp1/attempt2/`.

```sh
cmake --build /var/tmp/sbk-edge-iec104-linux-debug --target sbk-edge-config-owner-tests sbk-edge-durable-files-tests -j 2
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-config-owner-tests --gtest_filter=BranchIpc.*
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-config-owner-tests --gtest_filter=-BranchIpc.*
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-durable-files-tests
```

Đã kiểm actual ZeroMQ admission→worker→disk→query→stop/restart owner+server→
query với producer mới, config source không đổi và không re-copy target. Complete
orphan recovery không payload write; unknown/corrupt registry được phân biệt;
malformed/canonical/hash/op, ACL trước target I/O, expected digest/tamper,
revoke/deadline, thay session/owner và4tracked write qua close đều được kiểm.

Test thực phát hiện Linux mkdir0700 bị process umask0177 của socket cắt thành
0600. Platform đã pin directory vừa mở, kiểm type/owner/private bits, chỉ fchmod
khi cần rồi recheck parent/name/inode; existing path vẫn exists, không repair.
Regression nested directories/unsafe existing mode và actual non-root đã đạt.
Một query fixture trước đó chờ read ở empty registry; đúng boundary là list,
đã sửa test theo source mà không nới query policy. Failed/partial evidence giữ
riêng, không gán10/12 trung gian cho final.

Reuse13 wire/transport/schema source hashes không đổi từ stage1; không nhận
binary stage1 là được rebuild với Owner ABI mới. Native-only guard floor4GiB/
growth32MiB cuối không dừng, C cuối4.339.490.816B. TRIM WSL không được tính thành
Windows reclaim; không tạo image/QEMU, chưa ASan/TSan/full matrix/commit/push/CI.
Production factory/actual retained-reader floor/protected selection/reset mọi
retained branch/GC và reservation toàn OTA job còn mở. RL09/P0 chưa đóng.

Sau checkpoint143, [directory factory](config-branch-directory-factory.md) đã
được triển khai trong application và thay filesystem setup của fixture. Actual
IPC cases chạy qua factory mới và đã đạt checkpoint riêng; trusted production
startup composition/actual reader floor/protected selection vẫn chưa nối.
