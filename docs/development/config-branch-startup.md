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
đã nối native startup scenario; chưa actual Root journal/privileged entry hoặc positive
NOR grant checkpoint. Issuer cần ghép actual kernel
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

## Kiểm thử và phần còn mở

Native test dùng actual Linux private roots/factory/registry/FileConfigStore và
ConfigOwner: B prepare→save→owner restart→B saved revision, fallback A unchanged;
wrong boot slot/release/gen/op/job/raw SHA/reset/barrier/receipt, missing/empty,
hardware/generation mismatch, revoke và thay registry trong startup. Store kiểm
CAS, durable reopen, rename/sync uncertainty, temp/quota và adversarial JSON.

Kết quả chạy ghi tại SESSION và checkpoint evidence. Chưa nghiệm thu ARM/QEMU
của code này, actual Root issuer/startup composition, retained-global reset/GC,
coordinated reservation, reader-first capacity16 rollout hoặc physical board.
Baseline9dc QEMU trước đó không phải evidence cho startup mới; RL09 giữ mở.

CP1 ngày04/12/2026: **61/61 native** (selection7, branch Owner40, registry14).
Owner40 gồm startup7 và regression BranchOwner/IPC/factory33. Incremental cuối
28,264s, tests0,275s/9,676s/2,274s;14 execution UID65534 rerun đạt, không tính
thành75 distinct test. Sources18 SHA/cache/binary hashes/XML/log tại
`build/evidence/config-branch/startup-cp1/attempt2/`. Initial compile Werror và
intermediate59 pass giữ evidence riêng. Native guard floor3,75GiB/growth64MiB
không dừng, C cuối4.277.710.848B; chưa image/ARM/QEMU/sanitizer/new CI/Git.
