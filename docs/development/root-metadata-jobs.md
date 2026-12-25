# Reservation job của Root metadata publisher

Theo [B1 plan](ota-root-metadata-job-plan.md). CP1 native ngày04/12/2026 đạt
84/84, ASan/UBSan84/84 vàUID65534 rerun84/84. Không dùng checkpoint48 của primitive làm bằng chứng B1.
Đây là metadata job, chưa là native global install authority/whole-job/NOR grant.

## Chế độ và ownership

Constructor2roots giữ legacy exact-size publisher. Constructor3roots thêm job
root private/provisioned/locked, khác context vàselection; không tạo anchor.
Chế độ3roots yêu cầu reserve_job trước publish, không fallback allocation cũ.
Input phải hợp lệ trước I/O. Root API chỉ cho trusted serial install coordinator,
không RPC; native Root UID/signature/slot/source/readers/reset còn composition B2.

reserve_job nhận reservation_id32hex khác stable install/job/preparation IDs,
bound full request. Dùng install-ID.tmp vàselection-ID.tmp ở hai metadata root,
capacity16KiB/inode thật. Reserve cả hai trước payload; live resource giữ owner
locks. Sau đó ledger manifest được write/sync trong reservation-ID.next, sync
directory/root rồi directory publish no-replace sang reservation-ID. Max4
retained/pending jobs; max8 temps/root giữ nguyên. Không GC hoặc tái dùng tên.

`open_job` mở lại reservation đã finalize theo ID và đọc immutable request từ
ledger. Publisher kiểm preimage hoặc committed bytes, inode, extent và free
floor như `reserve_job`, đồng thời xác minh durability. Job thiếu trả
`not_initialized`. Chỉ có `.next` trả `recovery_required` để install owner
reconcile. Cả hai trường hợp giữ nguyên file đã có. Sau khi publish, reopen
trả handle mới mang trạng thái metadata complete.

`read_committed_job` cho health foreground đọc request từ ledger finalized
sau khi context và selection đã cùng publish. API đối chiếu canonical
manifest, exact committed bytes và hai inode ban đầu. Ledger chỉ có
`.next`, job khác scope, metadata mới publish một nửa hoặc inode thay thế
đều làm mất bằng chứng. Đường đọc này dùng cho việc tiếp tục trên tài nguyên
đã cấp khi floor không còn. Nó trả request để mở đúng record session, giữ
nguyên file và không cấp handle publish hay quyền ghi NOR.

`read_job_state` dùng cùng phép kiểm cho cả metadata trước và giữa hai lần
publish. Nó trả phase `reserved`, `context_published` hoặc `committed`.
Hai phase đầu kiểm preimage và inode/extent còn giữ ở stage tương ứng.
Recovery dùng phase để phân biệt job chỉ có install evidence và kết quả
activation đòi cặp metadata đã commit. Đường đọc giữ floor độc lập, vì
receipt được ghi trên tài nguyên đã reserve.

