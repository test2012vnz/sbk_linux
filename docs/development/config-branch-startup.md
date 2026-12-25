# Selection và Manager branch startup

Triển khai native trong scope RL09. Theo [kế hoạch](ota-config-cow-startup-plan.md),
chưa cấp production boot authority hoặc bật reader/writer rollout.

## Persistence và giới hạn

`ConfigBranchSelectionStore` có một serial owner trên dedicated private
`DurableFiles` root. Bootstrap provision và bảo đảm durability/ownership của
root/owner.lock; Root issuer là owner duy nhất của metadata này, Manager chỉ
nhận immutable document. Không đặt selection file trong legacy FileConfigStore.

JSON `sbk.config.boot-selection`, version1, tối đa16KiB/8slot, keys đóng,
reject duplicate key, BOM/NUL, sai kiểu/depth và counter ngoài uint64. Counter
là decimal string canonical; encoder sort slot. SHA256 tính trên raw bytes,
kể cả whitespace, không hash lại bản normalize. Slot pin release digest,
install generation/operation/job, branch, initial ConfigVersion, reset epoch/
generation và optional prepared operation/plan SHA. Anchor gen0 không có install
job; prepared row bắt buộc có install context. Metadata không tự chứng minh boot.

Commit kiểm revision CAS, giữ selection/registry ID, encode/validate trước I/O,
kiểm free floor mặc định64KiB rồi fresh nonce temp/write-sync, actual old raw
compare, atomic replace, root-sync và exact readback. Từ trước replace syscall,
lỗi/cancel trả `commit_indeterminate`, không trả document; caller phải reopen.
Không promote temp hoặc tự GC. Tối đa8 orphan temp, kiểm trước write để không
tạo temp thứ9 rồi khóa namespace. Free-floor precheck không phải reservation
toàn OTA job hoặc bảo đảm chống external ENOSPC.

## Resolver và handoff

`open_config_branch_startup` chạy synchronous trước serial ConfigOwner worker.
Options là trusted composition: factory giữ container owner lock, registry
riêng, legacy BranchId và callback strict existing cố định, actual hardware
digest, anchor/target StoreLimits. Record không cung cấp filesystem path.

`ConfigBranchBootAuthority` có immutable boot/slot/release/install operation/
job/generation và exact selection SHA; `valid()` chỉ đọc in-memory provenance.
Chưa có default/JSON/RPC issuer trong production. [Linux issuer](config-branch-native-boot.md)
đã có implementation riêng và [metadata publisher](config-branch-root-publication.md)
đã nối native startup scenario. Issuer ghép actual kernel
boot, verified signed running executable và protected committed install context.
Subclass LabBootAuthority chỉ có trong unit test. Giữ interface này không tương
đương đã nối Root bootstrap hoặc đã vượt reader-floor/activation gate.

Resolver đối chiếu authority/selection/registry ID, reset epoch/generation và
barrier. Anchor phải đúng source namespace của registry. Prepared row phải có
eligible job và receipt hợp lệ, khớp target/release/job/plan SHA/initial version.
Registry codec đã kiểm hash canonical plan và receipt. Mở strict existing root,
không create/repair/fallback/provision khi thiếu hoặc empty. Actual FileConfigStore
phải loaded, đúng store/binding/epoch, hardware digest, revision không lùi; nếu
revision bằng initial thì generation phải trùng. Saved revision sau prepare được
đọc bình thường; không yêu cầu ledger còn rỗng hoặc inventory còn bằng receipt.

Sau đọc store kiểm lại actual registry revision+content và live authority. Kết
quả chuyển **cùng FileConfigStore** và ConfigBranchPrepare sang ConfigOwner;
bootstrap active branch/current version được dựng từ actual store. Giữ factory
trong environment suốt owner lifetime. Caller kiểm authority tại handoff; kết
quả startup không cấp install authority hoặc BranchPreparationLease. Dừng/drain
owner và giải phóng environment trước mở lại registry/store. `FileConfigStore::open`
hiện là synchronous recovery API chưa nhận FileOperation; resolver kiểm revoke/
deadline trước và sau call, không tuyên bố syscall recovery có hard deadline.

