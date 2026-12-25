# Checkpoint health theo job — reader trước writer

Phạm vi M6.2 đã duyệt cho phép format health có version riêng, giữ reader cũ
và thêm reader trước writer. Native LAB đã có reader frontier/suffix, kho bank
bền vững và rolling health publisher nối với Journal hiện tại. Reader ELF
floor, Root I/O lease và handoff từ installation journal đã có kiểm thử native.
Ghép Root foreground và kiểm trên ảnh ký vẫn đang triển khai.

## Vấn đề và ranh giới tương thích

Profile3 có bốn boot, mỗi boot sáu inode health cố định. Hoàn tất receipt và
last-good không giải phóng admission của boot đó. Regression mới thực hiện
bốn confirmation hoàn chỉnh, mở lại sau từng boot, rồi kiểm admission thứ
năm bị từ chối mà payload và 24 inode cũ được giữ nguyên. Đây là giới hạn của
layout cũ, không phải giới hạn chấp nhận được cho vòng đời sản phẩm.

Không tăng hằng số bốn hoặc ghi đè record immutable của Profile3. Checkpoint
mới có format `sbk.edge.qemu.health-checkpoint`, version 1. Writer tiếp theo
cần profile storage riêng và reader floor thực của mọi slot còn tham chiếu.
Reader hiện tại không quảng bá capability đó, không cấp quyền ghi NOR và
không giải quyết giới hạn boot ở đường foreground đã phát hành.

## Nội dung và kiểm tra reader đã triển khai

Payload JSON canonical, newline cuối, tối đa 256 KiB, depth tối đa ba. Trường
chính: `format`, `version`, `revision` uint64, `generation`, `health_revision`,
`previous_sha256`, `install_sha256`, `last_good_sha256`, `witnesses`.
Head do storage owner cung cấp có revision và SHA-256 chính xác của payload;
không tự chọn bank từ một payload có checksum hợp lệ. Revision đầu có previous
rỗng, các revision sau có digest. Unknown field, duplicate key, encoding không
canonical, scope sai, size/depth hoặc witness không hợp lệ đều gây lỗi.

Một frontier đóng giữ đúng 11 witness, hoặc 12 nếu có fallback observation:

- Disarm intent/receipt, install intent/receipt và activation intent/receipt.
- Admission, health intent, durable plan, health receipt và last-good của một
  boot đã hoàn tất.
- Fallback observation của frontier khi có đổi slot.

Mỗi witness tối đa 64 KiB. Reader kiểm installation được caller pin, disarm
cho đúng install, activation đã activated, toàn bộ evidence của last-good,
plan đã hoàn tất và ràng buộc admission/boot/operation/native digest. Tập tên
phải đúng các role đó; không nhận thêm pending intent, no-effect, admission
khác hoặc witness lịch sử trong cùng frontier. Chúng thuộc suffix hoặc vùng
retention riêng, không được suy là có thể xóa chỉ vì không có trong payload.

`Verified` giữ snapshot bất biến và view evidence có lifetime theo snapshot.
`verify_successor` yêu cầu revision tăng một, previous checkpoint digest đúng,
cùng install/generation và đúng last-good kế tiếp. Đổi slot cần fallback
observation đầy đủ, đối chiếu evidence của checkpoint trước ở cả hai hướng.
Overflow revision bị chặn; last-good vẫn dùng uint32 của contract hiện hành.

Đây là kiểm tra nội dung của một frontier đã được Root commit. Reader không
tái dựng toàn bộ prefix đã rút gọn hoặc chứng minh boot/NOR hiện tại từ JSON.
Checkpoint đầu được chọn phải do Root kiểm từ prefix gốc hoàn chỉnh; checksum
do caller tự tạo không thay native authority. Mỗi checkpoint kế tiếp giữ
chuỗi thông qua head cũ và proof của boot vừa hoàn tất.

`initial_candidate` kiểm inventory/history của prefix gốc (kể cả lineage
checkpoint thế hệ trước nếu có), yêu cầu đúng installation và không còn pending
operation/admission của job. Kiểm mọi completed boot/admission của job: thiếu
admission, proof cũ sai intent hoặc boot/operation trùng đều bị từ chối. Sau đó
chỉ lấy frontier cuối cùng và kiểm lại nó.
Hàm này chỉ tạo candidate trong RAM; không chọn head, sửa tệp hoặc cho phép GC.
Ca native bốn confirmation dùng chính logical records của publisher để kiểm
candidate revision health4 và từ chối prefix thiếu receipt hoặc thêm admission
chưa hoàn tất. Native authority và lifetime của owner vẫn do caller giữ.
`capture_initial_candidate` đọc owner.lock thực, ghép logical records không
cho phép trùng tên và kiểm publisher owner/session trước và sau capture.

## Reader frontier cộng suffix

Đợt tiếp theo thêm `HealthCheckpointBoundary` bất biến do `Verified` tạo,
không có constructor public từ JSON. HistoryIndex, inventory, health plan và
generation source đọc frontier cộng suffix; đường legacy mặc định giữ nguyên.
Các witness của frontier phải có đúng byte và không được có bản vật lý trùng.
Revision sau phải nối đúng last-good trước; pending admission/intent/plan/
receipt hoặc fallback vẫn được báo pending. No-effect không nâng last-good.

`ReadOnlyView` giữ snapshot đã pin và descriptor của directory/owner.lock,
đọc suffix từ journal được bảo vệ, kiểm identity/mode/owner/lease và quota.
Mỗi admission/intent/role mới phải thuộc cùng session và đúng installation.
Plan/fallback của frontier đã commit không đòi lại prefix đã rút gọn; suffix
mới vẫn phải có predecessor/fallback proof đầy đủ. Source binding của cùng
boot fallback được giữ nguyên trước/sau cut. View từ chối mọi publish/capacity;
không phải backend reserve hay quyền ghi NOR. Thay namespace cần mở view mới.

