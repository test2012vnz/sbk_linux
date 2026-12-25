# Native journal với fixed physical slots

## Phân loại toàn inventory Profile3 — CP1 và cold health LAB

Cold4 Root913 qua finalization838222us/40419us và Main startup nhưng scoped
confirmation unwind1078614us trước final grant; reader check kết thúc ở1025984us.
Cache decode health đã giảm một phần parse lặp, chưa đủ original1000ms.
Readback sau diagnostic stop xác nhận intent/plan durable, last-good1 và health
markers cũ giữ nguyên, chưa health effect mới. Snapshot cold4 giữ cho recovery.

Profile3 Publisher nay memoize thành công của `inventory::classify` theo toàn
bộ map tên/bytes tự sở hữu và checkpoint identity (SHA256/generation/version).
Planned install và FormatSet là immutable của publisher. Mỗi call vẫn lấy
checkpoint thực trước cache lookup; physical capture, owner/inode/envelope/
unused extent, namespace/activation, capacity và actual reader checks vẫn theo
đường cũ. Candidate bytes vẫn qua validation; cache chỉ thay phần parse thuần,
không chứng minh bytes đã được ghi hoặc synced, không tạo authority. Key khác
xóa kết quả cũ trước classify; classify lỗi không tạo cache. Có `.next` thì
luôn classify, không cache trạng thái staging/recovery.

Cache riêng cho một serial Publisher, giới hạn bởi inventory quota/payload
bounds hiện có, không giữ borrowed checkpoint reference hoặc snapshot view.
Profile1/2 giữ đường classify cũ. Regression mới warm inventory sau complete
boot rồi thêm named plan sai: lease phải giữ trạng thái revoked cả sau khi bỏ
file thêm vào. Ca khác đặt valid outer record/plan codec nhưng previous proof
sai; full inventory phải từ chối lặp dù health decode riêng vẫn đọc được plan.
Dùng lại các ca warm-cache physical bytes/extent và checkpoint/retirement.
Debug lượt đầu23/24 đạt, ca namespace có expectation phục hồi lease sai và đã
sửa theo actual owner contract. Debug r2 đạt25/25 trong19636ms; ASan/UBSan25
đạt47903ms. Instrumentation, source/log/binary SHA và cleanup3temp roots đã
kiểm; [CP1 report](../../build/evidence/qemu-vmware-rl09-cow-startup/inventory-parse/cow-inventory-parse-cp1-report.json)
đã SCP/SHA verify. Scope12 reuse kết quả trước, không full matrix mới. ARM6steps
đạt; Root261/Gateway85 package đã lưu manifest/seal/source lineage và đối chiếu
SHA. Signed cohort14347 đã đạt startup3/install5/health/release và readback
lưu bền, archive đã SCP/verify; xem [QEMU checkpoint](rl09-qemu-vmware.md).
Root effect1 và Main receipt_verified cùng op/PID, marker grant_health_ready
883547us từ Root enter, original1000ms giữ. Cold5 đã đạt actual new boot/op,
last-good1→2/previous hash, Root/Main/NOR và registry5/26credentials giữ nguyên;
archive/checkpoint đã SCP/SHA verify. Marker grant_health_ready953108us trên
cold; original1000ms và freshness500ms giữ. Chưa COW fallback/full preservation/
5jobs pass, không suy timing guest thành physical timing.
Không đổi schema/layout/reader note hoặc deadline.

## Giải mã health từ fresh physical capture — 06/12/2026

Cold3 Root365 đã qua startup finalization nhưng scoped confirmation unwind
ở1129194us, vượt original1000ms trước final grant. Readback xác nhận chỉ
counter bootloader3→2; marker health cũ, last-good revision1, raw slots và
registry5 giữ nguyên. Intent/plan của boot mới đã durable, chưa receipt/good.
Guest được dừng chủ động sau lỗi đã quan sát để giữ pending recovery case;
không phải cold health pass. Xem [QEMU evidence](rl09-qemu-vmware.md).

Publisher nay chỉ memoize kết quả giải mã `health::inspect` theo đủ24 payload
bytes của cùng immutable planned install. Cache sở hữu `std::string`, không
giữ `string_view` của `RootJobRecordSnapshot` đã hết lifetime. Input khác sẽ
xóa cache trước decode; decode lỗi không giữ kết quả cũ dùng được cho input
mới. Candidate trước write vẫn được inspect riêng. Mỗi đường sử dụng view
vẫn capture vật lý mới, kiểm owner/binding/envelope/unused extents và các
inventory/activation/namespace checks hiện có; không cache I/O, capacity,
reader floor, window hoặc effect authority. Dung lượng giới hạn bởi24 slots
và declared payload budget của reservation. Publisher vẫn có một serial caller.

Regression kiểm một boot đã complete và warm decode, sau đó mất unused extent
hoặc xuất hiện outer record hợp lệ nhưng health payload sai. Debug12scope và
23fixed-health đạt (fixed23:22785ms). ASan/UBSan23fixed-health đạt74414ms;
instrumentation đã kiểm bằng dynamic symbols. Source/log/binary SHA và temp
cleanup được ghi trong [CP1 report](../../build/evidence/qemu-vmware-rl09-cow-startup/health-decode/cow-health-decode-cp1-report.json)
đã SCP/SHA verify. Không full matrix mới.
ARM incremental6steps đạt; package Root9138d059679dad90a5ff6285923acaf06fcb48585e9c770bb6d933f2a9c630f2,
Gateway85 giữ nguyên, ba mapped Root actor installer/trial/health đổi byte.
Manifest/seal/source lineage đã SCP/SHA verify; đủ bốn image ký A0/B0/B1/A2,
metadata signed/settings/cohort-lineage/source hashes cũng đã đối chiếu.
Pipeline12886 baseline startup3/install5/health/release đạt; readback trên copy
và archive đã SCP/SHA verify tại [QEMU checkpoint](rl09-qemu-vmware.md).
Marker grant_health_ready924117us từ Root enter, scoped effect giữ original1000ms;
Main receipt_verified và Root
effect1 cùng operation/PID. Cold4 đang kiểm boot mới/last-good revision2;
chưa suy baseline thành cold health hoặc full preservation pass.
Không đổi wire/schema/reader note, deadline1000/500ms hoặc storage layout.

Ngày04/12/2026. Component native đã đạt CP1 theo [plan](ota-root-journal-slot-adapter-plan.md).
Đây là storage adapter cho native LAB journal, chưa là global Root owner hoặc
Parent authority; chưa có CLI/profile/capability note kích hoạt writer mới.
Mode5 và frozen QEMU R2 giữ nguyên. Các kết quả kiểm thử được ghi riêng bên dưới.