`inspect_jobs` kiểm kê cả ledger finalized và `.next` dưới các khóa hiện
có. Mọi entry đều tính quota. Request và dung lượng stage khai báo lấy từ
manifest canonical. Phase chỉ xuất hiện khi đối chiếu được inode và nội
dung của stage hoặc metadata hiện hành. Ledger cũ sau các lần publish tiếp
theo có thể còn manifest nhưng phase chưa xác minh được. Inventory này là
đầu vào của [kiểm kê COW](native-journal-fixed-slots.md#kiểm-kê-reservation-trước-rollover).

Manifest closed format sbk.edge.root-config-reservation/version1, max64KiB,
chứa revisions/source/target/after documents, before raw SHA và actual capacity
inventories. Parser reject duplicate/unknown fields/version, depth>16 hoặc
object>32keys, non-integer/layout sai; native verifier đối chiếu inode thực.
After documents được reconstruct bằng chính storage encoder (canonical pretty
JSON), không dùng compact dump của object lồng; job manifest có canonical riêng.
Manifest là Root-private resource binding, không signature.
Job format ở root riêng và chưa bật trên image/retained-reader rollout.

Opaque RootConfigReservation chỉ do publisher tạo sau actual reserve/verification.
valid là lifetime in-memory, metadata_complete là trạng thái đã revalidate;
không thay inspect(read_only) trước grant. Refresh/error/stop invalidates proof;
stale proof không giữ resource FDs sau publisher stop. Request/id immutable;
không dùng serialized DTO hoặc caller boolean để mint activation authority.
`inspect` và `publish` trả cùng handle của reservation đang active. Activation
gate pin handle đã hoàn tất và xác minh lại trước grant. Mở lại cùng ledger cấp
handle mới, vì vậy permit cũ bị thu hồi dù metadata trên đĩa không đổi. Hai
constructor giữ schema/layout hiện tại, kể cả khi chưa nạp reservation.

## Ghi, kiểm và phục hồi

Job mode ghi đúng inode đã reserve. Zero stage dùng write_record; expected
sealed bytes/main dùng verify_reserved_record +existing confirmation/sync,
không tạo inode thay thế. Context trước selection, exact old-byte CAS, admission,
sync/readback và source preservation giữ như legacy. Native verifier kiểm
root/owner-lock/parent/file IDs +exact payload tại stage/main, no write/allocate/
sync; hash bytes bằng nhau trên inode khác vẫn không đạt. Read-only inspect
kiểm ledger và actual resources khi có active reservation, không fsync. Stage
chưa ghi phải còn đủ extent thật trên dải bytes đã reserve. Publisher kiểm lại
cả hai stage hoặc main inode trước khi trả handle, kể cả sau khi ledger đã
publish. Nếu mất extent sau commit ledger, publisher giữ ledger và từ chối
cấp handle để Root xử lý phục hồi. Inspect
loaded một mình không là job-ready; khi chưa load job vẫn có thể đọc metadata
để lập request. Failure giữ staging/evidence và
invalidates handle, không tự bỏ qua reservation mode.

Trong phase [COW reserve](native-journal-fixed-slots.md#đường-installer-cow),
installer giữ metadata reservation đã commit nếu fixed-health record store
chưa hoàn tất. Cùng hai reservation ID, canonical plan và metadata preimage
cho phép xác minh lại hai inode đã giữ và cấp phần record còn thiếu. Chỉ
state có cả hai handle đã kiểm mới xuất readiness cho supervisor.
Khi kho record hết chỗ, COW reserve từ chối trước khi tạo metadata ledger
mới. Retry giữ nguyên ID và vẫn phải đối chiếu scope, inode và extent.

Job mode kiểm free-space floor qua từng root context, selection và ledger
trước reserve/reopen, trước khi trả handle, trong read-only inspect và trước
khi publish đổi metadata. Mỗi kết quả được đối chiếu riêng với cùng floor,
không cộng free space giữa các root. Nếu mất headroom, publisher thu hồi
handle, giữ ledger và inode để phục hồi. Floor là điều kiện bổ sung cho
identity/extent và dung lượng đã reserve trên hai inode.

Restart có complete manifest ở final hoặc .next: verify scope và actual bytes/
inode, sync/reconcile ledger rồi mở lại unused records hoặc confirm sealed/main.
Reopen kiểm extent trên inode đã ghi trong ledger và từ chối vùng bị thủng.
Không cấp phát lại phần dung lượng đã mất trên stage. Manifest tiếp tục dùng
version 1, không cần migration.
Consumption derive từ actual metadata, không ACK/counter khác. Partial/foreign
payload hoặc thiếu complete manifest trả recovery_required, không overwrite.
Pre-manifest cancellation/adoption và full Root job/journal lineage còn B2;
không công bố fully recoverable install từ metadata checkpoint. Dev/inode IDs
không anti-reuse token: Root ledger/reference/reset policy phải giữ namespace.

## Thu hồi ledger đã được thay thế

Root maintenance truyền binding từ checkpoint v2 cho `reclaim_retired`.
Publisher kiểm cả hai slot đã tiến qua generation cũ và metadata hiện
hành coherent. Nó kiểm inode của kho, khóa, thư mục và manifest cùng SHA
manifest, rồi đổi tên ledger sang `reservation-<id>.retiring` và sync parent.
Retry đối chiếu đúng thư mục đã tách. Nó xóa manifest trước, sync thư mục,
rồi bỏ thư mục và sync parent. Ledger ở trạng thái `.retiring` tính vào
quota và chặn reservation mới. Context, selection và các ledger còn quyền
boot được đọc lại dưới khóa đang giữ.

## Checkpoint và phần còn mở

Đã kiểm platform51 (48 cũ +3 verifier) vàpublisher33 (14 legacy +19 job/fault),
cùng84 cases chạy native/ASan/UID65534, không cộng thành252 distinct. Actual temp-root/process death sau ready directory,
seal, context rename; before/after rename/write faults; quota, malformed manifest,
same-bytes foreign inode, raw CAS, admission revoke và no replacement creation
on restart đều đạt; positive read-only kiểm không sync/reserve/write. Không
giảm assertion để qua lỗi: attempt1 sửa Werror indentation; attempt2 sửa test
wrapper FileWork argument; attempt3 phát hiện decoder compact/pretty mismatch,
51 platform +14 legacy qua nhưng19 job fail. Attempt4 gọi storage encoder đúng,
84/84 đạt; failed attempts được giữ.

Final native incremental build9,039s, tests0,336s/2,013s; ASan build131,799s do
header platform làm rebuild storage phụ thuộc, tests0,471s/5,383s. UID65534
0,530s/4,067s, skipped0. Chỉ hai target, không full matrix/TSan. Source21 SHA
unchanged/cache/ELF/XML/log/commands/nonroot/instrumentation tại
`build/evidence/root-metadata-jobs/attempt4/` và`asan1/`. Năm affected translation
units có -fsanitize=address,undefined; cả hai actual ELF NEEDED libasan/libubsan
và SHA khớp checkpoint. Native cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a;
ASan cache9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9.

Floor3,75GiB/growth64MiB không dừng; C cuối native4.227.100.672B,
ASan4.181.839.872B. Chưa NOR/ARM/QEMU/power-cut/HIL/newCI/Git. Giữ RAM256MiB/
haiWAN-LAN, native disk floor3,75GiB và image gate6GiB, tunnel/board sau.

B2 còn actual global Root owner/lease, same-inode journal dispatch/health
reservation, source/readers/reset/actual install binding và cancellation của
pre-manifest/partial cases. Job ledger này chỉ bao phủ context/selection; chưa
claim whole-job resource authority. Privileged foreground, retained-reader
declaration/rollout và signed R→W/QEMU vẫn chưa nối. RL09/P0 chưa chốt.