Checkpoint suffix trên Ubuntu22.04 VMware/Noble đạt **427journal +30policy =
457ca**, không skip trong scope chọn. Thời gian61,036s và0,025s, gồm8ca suffix
mới: mở health4 không prefix, phase health5, no-effect, partial stage, mixed
proof khi pending, owner lock thay và fallback hai chiều. Hai ELF/64source đã
kiểm SHA trước/sau. Lượt user namespace gặp46lỗi atomic no-replace link và1ca
mount cần dedicated ext4 loop; cùng ELF kiểm lại với root capabilities thực
đạt, không hạ validation. Ca `RaucV2TargetView` không thuộc lượt đạt vì chưa có
mount fixture. Tmp/manifest chuyển đã dọn; giữ log của cả các lượt không đạt.
Xem [bằng chứng suffix](../../build/evidence/native-health-checkpoint-suffix/report.json).

Đây là đọc/recovery metadata qua file journal thật; checkpoint được fixture pin
trong RAM, chưa đọc/chọn hai bank bền vững. Chưa nối actor/ELF capability, chọn
head, reserve bank hoặc writer luân phiên; chưa có boot/NOR effect/board mới.
Batch này kiểm health kế tiếp trong cùng installation; suffix sang thế hệ
install kế tiếp và ghép health checkpoint với retirement/GC cần kiểm khi nối
resource owner. Không suy health revision5 là OTA job thứ5.

## Kho checkpoint bền vững riêng

`rauc_health_checkpoint_store.hpp` bổ sung storage writer cho frontier đóng.
Root được provision và lock trước; `Store::create` chỉ nhận namespace trống
ngoài owner.lock. Cấp năm file rồi commit binding: hai bank, head active,
head staging và binding. Binding version1 giữ root/lock và identity của mọi
inode, gồm inode của chính binding. Hai head được phép đổi vị trí trong đúng
cặp inode gốc. Không tự sửa root hoặc reservation còn dở.

Bank có capacity `256 KiB +80 byte`, ba file nhỏ4096byte. Frame gồm magic8byte,
length little-endian8byte, SHA-256 hex64byte, JSON và padding zero. Ghi đủ
capacity cố định qua `write_allocated_file`, giữ size/extent và không truncate.
Mọi lần mở/đọc/commit kiểm identity, size, permission, lock, allocation thực và
binding. Không cấp phát lại hoặc thay inode khi commit.

Commit yêu cầu expected head đúng, payload cùng install và successor hợp lệ.
Ghi/sync/readback inactive bank, ghi/sync/readback staging head, atomically
exchange hai tên head bằng Linux `RENAME_EXCHANGE`, rồi sync directory.
`DurableFiles::exchange_allocated_files` là API cộng thêm; backend khác mặc
định unsupported, không fallback sang hai rename. Primitive kiểm cả inode/
allocation trước và identity đổi chỗ sau syscall; lỗi sau exchange cần reopen.

Reader chỉ chọn `head.bin`, không chọn head staging có revision cao hơn.
Ngắt trước exchange giữ head cũ; sau exchange có thể thấy head mới, retry xác
nhận directory durability. Lỗi ghi/sync/exchange vô hiệu handle, giữ evidence.
Head zero là checkpoint chưa bind, không phải no-effect hoặc quyền bootstrap.
Candidate đầu bị ngắt giữ ở bank/stage để Root đối chiếu journal gốc; không tự
chọn nó. Mất head khi đã có dữ liệu ở bank thứ hai bị từ chối. Root owner vẫn
phải kiểm native/source/reset/reader proofs và journal trước khi commit/GC.

Native store R5 đạt8/8,2,279s. Có12commit/reopen giữ đúng6inode/extent, không
allocate/create/truncate sau reserve;8process exits tại4boundary cho first và
successor, partial write, directory ACK bị mất, stale head, bank/binding thay
inode, hole không repair, padding hỏng và lost head. Frontier từ disk đọc được
qua Journal/generation source. Durable exchange có3regression mới trong58ca
platform đã đạt. Dùng lại427journal pass theo fingerprint phần source legacy
và ELF durable không đổi: coverage493ca được ghép từR3/R5, không nhận một run
493ca. Bộ69source/2ELF xác minh; lỗi fixture compile/API owner.lock trước đó giữ
log. Source sync theo checksum giúp lượt sửa chỉ rebuild2steps thay vì chạm
mtime header không đổi. Tmp/manifest chuyển đã dọn, cache/evidence giữ lại.
Xem [bằng chứng store](../../build/evidence/native-health-checkpoint-store/report.json).

Ở checkpoint store riêng này chưa nối publisher health window, reader ELF floor hoặc foreground actor;
chưa bỏ giới hạn4boot của Profile3. Tài nguyên journal đang pending vẫn được
giữ ngoài checkpoint. Chưa kiểm sanitizer, power-cut, boot hoặc board đợt này.

## Publisher cửa sổ health

`rauc_health_window.hpp` thêm format `sbk.edge.native-health-window` version1:
revision/previous digest, install digest, optional checkpoint đã đóng, last_record
và suffix records. Tối đa1MiB encoded,40records/4096byte mỗi record và4session chưa rút
gọn. Giới hạn này là lượng công việc đồng thời được giữ, không phải tổng số
boot trong vòng đời. Mọi thay đổi commit qua cùng cơ chế hai bank/head exchange
ở `BasicStore<Model>`; magic bank/head/binding riêng nên không đọc lẫn store
frontier v1. Store frontier cũ giữ nguyên bytes và contract.
Hai window bank có capacity1MiB+80byte mỗi bank, hai head và binding4096byte;
namespace giữ đúng6entry kể cả owner.lock. Mỗi append ghi snapshot đầy đủ vào
bank inactive; chưa kiểm độ bền/chi phí write amplification trên storage target.