## Manager foreground trên Linux

`sbk-edge-manager-config-lab run-config-cow <absolute-config>` là entrypoint
development tường minh. Tiến trình bắt đầu với UID 0, đọc và pin file startup
root-owned. Mục `config_branches` bắt buộc có các trường sau.

| Trường | Nội dung |
| --- | --- |
| `uid`, `gid` | ID dịch vụ khác 0 dùng sau bootstrap |
| `install_context_root`, `selection_root` | Hai root metadata đã provision, với lock hiện hữu và file cố định `install-context.json`, `selection.json` |
| `registry_root`, `branches_root` | Hai root dữ liệu rootless đã provision cho UID dịch vụ, tách khỏi `store` |
| `legacy_branch_id` | BranchId của root `store` nếu chính slot được chọn trỏ về branch đó |
| `installed_trust` | Đường dẫn tuyệt đối đến policy archives đã provision, có cấu hình verifier và reference của slot hiện tại |
| `boot_policy` | NOR geometry, tên MTD và danh sách slot có id, bootname, serial |

Bootstrap mở archive hiện tại qua staging, kiểm chữ ký và các file đã cài.
Linux issuer đọc boot slot thật và so executable Manager đang chạy với
manifest của slot. Sau khi đối chiếu metadata, entrypoint giữ lock của Root
qua handoff, bỏ supplementary groups, UID/GID 0 và capabilities rồi mới mở
registry và store đã chọn. ConfigOwner dùng đúng store, binding và version
từ resolver. Socket chỉ start sau khi lần đọc đầu từ Owner có đúng version
và authority còn hiệu lực. Lỗi ở bất kỳ bước nào đều kết thúc startup. CLI
`run-config` từ chối file có `config_branches` hoặc `root_writer`. Manifest
dịch vụ mẫu dùng entrypoint legacy.