`tests/lab/rauc_journal_slot_adapter.hpp` dùng application
`RootJobRecordSession`. Request gồm một `journal-binding` và pool cấu hình
1..126 entries ở Profile1, mặc định32. Profile2 có hai dedicated dispatch
records và tối đa124 generic entries, theo [dispatch technical](native-fixed-slot-dispatch.md).
Mỗi generic slot có payload tối đa4226byte: hai byte độ dài
tên (big endian), tên logical tối đa128byte, raw native record1..4096byte.
Tên `.json` và bytes được kiểm bằng native inventory/codecs/history trước ghi;
outer envelope/manifest giữ actual inode và full job/reset/release scope.
Physical manifest/rNNN.bin đã có từ store admission; publish không tạo tên
nonce mới trong journal. Adapter không tạo `.next` hoặc rename.

Binding v1 `sbk.edge.native-journal-slots` chứa device/inode của actual journal
root và owner.lock, UID/GID, hash planned install intent. Constructor cần phân
biệt initialize/open: initialize chỉ dùng toàn bộ virgin slots; open từ chối
binding thiếu/sai, không tự tạo lại. Trước khi ghi `journal-binding`, planned
install phải khớp generation, release và source/target trong session. Cả
`job_id` và `installation_operation` phải khớp `installed.job` của RAUC.
Adapter LAB này
giữ slot labels A/B của codecs native, không thay hardware config đa board.
Record install intent phải đúng toàn bộ planned bytes; disarm bind đúng hash
install; records có generation và health plan phải thuộc generation hiện tại.

Publisher có optional logical view; default implementation giữ named-file path.
Install/health/last-good/fallback journals và readonly inventory hợp nhất named
files với logical view. Trùng tên bị từ chối dù bytes giống nhau. Lỗi đọc,
binding, scope, inner/outer envelope hoặc namespace không được biến thành
absence/fallback. Consumer không nhận physical slot index làm semantic ID.
Legacy named history vẫn có thể được đọc cùng new records. Không tự migrate
hoặc sửa/xóa legacy stage; có stage thì mapped publish từ chối để cancellation
owner xử lý. Raw files vẫn theo các protected-file/lease checks hiện có.

Readonly `RootJobRecordSession::capture(maximum_payload_bytes)` trả bytes tự
sở hữu theo sorted keys của immutable request; giới hạn tổng declared payload
và caller budget≤1MiB. Kiểm header trước/sau, từng original inode/envelope,
không sync/allocate, không chứng minh unused extents hoặc grant. Việc này tránh
lặp full directory scan cho từng key trong pool. Adapter vẫn capture mới cho
mỗi thao tác; không giữ view cũ làm quyền ghi. Serial owner hiện chỉ mở một
active job session; multi-job composition/GC còn phải triển khai.

Exact retry logical gọi store.put cùng payload để confirm durability, không
ghi payload lần hai; exact legacy retry sync actual named file. Callback cut
của adapter chỉ báo directory_synced sau put hoàn tất; không báo create/rename
hoặc các điểm giữa write/fsync mà adapter chưa quan sát. Fault của platform
và process death là evidence riêng, không được suy thành power-cut.
Install/disarm/activation intent và receipt idempotent đều đi qua confirmation
đó khi dùng mapped backend; sync riêng thư mục legacy không đủ. Sáu regression
inject lỗi actual record sync xác nhận retry không trả thành công và session
bị revoke. Legacy publisher không thêm lần đọc receipt cho đường confirmation.

Một install-history snapshot giữ một logical value view trong đúng call/lease
đang chạy, dùng lại bytes khi kiểm cross-reference. Không đọc lại toàn pool
cho từng reference; không giữ cache này qua publication hoặc effect. Bounded
capture vẫn được kiểm lại ở thao tác sau. Regression đếm actual LinuxFileIo
read calls để chặn việc một snapshot quay lại quét toàn pool nhiều lần.

Completion check đòi ít nhất6 unused slots và strict actual extent verification
của session; đây là margin storage cục bộ, chưa giữ đủ budgets của mọi writer
hoặc volume trong job. Không cho dùng capture/no-error/free-space thay check.
Khi health bank preinstall ghép với mapped publisher, publisher đối chiếu cùng
install identity và kiểm journal sạch trước khi Bank tạo resource. Publisher
kiểm lại khi mở lại, kiểm pending hoặc seal Bank. Số slot cần được tính từ
những tên còn thiếu trong hai disarm, hai install và activation intent/receipt.
Profile1 cần sáu generic slots lúc đầu; Profile2 cần năm generic slots và hai
record dispatch chuyên dụng còn trống. Mỗi slot chưa dùng phải có extent thật.
Nếu Journal bật fallback, Bank kiểm thêm tám generic slots. Lượt ghi quan sát
fallback cuối trong số tối đa ba lượt vẫn cần thấy sáu slots trống, kể cả slot
của chính nó. Pool trước disarm cần tối thiểu 14 generic slots ở Profile1
hoặc 13 generic slots và hai record dispatch ở Profile2. Bank giữ inode health
riêng. Preflight còn kiểm tổng tên hiện có, các record disarm/install/activation
còn thiếu, tối đa bốn tên journal mỗi health session và ba quan sát fallback
so với giới hạn 123 tên của writer fallback. Writer Profile2 tính receipt
activation là một tên journal. Sau disarm/install, record đã lưu chỉ tính một
lần. Foreground còn phải reserve ngân sách admission, retention/rollover và
xác minh quyền effect.
VMware kiểm case thiếu slot trước disarm và xác nhận health sau fallback trên
inode Bank đã reserve. Ca biên quota 110/111 tên xác nhận check ở ngay trước
reserve và sau khi các record install đã durable. Snapshot quota đạt 385/385
ca journal native và 2/2 actor contracts. Snapshot trước thay đổi quota đạt
68/68 ASan/UBSan trong nhóm journal. Xem [SESSION](../../SESSION.md) để đối
chiếu source và báo cáo.
Protocol2 activation có witness liên quan Parent no-grant proof. Profile1
tiếp tục deny protocol2; raw-bank FD APIs/direct raw receipt path từ chối mapped
backend trước ghi. Explicit Profile2 có open_mapped_dispatch/resource path
riêng, marker/receipt append-only và checkpoint riêng trong technical dispatch.
Protocol1 record storage test không được coi là nghiệm thu protocol2, và native
dispatch storage test không được coi là live Parent/foreground/COW pass.