Khởi tạo chỉ giữ sáu proof disarm/install/activation đúng installation đã
activated, không dựng lại authority của install từ JSON. Reader boundary mới
cho phép trạng thái activated chưa có last-good và tiếp tục dùng HistoryIndex,
inventory, health plan và generation source. Khi đã có checkpoint, boundary
pin frontier đó. Journal vật lý chỉ có owner.lock; logical records từ window.
Publisher kiểm owner lease và store thực ở mọi lần đọc/ghi, không fallback
sang file named hay Profile3. Root caller vẫn chịu trách nhiệm actual native/
source/reset/reader proofs trước cấp hiệu lực hoặc triển khai format.

Append chỉ thêm đúng một record; record đã có phải trùng bytes. Receipt/no-effect
và last-good vẫn do Journal kiểm. Compaction đòi tất cả session đóng, latest
last-good mới hơn frontier, cùng install và predecessor hợp lệ. last_record
phải là đúng last-good mới; no-effect xuất hiện sau last-good vẫn chặn cut.
Record no-effect đã đóng có thể rút cùng boot health mới, không nâng last-good;
attempt còn giữ bị chặn replay. Sau khi retire, metadata không giữ boot-ID vô
hạn: native admission của Root vẫn phải chặn request/boot cũ, không dùng việc
record đã rút làm quyền cấp lại. Gate đó chưa tích hợp trong batch này.
Admission thiếu intent hoặc thiếu terminal vẫn chặn cut.
Compaction head đã commit được retry chỉ sync xác nhận; ngắt trước head exchange
vẫn giữ suffix hoàn chỉnh, sau exchange giữ frontier tương đương. Không thêm
inode/extent hoặc truncate trong những bước append/cut.

R5 đạt **10/10publisher,40,894s**. Có12lượt admission/intent/plan/receipt/last-good
qua Journal thật, reopen từ disk và compaction giữ11record (fallback12), cùng
6inode store và owner.lock journal. Không thêm allocation/create/truncate sau
reserve. Bốn process exit tại các điểm cut giữ journal result và retry đúng;
no-effect trước/sau checkpoint chỉ retire khi boot mới hoàn tất health. Fallback
hai chiều giữ boot binding qua disk cut. R3 đạt435journal/Store và58durable;
dùng lại theo fingerprint source/ELF không đổi, coverage503ca được ghép vớiR5.
70source/2ELF đối chiếu; lỗi compile template và pre-plan capacity trước đó có
log. R4 build2steps, tmp5run/3manifest đã dọn, giữ cache/evidence.
Xem [bằng chứng publisher](../../build/evidence/native-rolling-health-publisher/report.json).

Đây là publisher/storage LAB, chưa actual reader floor, policy/ELF declaration,
Root actor, OTA job, NOR effect, boot A/B hay board. Không tự chuyển job Profile3
đã phát hành sang window; giới hạn Profile3 giữ nguyên cho đến rollout có reader
thực của cả hai slot. Chưa sanitizer/full project matrix cho batch này.

## Reader floor và I/O lease của Root

Reader thêm note độc lập type `0x53424b57`, body exact
`sbk.edge.native-health-window:1;sbk.edge.qemu.health-checkpoint:1`. FileView chỉ
nhận khi cùng ELF đã có install reader, dispatch capacity và fixed-health;
hash/metadata/stamps phải khớp như trước. Version lạ không nâng capability,
duplicate note bị từ chối. Các note/ranges/metadata version1 cũ giữ nguyên.
NativeSource kiểm cả hai retained reader khi nhận publication window.

Frontend mới `sbk-edge-health-window-reader-lab --inspect-window <root> <intent>`
mở existing store, chỉ đọc state đã commit và xuất bounded summary, không
admission/effect/migration. ELF chứa codec thực và note mới; actor health cũ
không tự được gắn note. Frontend/fixture content floor chưa chứng minh slot
boot được hoặc mapping hai root tới signed image/boot hiện tại.

`rauc_health_window_owner::Lease` giữ cùng RootConfigPublisher/reservation,
RootJobRecordSession và RootJobBrokerLease thực, hai reader FileView và clock
của coordinator. Kiểm scope job/generation/release/reset, metadata đã commit,
record retention binding và broker connection. Guarded clock giữ nguyên sample,
deadline, suspend policy và cancellation của window ban đầu, không tạo lease
mới từ caller window. Mọi file-work check chặn khi resource chết; tại các cut
trước head exchange kiểm lại reader/metadata. Revocation do check lỗi là sticky.
Lease không copy/move vì guarded clock giữ con trỏ về chính lease; hai static
assert kiểm contract này khi compile. Publisher giữ shared lifetime của lease.

Publisher có constructor với I/O lease, hoặc nhãn `StorageOnlyLab::explicit_fixture`
cho test storage riêng. Không có implicit constructor bỏ qua scope. Lease này
chỉ cho storage I/O: không thay native boot/source-maintenance/health proof,
signature verification hay NOR grant. Các proof đó và rollout ảnh vẫn thuộc
global Root coordinator trước foreground enable.

Native R4 đạt8Root I/O,470reader/journal,30policy và4CLI contract; không skip
trong scope chọn. Sau sửa khóa copy/move, R5 incremental4steps và R6 đạt lại
**8/8Root I/O,5,303s**. Dùng lại504ca R4: các input khác giữ nguyên; header
owner chỉ thêm bốn khai báo delete, C++ ngoài fixture Root chỉ thêm hai static
assert; policy/actor ELF giữ nguyên hash. Coverage **512ca là ghép R4/R6**, không
phải một lượt chạy512ca trên source cuối. Bộ72source,2contract input và4ELF
đã đối chiếu trước/sau. RaucV2TargetView cần dedicated ext4 loop nên nằm ngoài
checkpoint, không tính skip thành pass.

