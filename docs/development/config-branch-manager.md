# Manager prepare và registry COW

Source theo [kế hoạch](ota-config-cow-manager-plan.md). CP1 native đã đạt ngày
03/12/2026, ghi bàn giao04/12:183 test trực tiếp và110 kết quả reuse được phân
tách cuối tài liệu. Ở mốc đó chưa có IPC, updater, protected selection hoặc QEMU
của COW; IPC native đã nối ở checkpoint tiếp theo bên dưới.

Sau mốc CP1 này, [branch IPC stage2](config-branch-ipc.md#stage2--worker-bridge)
đã nối adapter vào worker, đạt CP1 riêng143/143. Result actual branch có producer,
sample worker, store_outcome và final in-process admission lease cho boundary
reply; không serialize lease hoặc biến nó thành install authority. Updater/
protected selection/production floor vẫn mở; kết quả CP1 lịch sử không tự là
evidence của IPC mới.

## Format và ownership

`sbk.config.branch-registry` v1 là JSON closed mặc định ở private root riêng, ngoài store
config cũ. Root chỉ owner.lock/registry.json và tối đa8temporary owner-minted.
Record tối đa256KiB, depth16/event32768, tối đa4job; duplicate/unknown/type/
version/BOM/NUL bị reject. Golden initial record có trong
`tests/fixtures/storage/config-branch-registry-v1.json`. Canonical encode sort
job theo operation và target version theo binding ID; revision/reset generation
là chuỗi decimal uint64, không float/leading-zero/overflow.

Native [source maintenance](config-source-maintenance.md) bổ sung closed v2
chỉ khi trusted hold được duyệt, với new-hold registry revision CAS và durable
release receipt. v1 golden byte encoding không đổi, v2 không downgrade sau
release/reset. Old reader không đọc v2; production reader-first/provider còn
mở. Latest maintenance CP1 rerun registry24/Owner149/publisher14/bootstrap10
đạt, không đổi nghĩa các checkpoint lịch sử bên dưới.

Registry pin identity/epoch riêng và source branch/version anchor do composition
cấp. Job giữ full canonical plan/context/reset epoch+generation và optional
prepared receipt. Receipt chỉ được ghi từ actual import: plan SHA, inventory
SHA thực, target versions, reserved bytes và bounded limits/capacity. Nó không
là source lease, signature, reader-floor proof hoặc quyền install/select.
Receipt có bool `recovered` bắt buộc trong development v1; provenance recovery
được ghi từ actual existing-file reservation, không phục hồi lease cũ qua reboot.

Receipt lưu plan SHA riêng. Query còn so manifest operation/request/context với
canonical plan hash và actor/trace thực: đổi plan/job/release và cập nhật riêng
receipt SHA không thể tái gán actual branch của operation cũ. Chỉ kiểm receipt
và inventory fingerprint mà bỏ binding này là không đủ.

`ConfigBranchRegistry` là serial owner của durable root; `ConfigBranchPrepare`
giữ registry và factory mapping BranchId→private root. Factory là dependency
composition, không có path trong request. Current worker source branch phải
đúng branch ID đã cấp; registry ID từ disk phải khớp composition. Source store
namespace/graph được kiểm trước begin; target IDs không được dùng lại. Default
composition không cấp `OwnerOptions.branches`, nên đường mới không tự bật.

## Worker, quyền và RAM

OwnerAction thêm prepare_branch/query_branch/reconcile_branches, chưa expose
qua wire cũ. Submit chỉ mượn plan trong call; accepted job giữ copy bounded16KiB
và trừ vào payload budget512KiB/mutation queue4/completion16 hiện có. Prepare
và query có max window2phút; action cũ vẫn admission5s/apply30s. Worker không
làm I/O trong state mutex. Stop/reset request/lease được kiểm xuyên scan/copy/
registry writes, không tự gia hạn source observation500ms thành lease.

`BranchPreparationLease` là interface trusted in-memory: valid, registry writer
floor và permits(plan). Không có implementation production hoặc caller boolean
để bật writer trong batch này. Test dùng explicit Lab proof; actual retained
ELF/image/reset/maintenance evidence còn phải nối ở updater/reader rollout.
Ordinary write/read authority không đủ prepare. Query kiểm actor/audit trước
khi mở target và authorize lại trước trả actual proof.

Result aliases có **8credit riêng**: client giữ `OwnerResult.branch` thì credit
còn giữ dù operation handle đã hủy; hết credit trả BUSY trước target I/O. Alias
giữ immutable job/snapshot cùng lifetime độc lập owner, destructor chỉ trả credit,
không gọi worker đã dừng. Plan/queue/registry/results có giới hạn; chưa đo peak
RAM256MiB cho các additions này.

## Durability và phục hồi

Begin ghi preparing trước create/copy target. Atomic publication dùng fresh
nonce temporary, full file write+sync, replace và root sync. Lỗi từ replace trở
đi trả indeterminate, bỏ cached view; open phải đọc record thật và sync root.
Temporary không được promote tự động. Metadata ENOSPC/close/sync không trả
prepared; complete target có thể còn trên disk nhưng vẫn unselected.

Sau physical import/readback mới persist prepared receipt. Duplicate completed
operation kiểm actual target thay vì chỉ dùng receipt cached. Restart query
dùng `inspect_prepared_branch` read-only có deadline: strict store2/empty ledger/
namespace/snapshot/inventory và receipt versions/hash. Không gọi open/reconcile
để chữa target. Data bị đổi thì proof fail. An unresolved preparing job không
copy/replay lại vào partial root. Explicit `recover_branch` cho complete target
đã nối qua cùng worker/lease theo [technical recovery](config-branch-recovery.md);
partial copy/cleanup còn mở. Không báo preparing là completed hoặc tự tạo
operation mới. Existing factory không tạo lại missing root/owner.lock.

Registry atomic metadata hiện xử lý ENOSPC fail closed; coordinated preallocation
cho receipt/selection cùng toàn job chưa có. Recovery byte-floor của physical
copy không được gọi là reservation cho registry root khác. Phải giải quyết tại
đợt install/selection tích hợp trước chốt full reservation gate.

## Rollover registry v3

Manager kiểm quota trước khi ghi `hold_source`. Với registry đủ bốn job,
hold mới trả `capacity` trước khi đổi bytes trên đĩa. Hold đang có vẫn
được xử lý qua đường retry/release đúng scope.

Khi reservation B8 LAB có `manager_startup`, Root có thể trả kết quả hết
quota sớm từ registry Manager. Root pin plan và cấu hình startup, kiểm
scope metadata và kho B8, rồi đọc quota dưới `owner.lock`. Đường này vẫn
nhận diện đúng hold hiện có và thực hiện các kiểm tra reservation thông
thường khi còn chỗ. Nó cho phép tách kết quả hết quota khỏi kiểm tra
journal cài đặt của một job mới dừng ở prepare.

Registry v3 giữ hai receipt của slot được chọn trong `jobs`. Trường
`lineage_anchors` cho phép dùng chúng làm gốc xác minh khi một tổ tiên
đã được thu hồi. Receipt, plan, phiên bản config và reset epoch được
giữ nguyên. Registry v1/v2 tiếp tục được đọc. V3 giữ tập thư mục
đang thu hồi, SHA checkpoint Root, SHA selection và identity kho dưới
cùng transaction. Chỉ Manager UID được cập nhật registry và thư mục
branch. Manager xác minh lại namespace của từng kho config trước khi
commit và chặn hold mới cho tới khi đã sync và thu hồi xong.

Stage của rollover dùng tên gắn digest với cả preimage và nội dung sắp
commit. Sau gián đoạn trước rename, retry chỉ dọn stage đúng payload rồi
ghi lại. Sau rename, v3 mở lại được hai branch đã chọn trong lúc tiếp tục
thu hồi. Stage không liên quan, lock đang dùng, reset/hold đang hoạt động
và inode thay đều làm lệnh dừng. [Vòng đời thư mục](config-branch-directory-factory.md#thu-hồi-branch-theo-checkpoint).

Checkpoint ARM64 ngày 05/12/2026 đã giữ note v3 sau strip trong ba bundle
LAB current/fallback/candidate. Probe native xác minh cặp đã ký, giữ
reference khi đổi vai trò slot và từ chối fallback thiếu riêng note v3.
Bản sao executable của probe có quyền private và SHA khớp ảnh đã ký.
[Evidence](../../build/evidence/native-arm64-rl09-manager-v3/report.json).

Lượt ASan/UBSan kế tiếp trên VMware kiểm cùng source bằng ba executable
link cả hai runtime, bật leak detection và halt-on-error. Toàn bộ 155 ca
đã chọn đều đạt, gồm 77 Manager branch/activation IPC, 24 registry và 54
Root/journal. Ba ca ngắt rollover vẫn mở lại được hai branch giữ và prepare
job thứ năm. Kiểm sanitizer dùng fixture native trên ext4.
[Evidence sanitizer](../../build/evidence/native-cow-manager-rollover-asan/report.json).

## Bảo toàn các bản lưu khác nhau khi rollover

Regression native của job thứ năm được mở rộng ngày 06/12/2026 trong phạm vi
Manager rollover đã duyệt. Sau mỗi fork, `FileConfigStore::commit_audited`
ghi payload riêng vào branch trước khi branch đó trở thành source tiếp theo.
Hai branch được giữ do đó có cả payload và version khác nhau, gồm các bản
lưu sau initial version của selection. Khi mở lại qua Manager startup, test
đối chiếu version hiện tại, hardware profile digest, content digest và toàn
bộ tài liệu của đúng branch, trước và sau recovery/prepare job thứ năm.

Cả ba điểm ngắt process cũ được giữ: registry stage, sau replace trước sync
parent, và sau detach thư mục retired. Job thứ năm phải kế thừa bản lưu mới
nhất của source; một commit mới trên target thứ năm không được đổi dữ liệu
của hai branch đang giữ. Đây là fixture filesystem/Manager startup native
với boot authority LAB hiện có, không chứng minh boot A/B, Runtime/Connector
stores, credential hoặc health thật. Không đổi runtime contract, schema hay
đường đọc registry v1/v2/v3.

Incremental native trên Ubuntu 22.04 VMware đạt hai bước build và **19/19**
ca trong 1,942 giây: 3 rollover process cuts, 6 directory, 7 startup và
3 held-startup. Test source SHA-256
`922510a35564885dcd9569a0e977eb8bb8ffb8b083bb53cd105dd1a6f9f40466`
khớp mirror đã chạy. Fixture ext4 đã dọn; giữ cache Debug cho lượt tiếp theo.
[Báo cáo](../../build/evidence/native-cow-saved-data-rollover/report.json)
và XML/log cùng thư mục lưu kết quả thực tế. Không chạy QEMU, sanitizer,
full matrix hoặc CI mới cho thay đổi chỉ mở rộng regression này.

## Factory reset

Khi opted-in, trước source purge phải persist barrier pin operation/expected/
actor/trace/branch. Nó chặn prepare, làm mọi job ineligible và giữ readiness
maintenance. Chỉ actual verified backend reset completed đúng context/expected/
target mới tiến reset epoch và monotonic reset generation. Dùng lại một mã
epoch không hồi sinh job cũ vì generation khác; audit không bị xóa.

Nếu source reset hoàn tất nhưng lease hết hoặc registry ack lỗi, source factory
data đã được giữ nhưng owner còn maintenance. Reconcile_branches với grant mới
kiểm actual completed reset rồi ack; ordinary reconcile không được xóa fence.
Restart đọc registry, không trả ready khi barrier/source namespace không hợp lệ.
Đây mới xử lý source và các **prepared/unselected** jobs. Toàn bộ retained/
selected branch purge, protected startup enforcing barrier và GC còn mở; không
gọi native barrier này là reset end-to-end qua slot đã nghiệm thu.

## Checkpoint của batch

Incremental nhóm registry/owner/storage/model một lượt rồi test nhóm bị ảnh
hưởng; reuse platform23 không đổi. Regression native filesystem: prepare/query
restart, metadata uncertainty/temporary, permissions/lease/stop, quotas/snapshot
lifetime, target tamper, reset barrier/generation và legacy owner. Sau đó mới
đóng nhóm concurrency bằng TSan subset ở CP2 của luồng worker/IPC/selection.
Không chạy full matrix/ARM cho từng file; không nhận R9 artifact cũ là code này.

Guard6GiB của cohort lớn đã chặn lần gọi đầu trước compile vì C còn4,66GiB.
Native-only batch không tạo image/QEMU: sau retire staging R9, cho512MiB growth
budget và giữ margin4GiB, đo mỗi2s; vượt budget sẽ dừng đúng process group của
build/test. Đây không phải nới điều kiện chạy QEMU hoặc báo Windows đã reclaim
allocation ext4. Disk facts/log tại evidence cùng checkpoint.

## CP1 đã đạt

Initial build92,979s đạt; registry14/14, Owner95/96. Một ca mới gọi helper view
trong thời điểm reset cố ý khóa view, gây fixture failure; đã chờ qua observable
peer purge/factory version thay vì yêu cầu authoritative view khi đang reset.
Rà kèm phát hiện thiếu binding giữa stored plan và target manifest; đã thêm
plan SHA vào receipt và read-only verify operation/request/context trên actual
target. Coherent plan swap regression đã đạt.

Attempt1 incremental85,778s, registry **14/14**, Manager COW **10/10**,
storage **146/146**, model **13/13**: **183 trực tiếp**. Dùng lại87 legacy Owner
đã đạt trong lượt đầu và23 platform không đổi; không gọi293 là full suite mới.
Source hashes tại mốc CP1 khớp checkpoint. Evidence/log/XML/cache/SHA tại
`build/evidence/config-branch/manager-cp1/` và `attempt1/checkpoint.json`.
Disk guard không dừng build/test; C cuối4.985.708.544B, không có image/QEMU mới.

Đã kiểm actual filesystem: prepare→durable receipt→restart/query, uncertain
publication không lặp copy, stop/revoke giữa copy, target tamper/plan swap,
permission trước target I/O, result credits8, pending reset và ack bằng fresh
lease; barrier/counter qua restart và dùng lại epoch không hồi sinh job cũ.
No production writer-floor implementation, no IPC/boot/QEMU mới; partial
preparing root chưa có reconcile an toàn, coordinated receipt reservation,
selected/retained branch reset/GC còn mở. Chưa commit/push/CI mới.

## B8 · Thu hồi job OTA chưa phát effect

Trong composition native bật B8, Root và Manager dùng cùng kho riêng
`BranchAbandonmentIndex` trên filesystem có khóa owner. Root đọc selection
của hai slot, install context, ledger và Root job records. Thành phần
`BranchAbandonmentSources` phải giữ lease của các owner liên quan và chứng
minh job đã kết thúc trước dispatch. Nó kiểm cả boot/trial/last-good,
installed reference, archive/draft, reader và phần việc OTA còn mở. Thiếu
nguồn, reader cũ, reset đang chạy, source hold hoặc còn tham chiếu thì giữ
job. Xác minh lại context, selection và digest bằng chứng trước khi Root
trao permit nội bộ, trong cùng deadline và stop token.

1. Manager lưu pin container, khóa và thư mục đích theo inode lúc tạo đích,
   trước copy. Nếu crash trong lúc ghi pin, `recover()` chỉ settle pin từ
   đúng digest hai trạng thái, prefix đã ghi và đích đang khóa. Nếu mất tiến
   trình trước khi có pin hoặc stage kiểm được và vẫn còn đích, hệ thống
   giữ nguyên thư mục đó để đối chiếu.
2. Root commit dấu hủy ràng buộc registry, revision, reset, job, plan và
   digest bằng chứng. Manager kiểm lại nguồn, entry chính xác và receipt
   `prepared` nếu còn đích. Thư mục đã ghim được đổi tên sang `.retiring`,
   dọn dưới khóa rồi sync theo cơ chế rollover. Nếu đích vắng, Manager xác
   minh cả tên gốc lẫn tên `.retiring` dưới khóa container.
3. Manager chỉ bỏ entry bằng CAS sau khi xác minh đích đã vắng. Khi mở
   lại, đối chiếu đúng revision hoặc revision kế tiếp đã bỏ entry. Giữ
   chặn cấp mới đến khi ghi xong trạng thái hoàn tất. Replay theo job ID,
   operation ID hoặc target branch cũ bị chặn qua restart. Job đã cài vẫn
   theo rollover và checkpoint retirement.

Mỗi registry giữ giới hạn bốn job. Kho riêng dùng `index.json` format v1,
giữ tối đa bốn pin cho job đang tồn tại và 32 dấu hủy. Khi đủ 32 dấu hủy,
B8 trả `capacity`. Việc dọn dấu hủy cần cutoff bền vững bảo đảm chống replay.
Kho riêng chỉ được mở bởi composition đã bật, còn codec registry v1–v3 và
IPC duy trì phiên bản hiện hành.

CP2 native dùng các owner filesystem thật cho selection, install context,
Root job record, registry và branch. Boot, archive, effect và khả năng
reader được mô phỏng qua `BranchAbandonmentSources`. B8 vẫn chưa bật trong
OTA triển khai. Việc bật cần nối các nguồn này và xác minh cả hai reader
đã ký giữ được fence qua rollback. [Kế hoạch và ca kiểm](b8-ota-branch-abandonment-plan.md).

CP3 đã bổ sung lệnh quan sát nguồn `--inspect-b8-sources` cho trial helper
LAB, dùng actual preimage của reservation, NOR/last-good và archive pin.
Đường này chỉ đọc, báo riêng cặp reader Root/Manager và cổng archive.
Startup và thu hồi vẫn cần transaction đóng grant trước effect và kiểm qua
hai slot. [Kế hoạch và trạng thái CP3](b8-ota-branch-abandonment-cp3-plan.md).

Trong composition native, `run_pre_effect` ghi dấu hủy v2 trước khi đóng
hai reservation Root theo pin vật lý. Manager xóa source hold của đúng
job cùng lần CAS bỏ entry. Source hold tiếp tục chặn thay đổi nếu Root còn
reservation hoặc thu hồi dừng giữa chừng. Root ghi hoàn tất sau khi đối
chiếu revision và trạng thái Manager đã commit. Readback journal và signed
startup trên QEMU vẫn cần nghiệm thu trước khi bật chức năng.

Trial helper LAB có đường đóng với receipt hủy trước dispatch của Supervisor.
Root chuyển bước dọn branch và commit registry cho worker tách UID/GID.
Root giữ lease, kiểm peer, preimage NOR và trạng thái registry sau khi
worker đã kết thúc. Manager startup kiểm cùng kho fence trước khi hạ quyền.
Đường prepare qua broker còn cần cách ghi exact inode từ đúng worker vào
kho Root trước khi ký reader B8. [Checkpoint CP3](b8-ota-branch-abandonment-cp3-plan.md#bằng-chứng-native-cho-lệnh-đóng-và-startup).

Root kiểm toàn bộ ledger đã finalize theo chuỗi context/selection hiện hành
trước khi đóng reservation. Ledger đã publish trước đó vẫn được tính đúng
khi đã qua slot kế tiếp, bằng replay đúng transition và hash preimage.
Giữ toàn bộ ledger lịch sử và chỉ xử lý hai reservation của job hủy.
[Kiểm thử lịch sử](b8-ota-branch-abandonment-cp3-plan.md#lịch-sử-ba-job-và-một-reservation-chờ-đóng).

Với LAB bật B8, Manager đưa inode thư mục vừa mở qua kênh riêng sau khi
hạ quyền. Root ghim và tự xác minh registry, hold, các khóa và thư mục
trước khi ghi index. Manager kiểm ACK và đo lại đích trước khi chép.
Recovery từ pin đã commit phân biệt thư mục rỗng đúng inode với thư mục
đã viết dữ liệu cần kiểm exact bytes. [B8 prepare](b8-ota-branch-abandonment-cp3-plan.md#ghi-pin-từ-manager-qua-tiến-trình-root).

Signed QEMU đã kiểm cả bốn inode ở job B1 thực với UID/GID Manager 21001.
Sau rollback B → A0, index B8 và registry đọc offline giữ nguyên. Ca
reader này dùng pin prepare đang tồn tại. Nghiệm thu dấu hủy và chống
replay qua rollback là bước CP3 tiếp theo.
[Kết quả B1 → A0](b8-ota-branch-abandonment-cp3-plan.md#rollback-reader-đã-ký-b1--a0).