Mở rộng tiếp theo theo [dispatch plan](ota-fixed-slot-dispatch-plan.md), cần
compose actual dispatch resources, native owner/source/reset/
readers, metadata và Manager/Root broker; reader-first R→W, COW foreground,
retention/rollover và QEMU cuts. Không đóng RL09 từ component này.

## Profile3 – health dùng tên vật lý cố định

Profile `fixed_health` thêm journal binding version 3. Nó giữ protocol2 cho
dispatch và dành 24 record riêng cho tối đa bốn boot. Mỗi boot có sáu key
`journal-healthN-{admission,good,intent,outcome,plan,receipt}`. Payload tối đa
4 KiB mỗi key, giữ nguyên codec journal và envelope 80 byte của Root record
store. Tối đa 100 generic slots. Các inode `rNNN.bin`, manifest và lock được
tạo và sync khi reserve job.

Admission chiếm quota ngay cả khi boot chưa gửi health intent. Reader đối
chiếu boot, job, slot, image SHA và bytes admission trước khi hiện intent.
Reader kiểm plan, terminal và last-good cùng operation, generation và đúng
codec. Một boot chỉ giữ một operation và một terminal. Duplicate giữa
generic, dedicated và thư mục legacy bị từ chối. Mỗi lần capture Profile3
xác minh inode gốc và các extent chưa dùng. Vòng mở lại kiểm đúng request
và binding version 3. Profile1, Profile2 và named-file mode5 tiếp tục dùng
layout đã có, với rollout reader trước writer.

Preflight disarm/install đòi đủ pool generic, dispatch và các slot health
trước ghi intent. Admission, intent, plan và witness mới giữ free-space
floor. Sau effect, việc mở lại, đọc hoặc ghi terminal vào đúng inode đã
reserve có đường `reserved_only`. Đường này vẫn kiểm extent, bytes, owner,
durability và namespace. Cạn chỗ tạo directory entry không buộc profile
phải đổi tên. Nếu filesystem từ chối write/fsync, lỗi vẫn trả về và giữ
evidence để phục hồi. Test fault injection mất headroom xác nhận chặn boot
mới và ghi lại receipt/last-good vào inode gốc sau restart.

Reader của generation dùng cùng logical view để tìm plan và receipt. Root
activation guard nhận publisher khi đã có config gate, ghép hai slot
dispatch theo profile và đòi đo được note fixed-health từ ELF thực tế của
hai slot trước khi phát sinh ghi. Target W health owner phát note
`dispatch-capacity:1` và `fixed-health:3` kể cả sau strip. Target R và
limited giữ nguyên các khai báo của chúng. Signed images vẫn phải qua
rollout gate trước khi chọn Profile3.

### Đường installer COW

`sbk-edge-rauc-install-lab --reserve-config-generation <absolute-policy>`
cấp tài nguyên cho job trước khi gửi source hold. Policy Root
`sbk.edge.rauc-config-reserve`, version 1, có `plan_path`, `installed_trust`,
`candidate`, `metadata` và `records`. `installed_trust` và `candidate` dùng
cùng contract như installer bên dưới. Dùng lại các root và reservation ID
trong `metadata` và `records` ở mọi phase của job.

Lệnh reserve chạy candidate reader, xác minh chữ ký của candidate và hai
slot đang được giữ, rồi lấy metadata revisions, source/target, reset lineage
và generation tiếp theo từ state đã đo. Root kiểm ngân sách journal trước cấp
phát. Profile3 với fallback cần tối thiểu 13 generic slots ở job mới, cộng
hai slot dispatch và các slot health riêng. Root cấp metadata ledger rồi
record session dưới owner lock. `config_branch_reservations_ready` chỉ phát
sau khi xác minh hai reservation, các extent chưa dùng và trạng thái
NOR/install journal còn nguyên.

Nếu metadata đã commit và record root chưa được tạo, retry cùng policy mở
lại metadata ledger và cấp phần còn thiếu. Một record session đã hoàn tất
được mở lại sau khi đối chiếu exact request. Nếu đã có thư mục record dở dang
hoặc nội dung khác scope, Root giữ nguyên hiện trạng và dừng. Source hold,
disarm, cài đặt và publish metadata vẫn do các phase tương ứng thực hiện.