Fixture dùng broker handshake với kernel credentials trong cùng tiến trình,
metadata/record roots thực và hai ELF frontend. Positive chạy Journal và exec
frontend chỉ đọc store đã commit. Ca âm gồm reader đổi/khôi phục không hồi
quyền, record store stop, peer mất, metadata/reset đổi, cancellation, deadline
và mất owner ở bank-synced trước exchange; active head giữ nguyên. Broker hạn
5s và I/O window gốc4s, không nới deadline để đạt test. R2 từng yêu cầu20s
vượt broker limit và tiếp tục sau setup helper thất bại; fixture đã sửa giới
hạn/guard và đo reader trước handshake. Log lỗi giữ riêng. Tmp6run và3manifest
chuyển tạm đã dọn; giữ Debug cache và evidence.
Xem [bằng chứng Root I/O](../../build/evidence/native-health-window-owner/report.json).

Đây chưa phải signed root mapping hoặc native boot/source/NOR authority,
chưa thử replay boot sau reclamation, foreground writer/migration Profile3,
OTA job, ARM/QEMU, board hoặc sanitizer. Reader mới ở frontend riêng; actor
cũ và cohort đã ký giữ nguyên note/bytes.

## Handoff từ journal activation sang kho đã reserve

Handoff `Publisher::bootstrap_reserved` chỉ nhận Store đã
reserve với head chưa bind, Root I/O lease đúng session và source publisher
đang giữ actual installation records. Không allocate/create/migrate trong
handoff. Kiểm toàn bộ history/inventory và sáu proof activation; health hiện
tại hoặc recovery đang chờ chặn bootstrap. Source được đo lại tại commit cuts;
head đã commit chỉ mở existing. Trạng thái activated đang chờ health lần đầu
được phép bind, còn admission hoặc health có sẵn của job phải được giữ lại.

R3 trên Ubuntu VMware đạt **521/521** ca được chọn, gồm 17 Root I/O và bootstrap,
470 reader/journal, 30 reader policy và 4 CLI contract. Chín ca mới dùng journal
Root mapped thật, giữ nguyên inode và activation records qua health/reopen,
từ chối session khác dù byte giống nhau, thiếu activation terminal, admission
có sẵn và mất owner sau sync bank. Bốn điểm ngắt commit đầu dùng exception và
reopen, phân biệt head chưa chọn với head đã commit. Kiểm 72 nguồn C++, hai
đầu vào contract và bốn ELF trước/sau. Tmp của ba lượt và hai manifest chuyển
đã dọn. [Báo cáo bootstrap](../../build/evidence/native-health-window-bootstrap/report.json).

## Reader phục hồi của actor Root

Target `sbk-edge-rauc-health-owner-window-lab` hỗ trợ
`--inspect-config-window <policy>`. Policy Root dùng
`sbk.edge.qemu.health-window-owner` version 1 với `catalog`, `plan_path`,
`metadata`, `records`, `installed_trust` và `health_window_root`. Chế độ này
đòi installed trust v2, khóa journal đã provision và head đã commit. View
đọc lại sáu activation records từ Root record session và đối chiếu từng byte
trước khi trình window cho `NativeSource`. Các thao tác publish, cấp capacity
và compact bị từ chối qua view. Không chọn bank chưa có active head.

NativeSource đo boot/NOR, raw image và hai reader ELF trên slot. Actor kiểm
chữ ký archive và file của hai ảnh, đối chiếu block device của cả hai image
với boot policy, kiểm executable hiện hành theo signed reference và kiểm lại
startup, Root metadata cùng journal trước khi trả summary. Actor cũ giữ các
mode đã phát hành. Mode mới chỉ đọc và chưa được điều phối ở luồng xác nhận
health của Supervisor.

R2 build 9 bước. R3 đạt **526/526** ca chọn gồm 18 Root I/O/bootstrap,
470 reader/journal, 30 reader policy và 8 CLI contract cho hai actor. Ca mới
reopen last-good, từ chối activation record đổi và từ chối các thao tác ghi.
Contract đo note của ELF đã strip và chạy ca từ chối ngoài LAB. Đối chiếu 74
nguồn, hai contract input, năm ELF. R1 chặn source mirror cũ trước build và
đã sửa danh sách đồng bộ. Tmp ba lượt và hai manifest chuyển đã dọn.
Ca dương qua boot ký vẫn là tiêu chí kiểm riêng.
[Báo cáo reader phục hồi](../../build/evidence/native-health-window-recovery/report.json).

## Reserve kho trước effect của installer

Policy của Root installer nhận tùy chọn `records.health_window_root` là root
riêng đã provision. Candidate preflight đọc ELF trên source và ảnh ứng viên
đã xác minh. Cả hai phải có note window. Installer kiểm lại đường dẫn đã dùng
trong preflight và yêu cầu installed trust v2.

Reserve chạy trong callback bind journal sau khi Root xác minh đề xuất disarm
và có install intent cuối cùng. Việc giữ đủ bank/head và binding theo intent
này hoàn tất trước khi công bố disarm intent hoặc cấp quyền effect. Root giữ
store lock và kiểm lại inventory, inode, extent cùng trạng thái trắng ở các
lần kiểm effect. Retry chỉ mở lại kho trắng có binding khớp toàn bộ intent.
Bank đã ghi hoặc head đã chọn thuộc đường phục hồi. Profile3 vẫn xử lý health
hiện hành. Kho được reserve chưa được dùng để xác nhận boot.

R1 build 13 bước. R2 đạt **84/84** ca chọn gồm 45 storage, Root và reservation,
30 policy và 9 CLI contract. Ca mới kiểm retry giữ inode và allocation, từ
chối NOR digest khác và không nhận lại staged bank làm kho trắng. Bảy ELF,
76 nguồn và ba đầu vào contract đã đối chiếu. Tmp hai lượt và manifest chuyển
trên VM và Windows đã dọn. Ca dương từ signed bundle qua disarm chưa chạy.
[Báo cáo reserve trước effect](../../build/evidence/native-health-window-reservation/report.json).

## Source release đọc last-good đã commit