Với `installed-trust` v2, Manager đọc NOR trước để chọn slot vật lý, lấy
generation/operation/job từ install context và mở archive theo slot/release.
Trước handoff, Manager đọc lại context và kiểm lineage, inode root ext4
read-only, mount ID và device của cây executable. Trust v1 tiếp tục dùng
archive current đã khai báo. [Contract v2](ota-installed-pair.md#chọn-archive-v2-khi-manager-khởi-động).

`root_writer` là mục tùy chọn ở cấp ngoài cùng của file startup root-owned.
Mỗi khai báo dùng đúng một descriptor và một scope thao tác. Trusted launcher
chuyển đầu socket AF_UNIX SOCK_SEQPACKET đã bật SO_PASSCRED, giữ đầu Root và
đóng các bản sao phụ. Manager thương lượng lease sau khi hạ quyền, hoàn tất
handoff và nhả lock metadata của Root.

| Trường | Nội dung |
| --- | --- |
| `descriptor`, `root_pid` | Descriptor được truyền vào và PID Root được supervisor pin |
| `peer_key`, `actor_id` | File public CURVE key đã provision cho UID Manager và actor 32 hex của Root |
| `plan_path` | Đường dẫn tuyệt đối của canonical plan root-owned để pin trước khi drop UID |
| `operation`, `operation_id`, `trace_id` | `hold_source`, `prepare`, `recover` hoặc `release_source` cùng operation ID và trace ID 32 hex. Hold/prepare/recover dùng cùng trace của plan. Release pin trace của lệnh release. |
| `registry_id`, `registry_revision` | ID và revision của registry mà thao tác sẽ kiểm lại |
| `reset_epoch`, `reset_generation` | Lineage reset mà Root giữ trong job |
| `active_branch_id`, `active_version` | Branch thực tế và đủ store/binding/epoch/generation/revision |

Peer `root-branch` có thể query branch và maintenance. Chỉ writer lease
đến từ socket đã xác thực mới mở quyền cho đúng thao tác, actor và trace.
Manager gửi echo challenge sau khi authority đã gắn scope, để Root biết
có thể gửi lệnh qua IPC. Boot thiếu proof
hoặc descriptor sai kết thúc startup trước IPC. Không có phản hồi broker
hoặc lease hết hạn giữ quyền ghi branch đóng. Native CP1 đã kiểm process
từ chối descriptor thiếu SO_PASSCRED và descriptor đúng hình dạng nhưng
thiếu installed trust. [Root trial W](config-branch-activation.md#đường-root-thực-tế-và-deadline)
có entrypoint LAB cho một thao tác với cùng parser scope.
[Supervisor COW](ota-supervisor-process.md#supervisor-cow-trước-reboot) nối các
thao tác trước reboot và truyền descriptor cùng PID thật. Positive signed NOR
và startup qua reboot cần nghiệm thu riêng.

Phase activation chọn `root_activation` thay cho `root_writer`. Mục này dùng
`descriptor`, `root_pid`, `peer_key`, `actor_id`, `plan_path` và
`prepared_peer_key`. Manager tính SHA của canonical plan sau khi pin file.
Sau khi hạ quyền và nhả metadata locks, Manager dùng descriptor để request
resource lease `SBKJOB1` và giữ kênh đến khi lease hết hạn hoặc tiến trình dừng.
Peer `root-branch` chỉ được query source maintenance. Peer `root-prepared`
chỉ được query prepared branch. Hai public key khác nhau dùng hai principal
ZeroMQ, cùng actor trong ConfigOwner. Điều này phù hợp giới hạn một session
mỗi principal ở profile 256 MiB. Startup từ chối nếu khai báo cả hai mode.

Phase install chọn `root_install` với `peer_key`, `prepared_peer_key`,
`actor_id` và `plan_path`. Hai peer query dùng cùng quyền đọc theo action như
activation. Installer giữ trực tiếp Root locks và reservations xuyên suốt
hai effect, lấy proof mới qua Manager trước từng effect. Chỉ một trong ba
mode `root_writer`, `root_install`, `root_activation` được dùng mỗi launch.

## Kiểm thử và phần còn mở

Native test dùng actual Linux private roots/factory/registry/FileConfigStore và
ConfigOwner: B prepare→save→owner restart→B saved revision, fallback A unchanged;
wrong boot slot/release/gen/op/job/raw SHA/reset/barrier/receipt, missing/empty,
hardware/generation mismatch, revoke và thay registry trong startup. Store kiểm
CAS, durable reopen, rename/sync uncertainty, temp/quota và adversarial JSON.

Kết quả chạy ghi tại SESSION và checkpoint evidence. CP1 VMware Debug kiểm
CLI legacy và COW fail-closed ở hai tiến trình. Nhánh UID 0 dùng user namespace
để kiểm thiếu installed trust và file startup ghi được bởi UID khác. Đã chạy
thêm các ca bootstrap giữ khóa và handoff branch có source hold. Chưa có
positive signed-NOR foreground, retained-global reset/GC, coordinated
reservation, reader-first rollout hoặc board/HIL.
Baseline9dc QEMU trước đó không phải evidence cho startup mới; RL09 giữ mở.

CP1 ngày04/12/2026: **61/61 native** (selection7, branch Owner40, registry14).
Owner40 gồm startup7 và regression BranchOwner/IPC/factory33. Incremental cuối
28,264s, tests0,275s/9,676s/2,274s;14 execution UID65534 rerun đạt, không tính
thành75 distinct test. Sources18 SHA/cache/binary hashes/XML/log tại
`build/evidence/config-branch/startup-cp1/attempt2/`. Initial compile Werror và
intermediate59 pass giữ evidence riêng. Native guard floor3,75GiB/growth64MiB
không dừng, C cuối4.277.710.848B; chưa image/ARM/QEMU/sanitizer/new CI/Git.