`sbk-edge-rauc-install-lab --install-config-generation <absolute-policy>`
chạy trong NOR LAB với `/etc/sbk-install-policy.json` version 4. Policy Root
`sbk.edge.rauc-config-install` version 1 dùng các mục `scope`, `installed_trust`,
`candidate`, `metadata`, `records` và `manager`. `scope` có `plan_path`,
`actor_id`, `trace_id` và `registry_revision` sau prepare. Trong `installed_trust`,
`current` và `fallback` là hai slot còn giữ trước install. `candidate` có
định dạng `installed-catalog <job> <bundle-sha256> <bytes>` và được đối chiếu
với manifest ký và bundle đã được RAUC kiểm. `metadata`, `records` và `manager`
dùng cùng các trường như [COW activation](config-branch-activation.md#đường-root-thực-tế-và-deadline).

Candidate reader kiểm các note fixed-health và Manager từ image đã xác minh.
Root giữ owner lock, mở lại metadata ledger và fixed-health session đã
reserve, kiểm đúng canonical plan và đo hai slot còn giữ. Trước disarm và
trước install dispatch, Root kiểm lại source hold, prepared receipt, reset
lineage, native boot và dung lượng đã reserve. Mỗi effect có deadline theo
bằng chứng còn sống. Root tiếp tục đọc kết quả và ghi receipt sau khi child
đã dừng, kể cả khi cửa sổ cấp quyền dispatch đã hết.

Nếu phải disarm, Parent lấy đúng NOR proposal từ child rồi bind install intent
với stamp sau disarm. Profile3 ghi disarm intent/receipt và install
intent/receipt qua cùng slot session. Lệnh generation legacy tiếp tục dùng
journal named và Bank. Trial có thể mở lại install intent trực tiếp từ slot,
đối chiếu SHA với `journal-binding`, rồi kiểm installed receipt bằng journal.
Mở lại một intent chưa có receipt chỉ cung cấp dữ liệu journal, chưa đủ quyền
activation. Các trường hợp bị gián đoạn cần reconcile theo durable evidence.

### Đường health foreground COW

`sbk-edge-rauc-health-owner-dispatch-v2-lab --serve-config-generation <absolute-policy>`
dùng policy Root `sbk.edge.qemu.health-owner` version 6 với `catalog`,
`identity` và `cow_job`. `cow_job` chứa `plan_path`, `metadata` và
`records`. Dùng lại canonical plan, các root và hai reservation ID của
installer. Lệnh yêu cầu Root, NOR LAB, owner lock đã provision và active
install metadata đã commit ở cả context lẫn selection. `--serve` tiếp tục
nhận version 1–5.

`--serve-config-target` dùng cùng policy version 6. Đây là entrypoint health
cho supervisor sau reboot trước source release. Nó thêm cổng phải đang chạy
đúng slot đích của install intent đã xác minh. Nếu đã boot lại vào source,
lệnh dừng trước recovery, admission và health effect. Luồng recovery health
của fallback vẫn dùng entrypoint generation đã có.

Health xác minh hai inode metadata theo ledger rồi mở session Profile3 với
`reserved_only`. Session này cung cấp install intent, install receipt và
activation receipt cho native generation reader. Health đối chiếu chúng với
boot hiện tại, NOR markers, toàn bộ image A/B và ELF health reader thực tế
trước khi ghi. Record store sống cùng health owner. Metadata locks được trả
sau khi đã chốt binding của session.

Inventory và state machine đọc chung logical journal từ thời điểm phục hồi
đến khi trả kết quả. Admission, intent, plan, receipt, outcome và last-good
dùng đúng slot của boot trong session. Trước khi cấp quyền NOR cho việc mới,
health kiểm lại floor và ba slot completion. Khi khởi động lại, exact
admission đã ghi có thể sync trên inode cũ dù mất floor. Recovery dùng
pre/postimage NOR và durable plan để ghi terminal vào slot đã reserve.
Owner giữ nguyên named staging xung đột và dừng để phục hồi có thẩm quyền.
Recovery qua boot khác vẫn đòi hardware, config và data context khớp
admission gốc, trừ trường hợp terminal lịch sử khi chạy luồng fallback bên
dưới.
Khi resume một health operation có outcome no-effect, event cũng đọc intent
và outcome qua logical view và giữ các version thực tế của record.

#### Health Profile3 ở slot nguồn

Health owner W `--serve-config-fallback` nhận policy version 6 và yêu cầu
boot hiện tại ở slot nguồn. Root ghép metadata đã commit, Profile3 journal,
ảnh thực của hai slot và boot/NOR. Nếu slot đích hết lượt trước khi được
confirm, activation readback phải chứng minh chính slot nguồn đã chạy.
Nếu slot đích từng được confirm, Root dùng fallback observation gắn với
last-good trước đó. Khi effect ở slot nguồn đã xảy ra và actor mở lại cùng
boot, durable health plan giữ preimage xác minh trial đã hết lượt.

Nếu kết quả health của slot đích còn dở lúc rollback, Root đo lại terminal
từ exact admission và durable plan của boot cũ. Mode fallback cho phép
digest config/data của slot nguồn khác boot cũ chỉ khi cùng hardware, đúng
install/activation, khác boot, và readback xác định được confirmation lịch
sử hoặc no-effect. Terminal chỉ thuộc boot cũ. Admission mới vẫn dựa trên
config/data mà Supervisor quan sát ở slot nguồn. Giữ giới hạn của Profile3,
format hiện hành và inode đã reserve. Xem
[Supervisor fallback](ota-supervisor-process.md#supervisor-cow-sau-rollback-về-slot-nguồn).

### Giới hạn health của Profile3 và reader checkpoint kế tiếp

Bốn admission vẫn chiếm đủ bốn boot sau khi cả bốn confirmation đã hoàn tất.
Regression `FourCompletedHealthBootsStillPreserveTheLegacyAdmissionLimit`
kiểm chuỗi last-good 1–4 qua reopen và từ chối admission thứ năm, giữ nguyên
payload/24 inode. Không thay layout hay tái sử dụng record immutable cũ.
[Reader health checkpoint](native-health-checkpoint.md) có format/version
riêng cho frontier đóng; hiện chưa bật writer, migration hoặc capability ELF.

### Phục hồi install và activation COW

`sbk-edge-rauc-trial-dispatch-v2-lab --recover-config-generation <absolute-policy>`
mở lại job trong NOR LAB với policy Root `sbk.edge.rauc-config-recovery`
version 1. Các trường `plan_path`, `metadata` và `records` giữ nguyên từ
policy reserve. Actor giữ cùng owner lock mà service installer và NOR writer
đã thừa hưởng. Nó kiểm ledger metadata và đọc trạng thái riêng của job.
Ba trạng thái là chưa publish metadata, đã publish context, và đã commit
cả context lẫn selection. Mở lại dùng `reserved_only` trên cùng Profile3
session. Recovery chạy độc lập với Manager, broker và các phase có quyền effect.

Nếu mọi slot còn nguyên trạng lúc cấp, kết quả là `reserved`. Nếu chỉ có
disarm intent, Root dựng lại đúng install plan từ policy installer đã pin,
inventory named, ảnh source/target đọc lại và dấu NOR sau disarm đã lưu.
Plan phải khớp cả SHA của disarm intent và journal binding. Recovery ghi
`disarm_unchanged` hoặc `disarmed` vào slot receipt. Nếu có install intent,
Root phân biệt toàn bộ candidate đã ghi, target giữ đúng ảnh cũ, và ảnh ghi
dở. Hai trường hợp đầu có thể ghi terminal vào inode đã cấp sau khi kiểm
boot, reader floor và kết quả đọc lại. Ảnh ghi dở trả `install_partial` với
mã thoát lỗi và giữ nguyên journal. Receipt install được phục hồi vẫn mang
cờ `recovered` và chưa đủ điều kiện để arm target.

Khi đã có activation intent, Root dùng boot/NOR và đủ hai hash ảnh để quan sát
kết quả. Readback đã activate cần cả metadata đã commit và dispatch witness
bền vững. Preimage chưa đổi và chưa có witness được báo theo boot hiện tại,
giữ nguyên marker slot. Nếu đã có witness, receipt được ghi trên inode
terminal ban đầu. Journal sai scope, có slot ghi dở, hoặc chỉ còn binding
mà thiếu disarm/install intent cần xử lý riêng và được giữ nguyên. Đường này
không cấp lại install/NOR grant, không tạo activation marker và không sửa
metadata. Gate hiện tại cho luồng tiến tiếp có hiệu lực như trước.

### Lịch sử Profile3 qua nhiều generation

Root dùng cùng container record store cho các job liên tiếp. Dưới global
owner lock, Root mở các reservation cũ theo ID và kiểm manifest, inode,
envelope cùng Profile3 binding. Reader ghép record theo thứ tự generation,
yêu cầu last-good đã hoàn tất cho mỗi generation giữ lại và kiểm lại chain
install/disarm/activation/health. Bản ghi cũ giữ ở inode ban đầu. Logical
journal chỉ ghi vào slot của job hiện tại và từ chối ghi trùng tên lịch sử.
Reservation thiếu, generation trùng, receipt còn dở hoặc fallback chưa xác
nhận làm luồng dừng để recovery giữ bằng chứng.

Reserve và installer dùng inventory đã ghép để tính generation tiếp theo
và đo last-good của source. Candidate reader nhận scope record store qua
descriptor đã seal. Nó tự mở lại các reservation cũ trong namespace của
mình và đối chiếu SHA inventory với request, rồi đo lại sau khi kiểm bundle.
Metadata publication, activation, recovery, health và release mở cùng
logical journal. Snapshot của lịch sử chỉ sống dưới global owner lock.

Giới hạn hiện tại vẫn là bốn reservation mặc định mỗi store và 128 entries
trong logical journal. Lượt này giữ history liền mạch. Rollover và GC theo
referenced slot cần contract riêng trước khi nâng lên môi trường sản phẩm.

### Kiểm kê reservation trước rollover

Root trial W `--inspect-config-retention <absolute-policy>` đọc policy
`sbk.edge.rauc-config-retention` version 1. `installed_trust`, `metadata`
và `records` dùng cấu trúc của policy reserve. Root xác minh signed pair,
boot và thiết bị của hai slot rồi giữ global journal lock để đọc cả hai
kho reservation. Event `config_retention_inventory` báo số entry và giới
hạn của từng kho, dung lượng khai báo khi reserve, slot còn được selection
tham chiếu và chuỗi journal đã xác minh. Dung lượng khai báo phục vụ tính
ngân sách, tương ứng với các slot ban đầu của manifest.

`new_reservation_blockers` báo quota metadata, record hoặc journal, metadata
lệch signed pair và các reservation/journal cần phục hồi. Thư mục thiếu
manifest, record hỏng, stage `.next` và journal dở tiếp tục chiếm quota.
Policy có thể thêm `manager_startup` trỏ vào file startup Root-owned của
Manager `run-config-cow`. Khi bật, event version 2 thêm `manager_registry`
và `manager_reclamation_blockers`. Root pin registry của Manager trong
maintenance, đối chiếu với selection của boot hiện hành và lấy dấu vết
source hold, reset barrier cùng các metadata reservation có quan hệ. Root
trả `manager_registry_busy` nếu owner khác vẫn giữ khóa. Bỏ trường này giữ
đầu ra version 1. Xem
[kiểm hold/reset](config-source-maintenance.md#đối-chiếu-registry-manager-trước-rollover).

Event thuộc luồng chẩn đoán chỉ đọc. Rollover còn cần commit checkpoint
lineage với reader floor tương ứng. Khi kiểm signed pair, Root mở archive
retained dưới lock đã có qua `StagingAccess::inspect`. Mode này kiểm đúng
identity và SHA mà không tạo lock, sửa archive hoặc fsync. Nếu owner khác
giữ lock hoặc thiếu lock, Root từ chối đo cặp.
[Contract staging](ota-artifact-staging.md#mở-archive-để-kiểm-kê-retention).

Với installed-trust v2, event version 3 thêm `installed_archive_inventory`.
Root giữ lock của từng `record_root` và `retained_stage_root`, kể cả khi hai
slot chia sẻ một `record_root`. Inventory nêu quota thực tế của từng slot,
inode của thư mục, lock, reference và artifact, cùng generation, manifest,
install operation/job và bundle job/SHA/bytes khi đọc được. Reference cuối,
draft và draft tạm được giữ riêng. Reference đang được chọn phải khớp context
và đúng signed pair đã đo. Archive lịch sử khớp toàn bộ hash, chữ ký và
manifest được ghi `verified`. Metadata job và record reservation nối theo
đúng slot, generation, manifest, operation và job.

Draft, archive bận, entry lạ hoặc cặp thiếu một vế hiện thành blocker hoặc
được giữ vì cần phục hồi. `checkpoint_required` giữ archive có proof nhưng
chưa có quyết định checkpoint. Root đối chiếu lại snapshot, các pin và NOR
trước khi trả event. `reclamation_authority` luôn là `false`.

Native Debug trên Ubuntu VMware đạt 54 ca release files, 26 ca staging, bảy
ca reserve/retention, một host installer contract và bốn ca activation. Ca
inventory xác minh lineage của archive đang dùng và archive lịch sử, trạng
thái draft/bận/mồ côi, cùng việc từ chối reference bị đổi inode dù bytes giống
nhau. Một ca loop ext4 kiểm proof được pin sau khi tạo namespace và giữ hiệu
lực khi gỡ rồi mở lại view. [Checkpoint](../../build/evidence/native-installed-retention-inventory-v2/report.json).

Ubuntu VMware đạt 122/122 ca journal, 34/34 record store và 2/2 actor
contracts, không skip. Đã kiểm boot hết quota, vòng mở lại, duplicate,
extent bị mất, reader declaration và phục hồi khi mất headroom. Xem
[SESSION](../../SESSION.md) để đối chiếu source và báo cáo. Mount ext4 đầy
qua kernel, boot/NOR thật và broker/Manager foreground còn phải nghiệm thu.

## Checkpoint

Evidence `build/evidence/root-journal-slots/`, giữ attempts và baseline ELF
trước overwrite. Native1 compile failure do hai EXPECT_THROW cùng dòng;
native2 đã đạt346 journal+34store và UID12mapped+34store. Native3 (trước tối
ưu snapshot) đạt352+34, UID18+34/no skip: build3steps67,001s; XML65,454/2,200s,
UID21,358/2,154s.831observed sources giữ SHA, không là full dependency closure.
Native4 đạt354journal+34store, UID20mapped+34store/no skip;3steps68,591s,
XML38,070/1,111s, UID10,893/1,114s.831observed source inputs giữ SHA. Snapshot
read-count regression đã xanh; luồng install→last-good của named test
1,704s trên host lần đo này (không suy timing board/QEMU). Native cache
960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a;
journal ELF8f2b4304502e0090aa52f5dfccb880f18efae5182ebf8c2501984d0d5168e1b5;
store ELFe90f341787964ae5f6c8359b65dac4b4b3e414a0d74a002593a81899cc1e3abf.
Native runner cc23f6f1b9c63384ab2f1311c69274ba5c41da8f9a02bcb9d5743d56e0cd7e7b
được giữ nguyên tại native-checkpoint-runner.py trước khi chọn filter ASan.

ASan1 terminal exit0:261journal/health capacity/preinstall (gồm20mapped) và
34store đạt, không skip hoặc ASan/UBSan/LSan diagnostic.25steps229,246s;
XML105,496/1,794s.831observed inputs unchanged;4actual TUs có
-fsanitize=address,undefined, leak detection/halt-on-error bật. Không nhận
kiểm4TUs là full external dependency closure. ASan cache
9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9;
journal ELF718678b9ac9334a75e30b937c5b474c9626e5b61cba85c421c84957d84f293f2;
store ELFdc4914d9ebce9cfac5ca5d4aab7c52a10614b387798fd02059bb918df3ed3d1f.
Runner908130c76fd12b920f4288f945d741b9f0814ffcfb74a31fdb694c23cc8b19e5.
Lý do kiểm sanitizer là mới có inner framing và FD/session lifetime boundary,
không full matrix. C8.882.335.744→8.911.921.152B trong wrapper; floor6GiB và
growth1GiB không bị kích hoạt. Không còn build/test handle cần poll. Chưa
ARM/QEMU/newCI/Git cho adapter; source seal R2 trước component này không được
tái dùng làm pass. Store34 là subset của388native, UID và ASan là rerun; không
cộng các môi trường thành số test distinct.

### Reader cho checkpoint lineage

Root LAB có thể khai báo `lineage_checkpoint` trong policy kiểm kê v2. Giá
trị là root riêng đã provision với `owner.lock`. Event kiểm kê version 4 đọc
head `active.json` version 1 dưới cùng owner và chỉ mở bank `lineage-a.json`
hoặc `lineage-b.json` mà head trỏ tới. Thiếu head báo `unpublished`.
Reader kiểm revision, checksum, inode, canonical bytes và giới hạn 512 KiB
cùng 48 witness. Bank còn lại và `active.next` có thể chứa lần ghi dở.

Payload version 1 chứa committed context, selection, chuỗi xác nhận của
generation ngay trước suffix và SHA của last-good cuối. Reader kiểm lại
disarm, install, activation, các revision last-good và health qua verifier
journal hiện có. Reader đối chiếu generation/job, phiên bản metadata và reset
epoch với context hiện hành. Replay bắt đầu ở generation ngay sau checkpoint
và nối đúng SHA last-good, NOR và hai raw image SHA của predecessor. Đường đọc
Profile3 hiện hành tiếp tục bắt đầu ở generation 1 nếu không có checkpoint
active.

Mapped journal và kiểm kê dùng chung boundary đã xác minh. Với payload
v1, reader chấp nhận khi toàn bộ prefix còn đủ và khớp từng witness cùng
last-good cuối, hoặc khi toàn bộ prefix đã vắng mặt. Với payload v2, reader
dùng danh sách thu hồi đã commit. Reservation còn trên đĩa trong prefix
phải khớp generation, job, reservation ID, inode và SHA nội dung. Từng
reservation trong danh sách có thể vắng mặt. Reservation ngoài danh sách
hoặc đã bị thay làm replay dừng. SHA kiểm kê ràng buộc digest của checkpoint
và các record suffix. Reservation còn trên đĩa tiếp tục tính vào quota.

`--inspect-config-retention` chỉ dùng checkpoint khi khớp context và selection
đã commit. Event v4 có `journal_replay_verified` cho kết quả replay và
`lineage_checkpoint_metadata` trong danh sách blocker nếu metadata lệch.

Các policy reservation, installer, activation, recovery, branch release và
health owner Profile3 đọc tùy chọn `records.lineage_checkpoint`. Giá trị là
đường dẫn tuyệt đối tới root checkpoint dùng chung. Policy kiểm kê chấp nhận
thêm tên cũ `lineage_checkpoint` ở cấp ngoài. Khi có cả hai trường, chúng phải
chỉ cùng đường dẫn. Child đo candidate nhận scope `records` và `metadata` qua
descriptor do tiến trình cha seal, tự xác minh checkpoint và trả lại SHA kiểm kê ràng
buộc với yêu cầu của parent. Installer đối chiếu lại SHA checkpoint trước
khi chuẩn bị ghi slot.

Khi activation hoặc recovery mở lại job đang ở pha `context_published`,
Root xác minh ledger và inode của job đã reserve. Context mới phải khớp đúng
target trong ledger. Reader dùng giá trị target từ selection hiện còn commit
để đối chiếu context trước cập nhật và giữ đúng reset epoch/generation.
Pha này chỉ mở đường đọc replay. Grant activation vẫn phụ thuộc contract
metadata và boot của activation guard.

ELF health owner Profile3 hiện khai báo `sbk.edge.qemu.lineage-checkpoint:2`
trong PT_NOTE và đọc được payload v1. Helper khai báo note v1 chỉ đọc được
payload v1. Candidate, activation, recovery, health và branch release yêu
cầu cả hai reader thực hỗ trợ phiên bản payload đang active cùng Profile3.
Parser xác minh toàn bộ ELF theo hash metadata và từ chối note trùng.
Tính tương thích của policy trên hai slot cần được đo ở mốc signed boot.

Ubuntu VMware Debug đạt 38 ca journal và một host contract RAUC. Ca mới
kiểm predecessor generation 5 và replay generation 6, từ chối sai digest,
ảnh sai, thiếu health receipt, reset mới và inode thay dù giữ nguyên bytes.
Việc đọc head bỏ qua bank chưa được chọn. Hai hồi quy atomic link dùng
scratch ext4 do Root sở hữu với `CAP_DAC_READ_SEARCH` trong sandbox.
[Checkpoint](../../build/evidence/native-cow-lineage-checkpoint-reader/report.json).

Mốc replay mapped trên Ubuntu VMware đạt 39 ca journal và bốn nhóm contract
RAUC. Ca mới mở lại generation 2 qua Profile3 khi generation 1 còn đủ hoặc
đã được chuyển khỏi kho fixture. Ca này xác minh cùng SHA kiểm kê trong hai
trường hợp, giữ quota vật lý khi prefix còn trên đĩa, và từ chối prefix thiếu,
last-good sai SHA hoặc suffix mở bằng reader không có checkpoint.
[Checkpoint replay mapped](../../build/evidence/native-cow-lineage-mapped-replay/report.json).

Mốc nối policy Root đạt 43 ca native và bốn nhóm contract RAUC. Ca recovery
xác minh context đã publish, selection cũ và đúng ledger. Ca ELF xác minh
note chỉ có hiệu lực cùng Profile3, từ chối note trùng và đọc được note sau
`strip`. Các ca host chạy trong Ubuntu VMware và dùng fixture ext4.
[Checkpoint policy Root](../../build/evidence/native-cow-lineage-root-owners/report.json).

### Ghi bank và commit head

Writer LAB nhận payload canonical và head mà caller đã xác minh. Dưới lock
của checkpoint root, writer so sánh head, yêu cầu đúng revision kế tiếp,
digest predecessor và generation tăng. Nâng từ v1 lên v2 có thể giữ nguyên
generation khi đủ prefix vật lý và witness giữ nguyên. Writer ghi bank chưa active, sync
tệp và thư mục rồi đọc lại. Writer stage `active.next`, kiểm inode cùng bytes
của head cũ và bank mới, rồi đổi tên vào `active.json` và sync thư mục. Đọc
lại head và bank sau commit kiểm cả inode đã stage lẫn digest.

Trước khi đổi tên head, lần mở lại vẫn chọn bank cũ. Sau khi head được đổi tên,
retry cùng payload và predecessor xác minh phiên bản đã chọn rồi sync lại.
`prepare_capacity` cấp trước 512 KiB cho bank chưa active và 1 KiB cho
`active.next`, dưới khóa checkpoint. File và thư mục được sync trước khi
trả kết quả. File đã cấp đủ block được giữ nguyên khi chuẩn bị lại.
`publish` kiểm cả hai inode và phạm vi block vật lý bằng FIEMAP trước lần
ghi đầu tiên. Nó ghi trên inode đã cấp, thu ngắn tới đúng số byte canonical,
rồi xác minh lại trước khi đổi tên head. Lần mở lại sau khi một file đã thu
ngắn chỉ tiếp tục với payload có cùng bytes. Nếu capacity mất hoặc bị thay
trong lúc ghi, head hiện hành vẫn được giữ. Head giữ định dạng v1. Bank
được chọn có thể dùng payload v1 hoặc v2 với cùng giới hạn 512 KiB.

Root maintenance gọi writer qua `--prepare-config-checkpoint` và
`--publish-config-checkpoint`. Hai lệnh dùng policy retention với
`lineage_checkpoint` dạng object gồm `root`, `proposal_sha256` và đúng hai
`boot_policies`. Mỗi entry ghi `slot` và đường dẫn `policy` của health owner
Profile3 sẽ dùng khi slot tương ứng boot. `root` phải khớp
`records.lineage_checkpoint`. `proposal_sha256` ràng buộc payload đã đo ở
preview. Mode kiểm kê tiếp tục chấp nhận đường dẫn cũ và đọc được policy
maintenance để xem evidence.

Maintenance đọc lại registry, metadata và hai signed archive, xác minh
last-good với slot đang chạy và đo SHA hai thiết bị. Hai ELF phải có note
checkpoint và đọc được journal hiện có. Cả hai health policy phải chỉ cùng
root checkpoint, metadata và reservation của generation đã xác nhận gần
nhất. Writer kiểm lại các pin này sau khi stage head và trước khi đổi tên.
Sau commit, Root mở lại mapped journal dưới cùng khóa checkpoint và xác
minh last-good giữ nguyên. Retry cùng digest xác nhận head đã commit.

Bank v2 lưu boundary trước đó, các cặp ledger/record liên tiếp mà checkpoint
cho phép thu hồi, cùng manifest, inode và digest của signed archive tương
ứng. Root đối chiếu danh sách với inventory ngay trước khi đổi head. Bank
v2 tiếp theo chỉ được commit sau khi tập thu hồi trước đã hoàn tất. Hai
lệnh chuẩn bị và publish tạo bằng chứng bền vững. Record store tách
reservation đã commit sang tên `.retiring`, tiếp tục thu hồi trên cùng
inode và giữ quota khi tên đó còn tồn tại.
[Vòng đời record reservation](root-job-record-store.md#vòng-đời-thu-hồi-record-reservation).

Root dispatch-v2 LAB nhận `--reclaim-config-checkpoint <policy>` với cùng
policy maintenance. Lệnh yêu cầu SHA checkpoint v2 đã commit khớp chính
xác, hai slot đang giữ vẫn có boot policy và reader phù hợp, last-good
khớp NOR, Manager registry sạch hold/reset, và lịch sử còn giữ replay
được. Root thu hồi từng cặp record/ledger rồi đến archive/reference;
recovery chỉ chấp nhận trạng thái dở của những mục được checkpoint ghi
rõ. Trước khi trả kết quả, Root đọc lại tập còn giữ và journal dưới các
khóa ban đầu. Cấp reservation mới kiểm các mục trong tập thu hồi đã biến
mất và các thư mục archive/reference đã sync. Signed boot/NOR trên target
vẫn cần kiểm toàn luồng.

Checkpoint v2 thu hồi generation dương còn yêu cầu hai ELF Manager có
note `sbk.config.branch-registry:3`. Root kiểm journal/boot và giữ global
lease, rồi worker dưới UID Manager thu hồi các branch được chứng minh bởi
cùng checkpoint trước khi Root dọn record/ledger/archive. Root mở lại
registry và đối chiếu hai selection sau worker. Preflight reserve trong
Supervisor nhận Manager startup đã pin để kiểm quota registry và chờ thu
hồi xong trước khi tạo ledger mới. Candidate và activation kiểm note v3
khi một checkpoint v2 generation dương đang active.
[Manager registry](config-branch-manager.md#rollover-registry-v3).

Ubuntu VMware Debug qua 6 ca writer và replay. Fixture dừng tiến trình con
sau khi sync bank, stage head, đổi tên head và sync thư mục. Mở lại chọn đúng
revision ở từng mốc. Ca thay inode bank bằng cùng bytes dừng trước khi head
đổi. Ca retry xác nhận giữ cả bank cũ để đối chiếu.
[Checkpoint ghi head](../../build/evidence/native-cow-lineage-head-commit/report.json).

Mốc cấp trước trên Ubuntu VMware Debug qua 47 ca Root/journal, 55 ca
durable files và 36 ca Root job records. Fixture thay stage bằng tệp sparse
giữ nguyên size xác nhận bank chưa bị ghi. Khi cấp lại stage, commit giữ
inode của bank và của head stage. Ca durable files ép bộ cấp phát trả `ENOSPC`
sau khi đã reserve, rồi ghi hơn 64 KiB trên inode sẵn có. Dung lượng khi
filesystem thật đã đầy và sự cố mất điện thuộc mốc kiểm thử tiếp theo.
[Checkpoint cấp trước](../../build/evidence/native-cow-lineage-preallocated-capacity/report.json).

Mốc Root maintenance trên Ubuntu VMware Debug đạt 49 ca native và bốn nhóm
contract RAUC. Fixture chặn đổi head khi callback kiểm tra policy thất bại,
retry trên bank đã stage, rồi đọc head mới trong reader giữ cùng khóa. Ca
policy từ chối slot trùng, root checkpoint khác và reservation khác. Hai
lệnh maintenance được kiểm từ chối trên host thường. Signed boot/NOR là mốc
xác minh toàn luồng trên target.
[Checkpoint Root maintenance](../../build/evidence/native-cow-lineage-root-maintenance/report.json).

### Xác định generation cho checkpoint tiếp theo

Kiểm kê version 4 xuất `lineage_checkpoint.next` khi có cấu hình checkpoint.
Preview lấy generation ngay trước generation nhỏ hơn của hai slot đã giữ.
Pinned Manager registry, cặp archive và mapped journal phải khớp. Source
hold, reset barrier, stage dở hoặc reservation chưa xác minh làm preview
dừng. Chạm quota job hoặc archive vẫn cho phép preview nếu đủ bằng chứng.
Sau khi cả hai slot đã rời generation 0, Root có thể tạo checkpoint
generation 0 để lưu danh sách factory archive đã xác minh. Payload đó
không có witness journal và replay vẫn bắt đầu từ generation 1.

Payload thử chứa các record disarm, install, activation, last-good, health
và fallback của đúng generation được chọn. Install intent của cả hai slot
nằm trong suffix. Preview kiểm lại intent theo committed
context, chọn revision last-good cuối cùng và chạy cùng verifier với reader.
Kết quả gồm generation, revision, digest, số bytes, số witness và
`retirement`. `no_new_prefix` nghĩa là chưa có thêm scope đủ điều kiện.
`reclamation_pending` chỉ các mục đã được commit mà vẫn hiện diện.
`retention_unresolved` và `predecessor_unverified` chỉ các nhóm bằng chứng
còn thiếu trước khi có thể chuẩn bị checkpoint.

`next.retirement.reservations` ghép từng metadata ledger với record reservation theo
job và generation. Hai kho cung cấp inode container, khóa và manifest đã
đo. SHA manifest của record bind toàn bộ slot inode; SHA nội dung record
bind cả thứ tự, trạng thái unused và các envelope đã ghi. Metadata ledger
kiểm inode manifest trước và sau khi đọc. Scope của hai slot đang giữ và
reservation pending vẫn thuộc tập phải bảo toàn. Root đo lại các binding
trước khi publish. `next.retirement.archives` giữ SHA và kích thước bundle,
SHA reference, inode của các kho, khóa, reference, thư mục archive và bundle.
Archive phải được xác minh chữ ký và không thuộc slot đang được giữ.

Ubuntu VMware Debug đạt 49 ca Root/journal, 47 ca metadata và 37 ca Root
job records cho mốc binding. [Báo cáo](../../build/evidence/native-cow-lineage-retirement-bindings/report.json).

Mốc payload v2 trên Ubuntu VMware Debug đạt 52 ca Root/journal, 37 ca Root
job records và bốn nhóm contract RAUC gồm 13 ca. Fixture xác minh kho
archive đầy vẫn lập được checkpoint cho factory archive sau khi cả hai
slot đã tiến, đọc lại khi prefix chỉ còn một phần và chặn tệp cùng nội dung
trên inode khác. Ca ELF xác minh floor v1/v2. Việc thu hồi vật lý và signed
boot/NOR vẫn còn mở.
[Báo cáo payload v2](../../build/evidence/native-cow-lineage-retirement-v2/report.json).

Mốc thu hồi record trên Ubuntu VMware Debug đạt 52 ca Root/journal và 40
ca Root job records. Fixture dừng tiến trình sau năm thao tác namespace
trên ext4, mở lại journal, giữ quota khi thư mục còn tách dở và cấp được
reservation mới sau khi Root xác nhận đã thu hồi. Các hồi quy từ chối
tệp cùng bytes trên inode khác và khóa bị thay giữa hai lần đo.
[Báo cáo thu hồi record](../../build/evidence/native-cow-lineage-record-reclamation/report.json).

Mốc lệnh thu hồi Root LAB trên Ubuntu VMware Debug đạt 170 ca native và
13 ca contract RAUC. Fixture kiểm tiếp tục thu hồi record, metadata,
staging và cặp archive/reference ở từng mốc, giữ nguyên slot, metadata
và archive ngoài tập thu hồi. Contract kiểm lệnh mới bị từ chối bên
ngoài boot LAB. Chạy trọn lệnh với signed boot/NOR, vượt quota và
confirm/rollback A/B là mốc target tiếp theo.
[Báo cáo lệnh thu hồi](../../build/evidence/native-cow-lineage-maintenance-reclamation/report.json).

Ubuntu VMware Debug qua 7 ca preview, writer và replay. Ca preview giữ slot
generation 6 và 7, chọn predecessor generation 5, từ chối install intent
bị thay và health receipt bị thiếu.
[Checkpoint preview](../../build/evidence/native-cow-lineage-retention-preview/report.json).

Lượt tích hợp native trên snapshot mới nhất đạt 46 ca và bốn nhóm contract
RAUC. Manifest xác minh 24 tệp nguồn và ghi hash sáu ELF đã build. Signed boot,
NOR và rollback là các gate kiểm thử target tiếp theo.
[Báo cáo tích hợp](../../build/evidence/native-cow-lineage-native-integration/report.json).

## Kiểm ASan/UBSan M6.2 trên VMware

Snapshot M6.2 ngày 05/12/2026 qua **527 ca ASan/UBSan khác nhau**. Nhóm
journal/reader 410 ca được chia hai shard 205/205. XML đối chiếu đúng tập ca
do executable liệt kê. Các nhóm còn lại gồm 46 ca publish metadata, 36 ca
Root job records, 24 ca registry và 11 ca Manager bootstrap. Ca hạ UID/GID
kiểm riêng trong sandbox với `CAP_SETUID` và `CAP_SETGID` trên VM. Năm binary
đều link `libasan` và `libubsan`. Các lượt được tính đạt không có skip, lỗi
hay diagnostic sanitizer.

Lượt đầu chạy non-root trên tmpfs và gặp lỗi fixture, gồm một chẩn đoán UBSan
khi helper của test tiếp tục dùng session sau lỗi tạo record. Lượt ext4 có
`CAP_DAC_READ_SEARCH` trong user namespace vẫn không thực hiện được
`linkat(AT_EMPTY_PATH)` ở journal. Hai shard đạt dùng cùng ELF đã kiểm SHA
và capability thực của VM trong sandbox source chỉ đọc, mạng cách ly. Đã
dọn các thư mục scratch. Xem [báo cáo](../../build/evidence/native-cow-sanitized-boundaries/verification.json)
và [manifest](../../build/evidence/native-cow-sanitized-boundaries/reports.sha256).
Kết quả là phần sanitizer native của checkpoint. Nghiệm thu signed boot/NOR
và rollback ARM64 vẫn còn mở.