Khi Root release policy có `records.health_window_root`, quá trình chuẩn bị
release mở store chỉ đọc với intent của job, đối chiếu sáu activation records
và giữ hai reader ELF từ các mount slot chỉ đọc. Proof kiểm lại các reader và
activation bytes sát lúc sử dụng. Head phải đã commit, window phải đóng và
last-good phải khớp actual boot, slot, image hash và NOR. Nhánh fallback vẫn
đòi exhaustion và handoff đúng boot/generation/operation. Có admission mới
đang chờ thì chặn release ngay cả khi còn last-good của boot trước. Release
thiếu cấu hình window tiếp tục dùng layout Profile3.

R1 build tám bước. R2 đạt **84/84** ca chọn gồm 45 release/Root/bootstrap,
30 policy và 9 CLI contract. Regression mới ghi record hợp lệ, compact, mở
lại chỉ đọc và kiểm last-good cho cả target và fallback. Admission mới chặn
release và sáu activation records ở kho gốc giữ nguyên. Đối chiếu 76 nguồn,
ba contract input và bảy ELF. Tmp hai lượt và manifest chuyển đã dọn trên
hai máy. Phần cấp quyền release sau signed boot chưa có kết quả thực thi.
[Báo cáo source release](../../build/evidence/native-health-window-source-release/report.json).

## Actor Root khởi tạo head sau boot

Target window nhận `--bootstrap-config-window <policy>`. Mode dùng cùng policy
và bằng chứng của reader phục hồi, yêu cầu path trùng `records.health_window_root`
của installer và chỉ mở store đã reserve. Boot hiện tại phải là target hoặc
fallback đã được xác minh. Actor giữ khóa Root, kiểm metadata đã commit và
sáu activation records, đo hai reader, ảnh ký, startup và boot trước khi cấp
scope I/O trong cùng process. Scope này chỉ dùng cho commit head đầu tiên.
`publish`, kiểm capacity cho health và `compact` đều từ chối scope bootstrap.

Thời hạn lấy giá trị nhỏ nhất từ operation gốc, boot proof và signed pair.
Đọc lại metadata committed dưới khóa Root dùng các inode đã có và tránh bước
kiểm free floor dành cho reservation mới. Đổi boot/slot, metadata, reader hoặc
policy chặn checkpoint tiếp theo của commit. Nếu head đã commit, dùng mode
inspect. Nếu head chưa commit, chỉ dựng lại candidate từ activation ledger đã
xác minh. Mode này chưa được điều phối trong `confirm_cow_boot` của Supervisor.

R1 build 13 bước, review chuyển dùng metadata committed không phụ thuộc free
floor, R2 build 10 bước. R3 đạt **84/84** ca chọn gồm 45 Root/release/bootstrap,
30 policy và 9 CLI contract. CLI xác nhận mode mới bị chặn ngoài ARM64 LAB.
Đối chiếu 76 nguồn, ba contract input và bảy ELF. Tmp ba lượt và manifest
chuyển đã dọn trên hai máy. Ca dương actor qua boot ký và thời gian commit
trong cửa sổ bằng chứng của target chưa được đo.
[Báo cáo bootstrap Root](../../build/evidence/native-health-window-native-bootstrap/report.json).

## Rolling health trong luồng xác nhận boot của Supervisor

Policy `sbk.edge.qemu.health-window-owner` version 2 thêm `identity` vào các
field của policy khởi tạo. Supervisor đối chiếu đường dẫn `health_window_root`
với reservation, rồi chọn `--serve-config-window-target` hoặc
`--serve-config-window-fallback`. Khi có source release, hai policy phải dùng
cùng metadata, records và installed trust. Policy Profile3 version 6 tiếp tục
dùng actor hiện có và từ chối reservation khai báo kho rolling.

Actor dùng cùng khóa Root cho đo ảnh ký, hai reader trên mount chỉ đọc, mở
head và chạy phiên xác nhận. Với head chưa commit, actor kiểm boot, khởi tạo
từ activation records bằng scope bootstrap, rồi đối chiếu lại generation và
boot binding trước khi chuyển journal sang window. Với head đã commit, actor
mở lại view từ disk. Phần ghi kiểm lại metadata đã commit, activation records,
reader, policy, boot và slot devices dưới hạn của thao tác. Scope khởi động
dùng hạn đã cấp lúc mở actor. Confirm dùng deadline gốc của Main thu hẹp theo
health proof. Nếu hết hạn sau effect thì đường recovery phải đối chiếu NOR và
plan để ghi receipt/last-good. Hết hạn không cấp quyền dispatch lại.

Compaction chạy ở startup sau recovery và trước admission mới, chỉ khi journal
đã đóng và record cuối là last-good. Nếu còn admission hoặc recovery chờ xử
lý, giữ bằng chứng đó. Ca dương boot A/B ký và timing target còn chờ
nghiệm thu.

R2 build 10 bước. R3 đạt bốn ca điều phối Supervisor và phát hiện fixture
recovery dùng thời hạn thật 500 ms cho nhiều lượt ghi. R4 chuyển fixture sang
đồng hồ điều khiển và actor dùng hạn khởi động đã cấp. Hạn confirm giữ nguyên.
R5 đạt **89/89** ca chọn gồm 46 Root/release/bootstrap, 30 reader policy,
9 CLI contract và 4 ca Supervisor với actor mô phỏng. Ca mới kiểm hết hạn sau
khi ghi plan, phục hồi receipt/last-good từ quan sát, hủy compaction trước
exchange và mở lại đúng head. Đối chiếu 76 nguồn, 5 contract input và 7 ELF.
Đã dọn tmp và manifest chuyển trên Windows và VM, giữ log R3/R5.
[Báo cáo foreground](../../build/evidence/native-health-window-foreground/report.json).

Khi khởi tạo head đầu tiên, Root actor tách prepare và exchange. Prepare chỉ
ghi và đọc lại bank cùng staged head trên inode đã reserve. Nó dùng tối đa 5
giây dưới operation startup gốc 30 giây. Actor vẫn giữ các khóa Root và store,
kiểm source, record binding, metadata/reset, readers, boot/device và archive
trong quá trình prepare. Active head tiếp tục zero. Handle private của store
giữ exact body, digest, inode và preimage. Handle bị tiêu thụ ở lần thử exchange.

Sau prepare, actor đo fresh signed pair, startup và native boot một lần. Nó
so lại slot mapping, installed references, activation bytes, retention,
checkpoint identities, metadata, reader và policy. Exchange kiểm lại exact
bank/staged head, active head zero, inode/extent và dùng hạn nhỏ nhất của boot,
signed pair và startup gốc. SIGINT/SIGTERM thu hồi quyền đang chạy trước
handoff sang foreground. Sau exchange, hoàn tất sync và đọc lại dưới operation
startup. Nếu kết quả chưa rõ, lần mở lại đọc active head để phân giải. Pending
bank/head-stage chỉ được chuẩn bị lại từ nguồn đã xác minh. Format và đường
append/compaction giữ nguyên. [Kế hoạch và điều kiện kiểm](rl09-health-bootstrap-commit-plan.md).

## Rolling last-good cho job OTA kế tiếp

Policy Root có thể khai báo `records.retained_health_windows` là object từ ID
reservation cũ tới đường dẫn tuyệt đối của kho rolling tương ứng. Các đường
dẫn phải phân biệt với nhau, với record store, lineage checkpoint và kho của
job hiện tại. Thiếu binding của một job rolling, trỏ vào reservation đã retire
hoặc khai báo song song legacy health cho cùng job sẽ làm việc mở history thất
bại. Policy không khai báo kho rolling tiếp tục đọc các job Profile3 cũ.

`Retained` đối chiếu sáu record bất biến của disarm, install và activation với
session gốc. Nó giữ khóa window, kiểm head đã commit có last-good hợp lệ và
không còn attempt chờ xử lý. Nếu head còn suffix đã đóng, reader trích
frontier từ bản đang được chọn và giữ nguyên bank/head trên disk. Preflight,
journal cài đặt, activation và recovery nhận frontier qua reader inventory.
Preflight candidate và actor health yêu cầu reader window ở cả hai slot khi
history đã có frontier rolling. Intent disarm của job kế phải khớp digest
last-good và quan sát boot/NOR của predecessor.

R2 build incremental năm bước, gồm actor activation/retention v2. R3 đạt
90/90 ca native trên Ubuntu VMware, gồm 47 Root, 30 reader policy, 9 CLI và
4 ca Supervisor. Ca hồi quy dùng hai reservation trên ext4 cách ly, mở lại
rolling last-good revision 2, từ chối digest sai và hoàn tất install journal
cho job 2 bằng readback fixture. Head của job 1 giữ nguyên bytes. Đã đối
chiếu 76 nguồn, 5 contract input, 8 ELF và dọn tệp tạm hai máy.
[Báo cáo native](../../build/evidence/native-health-window-retained/report.json).

## Reader lineage v3 cho rolling predecessor

Lineage v3 dùng cùng head/bank và phạm vi retirement của v2, cùng với field
`health_checkpoint` chứa canonical bytes của một frontier rolling đã đóng.
Frontier thay thế object `witnesses` kiểu cũ. Reader kiểm SHA của bank theo
head, kiểm riêng envelope health, đủ disarm/install/activation/admission/plan/
receipt/last-good, đúng generation và digest last-good của lineage. Cả hai
slot trong context/selection phải mới hơn prefix retire. `CheckpointView`
báo version 3 và replay journal bắt đầu từ successor của frontier đã xác minh.

V1/v2 giữ schema và cách replay cũ. Writer và lệnh prepare/publish/reclaim
vẫn chặn rolling. Actor rolling mới khai báo ELF note
`sbk.edge.qemu.lineage-checkpoint:3`. `FileView` công nhận v3 khi cùng ELF có
đủ note cho install, dispatch, fixed health và rolling window. Phép đo vẫn
bind note vào digest ELF và dùng cùng metadata reader. Actor Profile3 cũ và
CLI inspect window giữ note v2. Hai slot phải có reader tương thích trước
khi vận hành với checkpoint v3. Lifecycle sau bước reader cần pin từng
frontier theo generation cho retirement planner và lưu bằng chứng để tiếp
tục reclaim sau restart.

Khi replay suffix sau health checkpoint, `Journal::scan` chỉ giữ view mà
publisher đã commit; `HistoryIndex` kiểm tra predecessor có install generation
trước khi dùng generation làm điểm bắt đầu replay. Đây là guard nội bộ cho
boundary đã xác minh, không đổi schema, bytes lưu trữ hoặc note ELF.

R6 đạt 60/60 ca native trên Ubuntu VMware, gồm 17 lineage/health/retained,
30 reader policy, 9 CLI và 4 Supervisor. Ca mới mở bank v3 đã chọn trên ext4,
replay generation tiếp theo bằng last-good revision 2, từ chối digest cũ,
frontier thiếu plan và retirement bao phủ slot còn được chọn. Lượt R3 bắt
được digest zero của fixture. Lưu log R3 và R6, đối chiếu 76 nguồn,
5 contract input và 8 ELF rồi dọn tệp tạm trên hai máy.
[Báo cáo native](../../build/evidence/native-health-lineage-reader/report.json).

Checkpoint capability trên cùng VMware đạt 65/65 ca. Nhóm `FileView` từ chối
v3 khi thiếu note rolling và chấp nhận v1/v2/v3 khi đủ điều kiện. Contract
xác nhận note v2 và v3 của hai biến thể actor sau strip. Đã đối chiếu 76
nguồn, 5 contract input và 8 ELF, dọn tệp tạm trên hai máy. Xác minh hai slot
có ảnh ký mới và cho phép ghi checkpoint v3 vẫn là bước sau.
[Báo cáo capability](../../build/evidence/native-health-lineage-floor/report.json).

## Điều kiện nghiệm thu còn lại cho writer

Profile mới cần hai bank và head/commit resource đã reserve trước effects,
original inode/extent checks, owner lease thật và head CAS. Cắt luân phiên chỉ
sau khi xác minh prefix đóng bằng reader hiện hành, đúng native source/reset/
reader proofs và đủ suffix recovery. Không tái sử dụng bank hoặc slot còn được
head đã commit, pending operation, fallback, reader hay reset tham chiếu.

Writer cần replay từ frontier cộng suffix rồi mới thay head; kiểm các cut
write/sync/head commit/reclaim và restart. Admission chưa có terminal phải
được reconcile bằng native observation, không tự xem thiếu receipt là no-effect.
Chỉ bật writer sau reader-first rollout thực của cả hai slot. Không đổi byte,
notes hay manifest của cohort đã ký để tuyên bố chúng đọc được format mới.

## Kiểm thử

Nhóm `RaucHealthCheckpointReader.*` kiểm 32 frontier liên tiếp với witness count
không tăng, payload hỏng/incomplete/mixed, head cũ/nhảy revision/overflow và
fallback hai chiều. Đây là fixture metadata trong RAM, không phải 32 lần boot
hoặc ghi effect. Nhóm `RaucFixedHealthSlots` kiểm layout Profile3 thật trên
file ext4 cách ly. Kết quả native và manifest nguồn được lưu ở checkpoint;
chưa có kết quả writer rollover, ARM/QEMU, power-cut hay board cho format mới.

Checkpoint R4 trên Ubuntu22.04 VMware/Noble đạt **55/55**, không skip,20,406s;
incremental target Root reader hai bước. Gồm4ca reader,26ca fixed-health,
11fallback observation,11health plan và3generation source. Bộ64source kiểm
SHA trước/sau; cache flags/dependency prefix và hash ELF được ghi lại.
Regression file-backed hoàn tất4health và reopen4session trong cùng tiến trình,
không boot/reboot hay dispatch NOR thật. R1/R2 lỗi fixture đã sửa; R3 đạt trước
khi tăng kiểm old admission, R4 là source cuối. Tmp ext4 và manifest chuyển tạm
đã dọn, giữ evidence/Debug cache. Xem [báo cáo native](../../build/evidence/native-health-checkpoint-reader/report.json).

Lệnh trong môi trường Linux/Noble đã khóa, source ở filesystem ext4:

```sh
cmake --build build/linux-debug --target sbk-edge-root-reader-source-tests -j2
build/linux-debug/tests/sbk-edge-root-reader-source-tests \
  --gtest_filter='RaucFixedHealthSlots.*:RaucHealthCheckpointReader.*:RaucFallbackObservation.*:RaucHealthPlan.*:RaucGenerationSource.*'
```

## Guard replay sau lineage v3 — CP1 native

`HistoryIndex::verify_after_health_checkpoint` từ chối checkpoint không có
install predecessor trước khi dùng generation để replay. `Journal::scan` dựng
view chỉ khi publisher trả checkpoint đã commit. Guard không đổi schema, bytes
lưu trữ hoặc ELF note.

Trên Ubuntu VMware/Noble, build `sbk-edge-root-reader-source-tests` thành công;
42/42 ca C++ duy nhất đạt trên ext4: 12 lineage, 4 rolling publisher, 2 Root
owner, 6 bootstrap, 2 no-effect, 4 compaction cut, 2 fallback, 6 lease revoke
và 4 bootstrap cut. Unit test parser ELF offline đạt 13/13.
Năm helper host được incremental build trong 11 bước; health-owner contract và
activation-variants contract lần lượt đạt 4/4 dưới UID/GID 1000 trong Noble.
Lượt gọi binary Noble trực tiếp trên host Jammy không được tính vì thiếu
GLIBC 2.38/GLIBCXX 3.4.31 và 3.4.32.
Lượt đầu chạy fixture trên `/tmp` tmpfs trong bwrap và fail 10 ca ở kiểm tra
durable allocation; cùng binary pass khi bind scratch ext4 vào `/tmp`. Đây là
lỗi cấu hình filesystem của harness, không phải thay đổi source giữa hai lượt.
Helper ARM64 được đo offline: mode 0755, một hard link, 7.691.600 bytes, SHA
khớp manifest và cả install/root-reader note parse được. Helper không được chạy.

[Báo cáo và log native](../../build/evidence/native-health-checkpoint-guard-20261207-r1/report.json).
Không chạy QEMU/boot A/B, sanitizer hoặc board/HIL ở checkpoint này.

## Công bố record rolling foreground

Rolling foreground kiểm thẩm quyền và đối chiếu nguồn đầy đủ trước khi ghi vào
bank dự phòng. Trong hai mốc sync bank và head-stage, Root kiểm deadline gốc,
stop, session, khóa và các tệp protected đã pin. Store kiểm inode, extent và
preimage của head. Ngay trước exchange, Root kiểm lại metadata/reset, bytes
activation đã commit, reader floor, boot và cặp slot theo cùng operation. Store
đọc lại bytes của bank và head-stage, kiểm predecessor đang active rồi mới
exchange. Lỗi trong hoặc sau lần thử exchange được báo `indeterminate`. Lần mở
lại đọc head đang chọn để đối chiếu trạng thái. Intent và plan vẫn là hai record
durable riêng, cùng là điều kiện trước khi cấp RAUC grant. Format, đường publish
cũ và compaction giữ contract hiện hành. Các mốc bank/head/grant có log thời gian
hữu hạn phục vụ so sánh cohort.

CP1 r13 trên Noble/ext4 trong Ubuntu VMware đạt 78/78 ca với snapshot đã pin.
Các test xác minh hai lần kiểm đầy đủ cho mỗi append, một kiểm capacity riêng
khi chuẩn bị plan, và head gốc còn được chọn khi fault xảy ra ở hai mốc sync.
Ca lỗi sync sau exchange và ca dừng tiến trình xác minh reopen chọn record đã
commit. Intent thiếu plan mở lại vẫn chặn ghi receipt và phục hồi effect.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-r13-20261207/cp1-pinned-evidence.tar).
[Kế hoạch và điều kiện nghiệm thu r13](rl09-rolling-confirmation-deadline-plan.md).

## Đọc journal ở prepared grant

Rolling Root tạo một read phase từ publisher sau khi intent và plan đã durable.
Phase kiểm đúng operation, exact intent, plan, boot, slot, generation và chỗ
ghi completion trong snapshot đã xác minh dưới khóa của owner. Reader gate
dùng facts từ cùng snapshot; phase chặn ghi qua publisher khi còn mở. Trước
khi trả quyền kiểm về writer, publisher kiểm lại protected inputs, owner và
head/bank đang chọn. Writer xác minh requester, deadline và NOR preimage
trước khi gửi grant. Phạm vi kết thúc trước effect. Receipt, last-good và
phục hồi giữ contract hiện hành. Timing chẩn đoán ghi các mốc cố định ra
stderr, với cùng request deadline.

Native CP1 r14 đạt 208/208 ca trên cùng bản build. Phép đo fixture gồm cả
lần đọc xác minh ở cut cuối, 2 lượt đọc selected bank cho read phase so
với 3 khi đọc reader facts và capacity riêng. Sandbox Root chạy được
nhóm fallback cần `linkat(AT_EMPTY_PATH)`; hai ca phụ thuộc user namespace
đạt trong lượt riêng. [Bằng chứng CP1](../../build/evidence/rl09-vmware-r14-20261207/cp1-evidence.tar).
[Kế hoạch r14](rl09-prepared-grant-read-plan.md).

## Reconcile receipt của rolling foreground sau effect

Root khóa lần gửi grant trước `send`, kể cả khi mất ACK. Khi writer đã được
reap và whole-sector readback khớp, Root giữ bản đo nội bộ cùng operation,
boot, slot, preimage và after. Request confirm đã hết hạn có thể trả
`indeterminate`. Main tiếp tục `inspect` đã xác thực. Trong cửa sổ của
`inspect`, Root đọc plan đã commit, đối chiếu lại readback và chỉ cho phép
ghi receipt và last-good exact của operation đang pending. Kiểm original
config, reader floor, nguồn/boot/slot, owner và NOR còn khớp trước và tại cut.
`inspect` chỉ trả confirmed khi Root đã đối chiếu cả hai record durable.

Nếu receipt/last-good có lỗi sau cut ghi, Root giữ pin predecessor và
candidate của lần publish. Lần `inspect` sau mở lại cùng handle đã pin, chỉ
chấp nhận active head bằng một trong hai pin. Cần verify frame, digest,
extents, binding và sync directory trước khi dùng nó. Chỉ bước receipt hoặc
last-good còn thiếu được ghi. Sau tiến trình crash, startup phục hồi từ
durable plan và NOR. Không suy kết quả từ staged head hoặc ACK. Không cấp
thêm grant hoặc sửa NOR trong reconcile.

CP1 r15 đạt 228 ca journal/reader gồm cut trước/sau receipt/last-good,
foreign head hoặc bank/root/extents đổi, stop/expiry trong reopen và repeated
inspect. Đạt thêm 13 ca confirmation scope và 38 ca owner/clock. [Bằng chứng CP1](../../build/evidence/rl09-vmware-r15-20261207/cp1-evidence.tar).
[Kế hoạch r15](rl09-post-effect-receipt-plan.md).

Vòng r16 tách completion thành tối đa một durable record mỗi `inspect`.
Nếu chưa có receipt, Root ghi receipt exact rồi trả pending. Lần `inspect`
kế tiếp đối chiếu receipt từ selected head và chỉ ghi last-good. Khi cả hai
record khớp, Root đối chiếu lại source/NOR và trả confirmed mà không ghi/sync
lại hai record. Handle đóng cần full guard trước reopen. Diagnostic ghi mốc
guard thất bại, error code, deadline và stop theo tối đa 16 lần trong một boot.
Đang kiểm native và ARM64 bằng overlay riêng, độc lập với payload r15.

## Regression COW sau replay guard — Ubuntu VMware

Sau khi cập nhật header replay guard, chạy lại native subset trong Ubuntu
22.04 VMware bằng rootfs Ubuntu Noble/Python 3.12.3 trong bwrap, với scratch
ext4 bind vào `/tmp` và `/var/tmp`. `rl09_cow_runner_test.py` đạt 15/15.
`supervisor_cow_job_test.py` đạt 32/32 khi chạy ở root namespace tạm có `/run`
riêng. Lượt UID 1000 của suite Supervisor thoát 77 do guard yêu cầu quyền root
và `/run` ghi được; đây là skip của harness, không phải test pass/fail. Smoke
test bwrap đạt. Scratch ext4 dùng cho test đã rỗng và được xóa sau khi lưu log.

Lượt phụ chạy trực tiếp trên Jammy/Python 3.10 không được tính: 14/15 test
chạy, test cuối lỗi vì interpreter không có `hashlib.file_digest`; cùng source
đạt 15/15 trên Python 3.12.3. Không sửa code để hạ yêu cầu runtime. Sáu source
liên quan được đối chiếu SHA giữa repo local và VMware. Không chạy QEMU hoặc
boot A/B trong checkpoint này.

Ảnh Apport do người dùng gửi cho biết `/usr/bin/make` 4.3-4.1build1 trên
Ubuntu 22.04 crash bằng SIGSEGV trong `handle_function()` khi thực hiện lệnh
Buildroot `printvars`. `dpkg -V make` không báo thay đổi package. Đây phù hợp
với workaround Make 4.3 `printvars` có trong [Makefile Buildroot](https://gitlab.com/buildroot.org/buildroot/-/blob/9fcdc50175b02adce950e90e8d2ae2b7d1396761/Makefile),
nhưng chưa chứng minh chính xác biến/biểu thức đã kích hoạt crash. Runner
OK3562-C hiện truy vấn `show-info`; không cần gọi lại `printvars`. Không gửi
crash report và không lặp lại lượt Buildroot. Metadata ảnh và kết quả native
được lưu trong [báo cáo regression](../../build/evidence/native-cow-header-regressions-20261207-r1/report.json).
