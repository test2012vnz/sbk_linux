# RL09 — nối global Root owner, reader rollout và COW foreground

Ngày 04/12/2026. Thuộc phạm vi P0 người dùng đã duyệt tự lập kế hoạch,
triển khai và kiểm thử. Đây là bước sau health-capacity/time recovery; không
tự commit/push, không board/tunnel. Giữ QEMU ARM64 256 MiB, hai WAN/LAN.

## Hiện trạng đã đọc từ mã

- `RootConfigPublisher` job mode chỉ giữ context/selection và ledger riêng;
  `RootConfigReservation` không cấp quyền install/activation.
- Native health mode5 giữ bank trước install, sử dụng original inode qua boot;
  dispatch capacity cũng có primitive riêng. Các bằng chứng này chưa compose
  thành toàn bộ tài nguyên của một job.
- `ConfigBranchActivationLease` vẫn default deny. Gate đã yêu cầu actual
  prepared/source observations; positive lease trong tests còn là fixture.
- Native boot issuer đã có private proofs cho actual boot/signature/self
  Manager/context/selection, nhưng Manager foreground hiện dùng Harness và
  chưa gọi issuer/startup resolver. Không suy binary có link code là đã dùng.
- `assess_storage_readers` là metadata assessment; không xác thực signature,
  actual installed files, complete owner set hoặc giữ nguồn khỏi reset/save.

QEMU R2 đã đạt mode5 cùng package mới; không lấy kết quả đó làm bằng chứng
global job, COW startup, R→W hoặc power-cut. R1/R9 frozen artifacts giữ nguyên.

## Đầu ra cần đạt

Một Root coordinator giữ lease thật của install/journal, source/reset/readers
và từng filesystem từ trước effect đầu tiên. Lease cho Gate chỉ được cấp từ
private native proof objects và resources đã đối chiếu, không từ JSON/DTO,
free-space count, booleans hoặc một ballast file. `valid/permits` chỉ đọc state
đã pin; I/O/recheck chạy serial tại admission và sát grant, ngoài state mutex.

Foreground phải dùng cùng owner để reserve, prepare, publish context/selection,
activate và recover. Manager sau boot chọn đúng physical branch từ protected
metadata/actual signed executable; không dùng receipt query thay boot proof.
Mất source/reset/reader/resource/window phải chặn grant và giữ evidence.

## 1. Khép physical namespace và resource ownership

Chỉ fallocate payload chưa giữ được directory entries cho những tên xuất hiện
sau reboot. Không nhận free floor hay rename một file ngắn sang tên nonce dài
là bảo đảm directory capacity. Giải quyết trong profile storage mới, có reader
rollout riêng; không đổi âm thầm mode5/legacy đang đo ở R2.

Đề xuất dùng các physical record slots có tên cố định, precreate và sync cả
file/parent trước effects. Binding của operation/boot sau đó ghi vào slot đã
giữ; logical journal view giải mã binding để trình record cho consumer mà
không cần tạo tên chứa nonce mới sau grant. Cùng manifest immutable mô tả role,
capacity và actual root/lock/parent/file IDs. Chỉ slot unused đúng inode/extent
mới được dùng; sealed/partial/foreign state có recovery riêng, không ghi đè.

Triển khai và kiểm feasibility với native DurableFiles trước khi nối native
issuer. Reader adapter phải đọc cả legacy named journal và profile mới, reject
duplicate/conflicting logical records và unknown nonzero/partial records.
Không thêm placeholder vào namespace legacy mà reader cũ đang parse strict.
Context/selection giữ atomic publication và original reserved inode; mọi stage,
target name/parent cần thiết đã có trước effects hoặc có verified stable-slot
backend tương đương. Giữ bounds theo primitive hiện có (128 records/64 KiB mỗi
record), không load toàn payload job vào RAM.

Global resource state phải gồm install/disarm/activation/dispatch, health và
last-good, Root metadata, cancellation/recovery/admission/fallback, không chỉ
hai file publisher. Lập bảng exact roles/names/bounds từ các writer thực rồi
reject thiếu role trước effects. Reserve riêng mỗi filesystem, giữ actual
locks/identity và budget của các writer chia sẻ volume; không cộng cùng free
space nhiều lần. Retained/partial/quarantined jobs vẫn tính quota.

Cancellation trước manifest/partial phải dựa trên actual native effect lineage
và no-grant/readback, không suy không có effect chỉ từ thiếu ACK/manifest. Chỉ
GC tài nguyên không còn current/fallback/pending/reader/reset reference; không
giới hạn sản phẩm thành bốn lần update hoặc bốn lần boot rồi hết capacity.
Rollover/checkpoint cho completed records cũng cần reader declaration và cuts.

Files dự kiến: durable_files contract/adapter nếu thật sự cần; update-agent
Root job/resource owner và publisher; native journal/inventory/dispatch/health
adapters trong tests/lab hiện tại; native inode/quota/restart/cancellation tests.
Không tạo thêm subclass lease luôn-true để có positive Gate test.

### Ngân sách từ writer hiện tại

Các kích thước dưới đây là giới hạn byte của record. Dung lượng vật lý còn
phụ thuộc kích thước block, extent và metadata của filesystem.

| Tài nguyên | Tên và giới hạn đang dùng | Gate cần giữ trước effect |
| --- | --- | --- |
| Journal install | `journal-binding` có payload 4096 B. Các cặp `disarm-N-*`, `install-N-*` và `activation-N-*` dùng generic slots, mỗi slot giữ 4226 B payload và 80 B envelope. Mỗi job có manifest tối đa 64 KiB. | Profile1 cần sáu generic slots. Profile2 cần năm generic slots và hai slot dispatch riêng. Tính số record còn thiếu từ journal đã xác minh khi mở lại. |
| Dispatch protocol2 | Hai key `journal-dispatch-marker` và `journal-dispatch-receipt`, mỗi key 4096 B payload và 80 B envelope, nằm trên hai inode. Logical journal chỉ hiện một tên receipt ở mỗi trạng thái. | Kiểm extent của cả hai slot. Marker durable trước grant. Terminal receipt chỉ ghi sau readback và quiescence phù hợp. |
| Health và last-good | Mỗi session giữ sáu inode, gồm binding 16 KiB và năm role 4 KiB (`intent`, `plan`, `receipt`, `outcome`, `good`). Tối đa bốn session, tổng 144 KiB; `manifest.next` dành riêng 64 KiB. Ledger preallocation được ghi và sync trước disarm. | Kiểm pathname, inode và extent của Bank. `preallocate` áp dụng `history.entries + 5 × sessions + 9 ≤ 128` ở logical journal. Layout hiện tại còn tạo tên đích cho một số role khi publish. |
| Root metadata | Hai stage `install-ID.tmp` và `selection-ID.tmp`, mỗi stage 16 KiB, được cấp ở root tương ứng. `reservation-ID/manifest.json` tối đa 64 KiB giữ identity và scope. | Kiểm floor ở từng root context, selection và ledger. Giữ đúng inode qua publish/recovery. Giới hạn bốn metadata jobs tính cả job đang chờ. |
| Fallback | Mỗi quan sát dùng một logical `fallback-N-<boot>.json`, tối đa 4096 B raw và một generic slot nếu dùng mapped journal. Writer yêu cầu `state.entries < 123` và còn ít nhất sáu generic slots trước khi ghi. | Preflight mapped Bank giữ thêm tám generic slots và kiểm tổng tên dự kiến so với ngưỡng 123. Writer kiểm lại bộ đếm và last-good tại từng lần ghi. |
| Cancellation, retention và rollover | Journal giữ evidence của draft, partial, completed và các slot còn tham chiếu. Layout và ngân sách riêng cho cancellation/rollover toàn job còn phải xác định. | Chứng minh no-grant/readback theo lineage và hết tham chiếu trước khi giải phóng hoặc tái dùng inode. |

Với health dùng Bank riêng và fallback được bật, Profile1 cần ít nhất 14
generic slots ban đầu. Profile2 cần ít nhất 13 generic slots cùng hai slot
dispatch. Phần fallback giữ tám slot để còn sáu slot trống ngay trước khi ghi
lượt thứ ba theo `max_boot_attempts`. Các số này giả định chỉ các record
install/disarm/activation dùng generic slots trước quan sát fallback đầu tiên.
Quota dự kiến của đường này là số tên hiện có, cộng các record install còn
thiếu, bốn tên mỗi health session và tối đa ba quan sát. Một logical activation
receipt tính một tên ở cả hai profile. `health-admission-<boot>.json` do
foreground tạo trước khi xác nhận health. Luồng mới còn cần ràng buộc vòng đời
admission vào ngân sách job để các boot chưa dùng session không lấp quota.
Trong một chuỗi quan sát gắn cùng SHA của last-good, `source_attempts` phải
giảm nghiêm ngặt và nhỏ hơn `target_attempts` đã lưu. Chỉ quan sát có bộ đếm
thấp nhất được dùng để ghi last-good của source. Giới hạn này giúp tính ngân
sách cho chuỗi đang giữ. Root owner còn phải chốt ngân sách của các revision
và generation được giữ trước khi bật profile mới trong foreground.

## 2. Nối actual issuer và Manager startup

[Fixed-slot store](root-job-record-store.md) hiện đã đạt31consumer/54platform
native+UID/ASan, gồm strict extent không repair. Đây mới là resource backend;
next adapter phải route native producers/readers vào nó, không chỉ thêm type
hoặc link library rồi nhận global owner đã sử dụng. Chuẩn bị unselected target
data có lineage riêng; toàn bộ required resources/holds phải ready trước slot/
NOR effect đầu tiên, không suy preparation lease thành activation permission.

Bổ sung04/12: [native journal adapter](native-journal-fixed-slots.md) đã nối
install/disarm/activation1/health/last-good/fallback và inventory vào storage,
native354+34/UID20+34 và ASan261+34 đạt/no skip/diagnostic cho source Profile1.
Profile1 tiếp tục deny protocol2; [explicit native Profile2](native-fixed-slot-dispatch.md)
đã đạt371native/37UID/ASan278, không skip hoặc diagnostic. Chưa nối CLI/foreground/global
owner, không dùng kết quả storage để cấp COW grant hoặc đóng RL09.
Trên Ubuntu VMware, M6.1 đã nối health bank với journal fixed-slot và kiểm
cùng install/job, metadata reservation, actual inode/extent và dung lượng
sàn trước khi cấp permit. Các checkpoint trong [SESSION](../../SESSION.md)
ghi kết quả native. Mapped health vẫn chuyển inode vào tên đích chứa nonce,
nên chưa bảo đảm directory metadata ở filesystem đầy. Actual broker,
foreground và quyền effect vẫn đang chờ.
[Dispatch plan](ota-fixed-slot-dispatch-plan.md) là bước tiếp theo; chưa bật
profile/writer trên image hoặc có global owner/Manager broker/COW authority.

- Trusted composition cấp đúng private roots, lock theo một thứ tự cố định;
  cùng stable installation ID, activation attempt ID, job/generation/release,
  source/target và reset lineage. ID của các lifetime không được gộp làm một.
- Capture boot/current/fallback/candidate bằng native signature/file/reader
  proofs hiện có; pin actual file identity, required owner/startup format set
  đầy đủ, source maintenance và reset fence. Metadata assessment không tự mint
  lease. Requery không kéo dài deadline hoặc đổi producer của proof cũ.
- Compose metadata reservation, actual journal/resources và prepared/source
  observations vào private concrete ConfigBranchActivationLease. Native image
  readback và Root install records phải khớp trước cấp quyền activation.
- Chuẩn bị offline proof inputs cho current/fallback trước enable candidate;
  giữ tới hết references. Signature/keyring/release components phải được kiểm
  bằng API đã có, không tắt verification vì giờ hoặc mạng chưa sẵn sàng.
- Manager privileged bootstrap xác minh signed self/boot/context/selection,
  gọi startup resolver, handoff đúng store/factory tới ConfigOwner rồi drop UID
  trước serve. Không mở legacy source/config mặc định nếu đã chọn COW branch
  nhưng thiếu proof. Legacy mode phải explicit và không cấp COW writer.
- Lease chuẩn bị trong Manager ở process khác cũng cần actual native provider:
  dùng local authenticated Root job broker/session có kernel peer identity,
  exact scope/nonce, deadline và liveness; ZeroMQ Manager RPC vẫn là đường
  orchestration. Không serialize pointer/private observation hoặc coi một JSON
  Root-owned là đủ quyền. Broker chỉ issue từ concrete live Root owner đã giữ
  tài nguyên/proofs, mất session invalidates lease; các callback valid/permits
  không I/O. Chốt adapter/transport và negative peer/namespace/replay/stop tests
  trước foreground, không để implicit always-true fixture lọt vào Manager.

Files dự kiến: update-agent composition/config_branch_activation/publication;
Manager linux bootstrap/startup/entry, service provisioning; native Root
install/trial/health foreground; offline release-proof packaging và tests.

### Phạm vi M6.2

1. Chốt layout health fixed-slot để giữ các inode đã reserve dưới tên vật
   lý ổn định. Bổ sung binding giới hạn kích thước cho role/operation/boot và
   kiểm original inode/extent trên mọi lần đọc. Đưa `health-admission` vào
   ngân sách của boot/session đã được Root cấp và giữ admission đang được
   recovery tham chiếu. Sửa trong `tests/lab/` ở Bank, journal adapter, reader
   inventory và actor; thêm native regression cho resume, duplicate, record
   thiếu, nhiều boot chưa bind health session và hết chỗ tạo directory entry.
2. Nối Root install/trial owner với proof native của release, actual readers
   và source maintenance/reset. Root giữ lock và session trong vòng đời job;
   `apps/update-agent/` chỉ cấp lease khi scope và resource đủ. Từ chối grant
   khi thiếu proof hoặc binding thay đổi; giữ record của attempt để phục hồi.
3. Thêm local Root broker qua Unix socket với peer credentials, scope cố định,
   hạn monotonic và thu hồi khi mất session. Nối `apps/manager/config_ipc_lab.cpp`
   với `linux_config_branch_bootstrap.cpp` và startup resolver, kiểm boot và
   signed release trước handoff, drop UID trước phục vụ. Cập nhật CMake và
   provisioning `packaging/service/` nếu entrypoint cần các root/descriptor đó.
4. Kiểm native IPC và process restart trên VMware, gồm peer sai, replay,
   reset/save trong source hold, nguồn proof thiếu, file/extent bị thay, timeout
   và mất kết nối. Kiểm reader cũ và CLI legacy bằng contract hiện có. Chỉ test
   file/image trong lab. Ghi riêng phần cần image ký, boot/NOR và HIL.

Reader cũ tiếp tục đọc legacy và các profile đã phát hành. Nếu cần format
health mới, cấp version rõ và thêm reader trước writer; không rewrite layout
cũ hoặc tự migrate. Chỉ bật writer sau khi kiểm được các reader của mọi slot
còn tham chiếu. Trên máy VMware hiện tại chỉ chạy kiểm native theo phạm vi đã
chốt. Người dùng đã duyệt phạm vi M6.2 ngày 04/12/2026 và yêu cầu chạy tự
động theo roadmap. Profile3 và checkpoint native được ghi trong
[native journal](native-journal-fixed-slots.md#profile3--health-dùng-tên-vật-lý-cố-định).

Checkpoint tiếp theo đã đưa Root record session vào activation gate và chạy
broker credentials/lifetime giữa các process native. Manager có entry
`run-config-cow` tường minh, xác minh signed current release và boot proof
trước handoff. Provisioning mẫu dùng legacy. Xem
[Root activation](config-branch-activation.md) và [Manager startup](config-branch-startup.md).
Việc nối broker vào quyền ghi của Manager, pin retained-reader floor, xác
minh source hold/reset và nghiệm thu positive signed boot tiếp tục trong M6.2.

Manager báo capability reader qua PT_NOTE trong executable. Bootstrap kiểm
note từ file khớp signed hash và COW activation kiểm lại Manager trên cả hai
slot thực tế từ raw install evidence. Xem
[reader của các slot](ota-root-slot-readers.md#source-thực-và-lifetime).
Để authorise source hold nâng registry lên version 2, Root còn phải đo cả
source và fallback đang được giữ trước khi cấp lease ghi. Candidate được
kiểm riêng trong bundle rồi qua raw install readback. Source hold và prepare
dùng cùng plan/job/reset lineage. Release cần quyền riêng và actual active
branch/version. Broker resource hiện hành tiếp tục giữ tài nguyên, còn
writer grant bind cả scope hành động và reader proof. V2 và Manager Owner
đã nối tại [broker](config-branch-activation.md#lease-ghi-registry).
Ca tích hợp native dùng test issuer cho quyền ghi, socket thật và registry
thật. Root trial W có entrypoint gọi native issuer cho một thao tác từ
archive ký và reservation đã provision. Phase activation trong Root trial W
mở lại mapped install journal và dùng kênh resource riêng trong Manager.
Installer COW ghi disarm và install qua cùng fixed-health session đã reserve.
Installer có phase riêng để reserve metadata và journal trước source hold.
Health foreground W mở lại cùng session và đi qua inventory, admission,
confirmation và recovery trên các slot đã reserve. Hai ELF reader thực tế
phải có note Profile3 trước khi health tiếp tục. Xem
[health foreground COW](native-journal-fixed-slots.md#đường-health-foreground-cow).
Supervisor COW đã nối reserve → hold → prepare → install → activate và
kiểm PID, socket và kết quả chuyển phase qua tiến trình native. Root trial W
có đường phục hồi dùng metadata ledger, Profile3 và readback của một job.
Recovery giữ nguyên witness vắng mặt và chỉ ghi terminal cho kết quả đã đo.
Supervisor gọi đường này sau lỗi install/activation, hoặc qua mode phục hồi
riêng. Root trial W yêu cầu [last-good của boot đích](config-source-maintenance.md#release-source-hold-sau-health-của-slot-đích)
trước khi cấp quyền nhả source hold. Supervisor sau reboot nối health
target-only, release và mở lại vòng dịch vụ. Root đọc lại lịch sử Profile3
đã hoàn tất dưới cùng owner lock khi chuẩn bị generation tiếp theo và
giữ nguyên inode của các reservation cũ. Luồng hai generation đã qua test
file-backed. Supervisor và Root health W có đường riêng để xác nhận slot
nguồn sau rollback. Root có cổng [nhả source hold từ slot nguồn](config-source-maintenance.md#release-source-hold-sau-rollback-về-slot-nguồn)
với proof riêng ràng buộc health của boot đó. Còn retention/rollover khi
đạt quota, provision signed images và kiểm toàn vòng bằng signed boot.
Xem [supervisor COW](ota-supervisor-process.md#supervisor-cow-trước-reboot).

### Health sau rollback về slot nguồn

Root xác minh job, generation, boot, NOR và hai ảnh đã cài khi health chạy
trên slot nguồn. Manager mở branch theo signed boot/selection bằng startup
resolver đang có. Root health ghi qua các slot vật lý đã reserve và đọc lại
terminal nếu restart cùng boot. Lệnh complete target và entrypoint fallback
đều dùng codec và storage profile hiện có. Chi tiết command, policy và bằng
chứng tại [Supervisor fallback](ota-supervisor-process.md#supervisor-cow-sau-rollback-về-slot-nguồn).
Deployment version 1 giữ fence. Version 2 dùng cổng trên slot nguồn để nhả
fence sau xác nhận health, trên cùng wire operation và registry hiện hành.

### Kiểm kê retention trước rollover

Kiểm kê cùng lúc metadata jobs, record reservations và journal logic dưới
global owner lock. Tập giữ phải bao gồm các slot trong signed pair đã đo,
job đang chờ hoặc chưa có terminal, source hold/reset đang hiệu lực và
toàn bộ chuỗi last-good mà generation kế tiếp kiểm lại. Với Profile3 hiện
hành, reservation đã rời slot vẫn có thể là predecessor của journal. Tình
trạng terminal và số generation tự chúng chưa đủ để xác định hết tham chiếu.

Lệnh W [kiểm kê COW](native-journal-fixed-slots.md#kiểm-kê-reservation-trước-rollover)
ghép metadata publisher, record store và journal adapter. Báo cáo giữ quota
của cả reservation còn dở, ghi scope và slot khi bằng chứng đầy đủ. Gate
reserve kiểm số chỗ trong record store trước khi tạo ledger metadata mới.
Các phép đo dùng layout v1/Profile3 hiện hành. Khi khai báo startup Manager,
Root đọc source hold/reset từ registry dưới chính owner lock trong
maintenance. Báo cáo lưu revision, SHA và lý do chặn thu hồi. Khi còn writer
giữ khóa hoặc không đối chiếu được lineage, báo cáo giữ nguyên blocker.

Rollover có hiệu lực cần đặc tả riêng cho checkpoint lineage bền vững,
reader floor của cả hai slot, journal và metadata commit rồi mới thu hồi
inode. Tiêu chí nghiệm thu là qua giới hạn hiện tại, vẫn rollback và reboot
được mọi slot giữ lại, kể cả khi dừng tiến trình tại từng mốc commit.

### Đề xuất checkpoint lineage bền vững

- Thêm một reader cho checkpoint có version và ngân sách riêng. Reader
  kiểm predecessor ngay trước generation đầu được giữ theo exact last-good,
  install/activation/health digests, hai ảnh và metadata selection. Ràng buộc
  generation tăng tiếp và revision `last-good` theo journal hiện hành. Các
  slot boot được giữ tiếp tục có đầy đủ record nguồn của chính chúng.
- Root tạo checkpoint trong maintenance bằng global lock và bằng chứng
  registry vừa xác minh. Giữ hết scope đang hold, reset, pending, partial
  hoặc thiếu proof. Dùng vùng cấp trước tách quota job để vẫn tạo được
  checkpoint khi kho đang đầy. Trình tự dự kiến là ghi snapshot, sync và
  kiểm lại, publish con trỏ duy nhất bằng CAS, rồi đọc lại từ đầu dưới cùng
  lock. Thu hồi ledger/record của scope hết tham chiếu thuộc phase riêng
  sau commit, chạy được lặp lại khi tiến trình bị ngắt.
- Phạm vi source dự kiến gồm Root store/publisher, journal parser, reader
  declaration, provisioning LAB và fixture native. Reader mới đọc thêm
  checkpoint trong khi tiếp tục nhận Profile3 cũ. Bật writer sau khi cả hai
  ELF được giữ đã chứng minh đọc được checkpoint. Giữ format manifest v1 của
  reservation và layout cũ cho đến khi xuất được bằng chứng mới hợp lệ.
- CP1 kiểm quá bốn job, predecessor bị thay inode hoặc sai digest, stale
  reset/hold, chạm quota và dừng trước/sau publish rồi reopen. CP2 kiểm
  reader-floor, cả hai chiều boot và rollback, cùng recovery giữa các lần
  thu hồi. Phân biệt file-backed native, signed boot/NOR ARM64 và HIL.

Reader kiểm kê version 4 đọc head và bank dưới owner lock, đối chiếu metadata
và xác minh witness predecessor. Payload v2 ghi tập thu hồi. Khi prefix còn
một phần, mapped journal xác minh identity và digest của các reservation
còn trên đĩa theo đúng tập đã commit rồi replay suffix. Payload v1 giữ quy
tắc kiểm toàn bộ prefix hoặc replay khi toàn bộ prefix vắng mặt. Installer,
candidate, activation, recovery, health owner và release có policy đọc chung
và kiểm note Profile3 theo phiên bản payload đang active. Writer cần chứng
minh cả hai slot đã provision policy cùng root và chạy được ở mốc signed boot.

Phần ghi checkpoint bắt đầu từ transaction nội bộ dưới khóa checkpoint root,
gồm đối chiếu head, ghi bank chưa active, sync, stage head, đổi tên và đọc lại.
Kiểm kê sẽ tính payload thử ở generation ngay trước generation nhỏ hơn của
hai slot đã xác minh. Phần preview dùng mapped journal hoàn tất, selection,
context, archive và Manager registry dưới các lock hiện có. Tập record phải
qua cùng verifier của reader với đúng last-good cuối. Root maintenance sẽ
lấy bằng chứng này sau khi xác minh các gate ghi. Phần cấp trước tách riêng
bank và head stage khỏi quota job. Publication tiêu thụ đúng inode đã cấp
dưới khóa checkpoint và giữ định dạng head v1. Bank v2 lưu bằng chứng của
những scope đủ điều kiện thu hồi. Khi kho archive đầy sau khi cả hai slot
đã rời generation 0, Root có thể lập checkpoint chỉ chứa factory archive
để replay journal vẫn bắt đầu ở generation 1.
[Contract ghi checkpoint](native-journal-fixed-slots.md#ghi-bank-và-commit-head).
[Checkpoint reader](../../build/evidence/native-cow-lineage-checkpoint-reader/report.json).

Root maintenance có lệnh prepare và publish riêng. Writer ràng buộc digest
preview với hai health policy, ELF và ảnh raw của hai slot, rồi kiểm lại
các bằng chứng ngay trước CAS. Lần mở lại phải đọc được last-good đã xác
minh dưới khóa đang giữ. Bước thu hồi vật lý cần giữ quota cho đến khi
hoàn tất metadata, record, archive và đồng bộ thư mục. Các ca vượt quota
và dừng giữa các lần thu hồi thuộc mốc kiểm thử của bước này.

Mỗi reservation trong tập dự kiến thu hồi được đo bằng identity của kho,
khóa owner, thư mục job và manifest. Manifest được ràng buộc bằng SHA-256.
Record reservation còn ràng buộc payload hiện tại của từng file theo thứ tự
trong manifest, gồm cả vị trí unused. Root báo các binding đã ghép theo cùng
job và generation trong preview, đồng thời đo lại trước đổi head. Tập
archive đi kèm ràng buộc SHA reference, manifest đã ký, bundle và inode.

Gom định dạng proof, replay khi prefix chỉ còn một phần, thao tác thu hồi và
gating quota vào một đợt kiểm tích hợp. Trong lúc triển khai dùng test hồi
quy trực tiếp cho từng lỗi. Cache cross-build Release ARM64, dependency và
ba bundle cũ đã được kiểm còn trên VMware. Giữ bundle cũ làm baseline, dùng
cache để build incremental Root helper cuối đợt rồi ký lại các ảnh liên
quan với note mới. Gate target gồm signed boot/NOR, confirm và rollback A/B
với đúng cặp software, profile, dữ liệu và credential. Đợt VMware chạy native.

#### Archive và reference v2 trong phạm vi rollover

Hiện `RootConfigPublisher` giữ tối đa bốn metadata job, `RootJobRecordStore`
mặc định giữ bốn reservation và writer v2 giữ tối đa hai archive generation
mỗi slot. `--inspect-config-retention` vẫn là kiểm kê chỉ đọc. Phần báo cáo
quota hiện gồm metadata, record và journal. Trước khi triển khai thu hồi cần
bổ sung cả `record_root` và `retained_stage_root` trong cùng cuộc kiểm kê,
qua `installed_slot_paths` và lineage đã xác minh. Mỗi cặp reference/archive
phải được xác định bằng slot, generation, manifest, install operation/job,
bundle job/SHA/bytes và identity của tệp, thư mục cùng owner lock.

- **Reader và kế hoạch thu hồi.** Scope dự kiến là `installed_catalog.*`,
  `rauc_config_retention.hpp`, `root_job_records.*`, `config_branch_publication.*`,
  journal/reader note và fixture LAB. Tập giữ tính từ hai slot còn quyền
  boot, committed context/selection, metadata lease, pending draft, journal
  predecessor, source hold/reset và archive đang được pin. Slot factory
  generation 0 được giữ khi còn có thể boot. Giữ các scope chưa xác minh
  đầy đủ. Kiểm kê không được cấp quyền xóa. V1 và Profile3 hiện có vẫn đọc
  đúng layout cũ. Thêm capability cho reader checkpoint trước khi bật writer.
- **Commit và thu hồi.** Root trong maintenance giữ global lock, xác minh
  các lock con, publish checkpoint bằng CAS rồi mở lại để đối chiếu lineage
  và kiểm mọi cặp được giữ còn đọc được. Checkpoint đã commit mang danh
  sách giới hạn các entry được phép thu hồi cùng identity và digest đã đo.
  Khi tiếp tục sau gián đoạn, đối chiếu cả reference và archive theo chính
  danh sách đó. Trạng thái nửa chừng giữ quota và còn mở cho recovery. Root
  chỉ giải phóng quota khi cả hai phần đã được đối chiếu và parent sync.
  Mọi sai khác, archive còn lease hoặc slot đổi làm job dừng trước thu hồi.
- **Kiểm.** CP1 native chạy các nhóm Root job records, publication và
  release files, thêm fixture đi qua giới hạn bốn job và hai archive/slot.
  Tạo fault trước/sau CAS và giữa hai lần thu hồi reference/archive. Kiểm
  input giả mạo, inode thay, lease còn mở, quota đầy, current/fallback đảo
  role, và cold reopen đọc lại archive của cả hai slot được giữ. CP2 trên
  target đối chiếu boot thật và rollback sau cả hai chiều cập nhật.

Root đã nối mode mở archive chỉ đọc cho signed pair. Kiểm kê pin inode,
đối chiếu lineage và giữ entry chưa xác minh. Bank checkpoint v2 đã ràng
buộc tập thu hồi với head đã commit. Lệnh LAB `--reclaim-config-checkpoint`
đã nối record, ledger và cặp archive/reference dưới các khóa maintenance
hiện có. Kiểm thử native đo từng mốc gián đoạn trên fixture ext4 và kiểm
lệnh bị từ chối bên ngoài boot LAB. Mốc kế tiếp build và ký lại các ảnh
ARM64, chạy trọn lệnh và vượt quota trên signed boot/NOR, rồi xác minh cả
hai chiều confirm/rollback với cặp software, profile và dữ liệu đã giữ.
[Contract inventory](native-journal-fixed-slots.md#kiểm-kê-reservation-trước-rollover).

#### Quota riêng của Manager registry

Native trên VMware tạo bốn cặp hold/prepare/release nối tiếp, mỗi job
đọc từ branch do job trước tạo. Root record store nhận được reservation
thứ năm sau thu hồi record cũ. Manager registry vẫn có bốn job đã chuẩn
bị. `hold_source` của job thứ năm ghi thành công nhưng `begin` trả
`capacity`. Mở lại registry cho thấy hold thứ năm vẫn còn hiệu lực.
Codec hiện tại từ chối bỏ job tổ tiên nếu các branch còn giữ dựa vào
job đó để chứng minh lineage. [Bằng chứng](../../build/evidence/native-cow-manager-registry-rollover/report.json).

Người dùng đã duyệt đợt Manager rollover ngày 05/12/2026. Mốc native
nhắm trực tiếp job thứ năm trước khi chuẩn bị lại bundle ARM64.

- **Mục tiêu.** Cho Manager tiếp tục prepare sau bốn job và phục hồi qua
  lần gián đoạn giữa cập nhật registry và thu hồi thư mục. Cả hai slot
  giữ được proof của branch đã chọn. Manager chịu trách nhiệm ghi registry
  và dọn branch của mình. Root cung cấp tập giữ đã xác minh.
- **Phạm vi.** Thay đổi `libs/storage/src/config_branch_registry.cpp`,
  public header tương ứng, Manager prepare/startup và adapter giữ thư mục
  branch. Bổ sung kiểm preflight phía Root/Supervisor để job mới dừng trước
  khi reserve hoặc hold nếu Manager chưa có chỗ. Giữ đường recovery theo
  job và reset epoch.
- **Triển khai và tương thích.** Trước hết kiểm quota trong cùng owner
  transaction với `hold_source`. Cho registry lưu điểm neo lineage của
  các branch đang được giữ, cùng receipt và định danh đã đo. Đối chiếu
  hai slot, terminal proof, reset/hold và revision rồi mới commit
  topology mới dưới khóa. Chỉ thu hồi thư mục sau commit, theo identity
  đã lưu và có thể chạy lại. Giữ reader v1/v2. Nếu layout cần version mới,
  chỉ bật writer khi cả hai ELF đang giữ đọc được format đó, giữ ranh
  giới reset và chặn replay của revision cũ.
- **Kiểm.** Native phải qua job thứ năm với chuỗi branch thật, kiểm
  hold/reset và branch được chọn ở hai slot, thay inode, lỗi sync và dừng
  trước/sau commit. Target vẫn cần signed boot, confirm, rollback và
  kiểm data/profile/credential qua hai slot.

Checkpoint ngày 05/12/2026 đã triển khai registry v3. Trên ext4 native
Ubuntu VMware, job thứ năm hoàn tất sau ba lần ngắt tiến trình ở các mốc
khác nhau. Cả hai branch đã chọn đều mở lại được qua Manager startup với
boot authority fixture. Bộ ARM64 LAB đã được ký lại và probe native đã
kiểm reader v3 ở cả hai slot. Lượt ASan/UBSan cùng source đạt 155 ca, gồm
cả ba điểm ngắt của job thứ năm. Lệnh maintenance với NOR và boot A/B trên
target vẫn cần nghiệm thu theo đúng BSP/profile/layout.
[Bằng chứng native](../../build/evidence/native-cow-manager-rollover-v3/report.json).
[Bộ ARM64](../../build/evidence/native-arm64-rl09-manager-v3/report.json),
[sanitizer](../../build/evidence/native-cow-manager-rollover-asan/report.json).

## 3. Reader trước writer và nghiệm thu toàn luồng

### Đề xuất đặt installed reference ngoài raw slot

Ca provision native đã xác nhận installed reference cần SHA của bundle đã ký
và việc chèn record vào bản sao ext4 làm đổi SHA của raw slot. `ReleaseFilesPolicy`
hiện dùng cùng root để đọc record và executable, trong khi COW yêu cầu root của
executable là inode 2 của ext4 read-only và thiết bị phải khớp slot đã đo.
[Evidence provisioning](../../build/evidence/native-arm64-cow-provisioning/attempt2/report.json).

#### Binding của record và cặp slot

`release_files.cpp` hiện dùng `Root` của `policy.record` cho `read_document`,
`hash_file`, freshness check và `config_branch_slot_reader`. Đổi riêng đường
dẫn JSON sẽ làm slot proof kiểm nhầm filesystem. `verify_installed_pair` cũng
đang dùng identity của root đó để phân biệt hai slot. Sau khi tách, đối chiếu
hai cây executable bằng device/inode; kiểm record root và component root độc
lập khi pin và recheck. Giữ kiểm inode 2, ext4 read-only, cùng mount ID và đối
chiếu device với NOR/raw proof trên cây executable. Cùng một state filesystem
có thể chứa record của hai slot nếu binding và hai cây executable đều độc lập.

Trust và record v1 đều đang có vai trò cố định. `installed_catalog.cpp`
gắn archive vào `current` hoặc `fallback`, `verify_release_files` so vai trò
trong record và `linux_config_branch_bootstrap.cpp` còn yêu cầu `current`
khi Manager mở store. Nếu chỉ dời JSON v1 ra ngoài image, một record đã dùng
cho fallback sẽ bị từ chối khi slot đó boot. Đề xuất trust/reference v2 lưu
record theo slot vật lý và release đã cài. Vai trò đọc được cấp từ boot thật
hoặc scope của Root job tại call site, sau đó dùng protected context để kiểm
record theo đúng manifest, bundle, generation và install operation/job.
Generation 0 dùng factory context và bundle đã provision. Các generation sau
dùng lineage của Root. Giữ digest raw image từ signed manifest/intent và
readback làm điều kiện của slot proof. Khi đảo vai trò, kiểm lại đúng record
đã có của slot vừa boot, gồm cả định danh và executable đang chạy.

Mỗi `ArtifactStaging` chỉ giữ một `ready`. Record của slot đã cài cần cả
bundle còn sẵn để verifier mở lại sau restart. Nếu record trỏ tới
`candidate_stage`, lần nhận candidate kế tiếp có thể làm mất nguồn xác minh
của slot vẫn còn quyền boot. Policy v2 cấp vị trí lưu bundle được giữ theo
slot và release từ cấu hình Root. Cấp đủ dung lượng cho bản candidate, cặp
được giữ và bản lưu đang chờ trước khi ghi raw slot. Cho phép publish record
sau khi mở lại đúng bundle từ vị trí được giữ và xác minh identity. Dừng khi
thiếu dung lượng hoặc còn tham chiếu cũ chưa giải quyết; thu hồi record và
bundle vẫn thuộc phạm vi rollover/GC.

#### Phạm vi triển khai và cập nhật tương thích

- **Reader và schema.** Thay `platform/linux/{include/sbk_edge/platform/linux,src}/release_files.*`,
  `libs/update/{include/sbk_edge/update,src}/deployment_catalog.*`,
  `apps/update-agent/installed_catalog.cpp` và header tương ứng. Thêm schema,
  fixture và kiểm parser theo version mới. Trust/reference v1 giữ layout và
  đối chiếu role hiện hành. V2 yêu cầu đủ hai root cùng binding theo slot.
  Thiếu hoặc sai dữ liệu v2 làm capture fail-closed. Khi nâng cấp, provision
  bộ record v2 ở state Root sau khi xác minh cặp được giữ, rồi bật reader v2
  cho cả hai slot trước khi cho phép writer phát hành record v2.
- **Nối call site.** `apps/manager/config_branch_foreground.hpp` và
  `linux_config_branch_bootstrap.cpp` chọn bằng slot boot thật trong policy v2
  trước khi cấp quyền mở store. Đối chiếu lại generation/job với install
  context, selection và executable Manager hiện chạy. Các caller Root COW ở
  `tests/lab/rauc_config_{reservation,branch_writer,install,activation_authority,activation_launch}.hpp`
  dùng cặp trước cài để kiểm reader floor; sau cài, activation chọn đúng
  candidate đã cài theo receipt và slot đích. Cập nhật provisioning LAB và
  `tools/ota/test-installed-release-pair.py` để kiểm từ cùng release inputs.
  Dùng `ArtifactStaging` hiện có để giữ candidate đã xác minh theo slot và
  release. Manager chỉ mở bundle được giữ dưới protected policy.
- **Thứ tự phát hành.** Root installer chỉ xuất bản record dưới cùng owner
  sau `owner.complete` xác nhận full raw readback tại `rauc_install_lab.cpp`
  và trước điểm cho phép activation. Pin nguồn, reserve dung lượng trước
  effect, publish nguyên tử rồi sync directory. Nếu dừng giữa receipt và
  publication, Root chỉ hoàn tất publication khi tái xác minh cùng clean
  receipt, bundle và raw target. Thiếu record, readback `partial`/`unchanged`,
  receipt chỉ có từ recovery hoặc binding sai đều giữ gate đóng. Retry đúng
  record đã xuất bản cần idempotent và không lặp install. Giữ record/candidate
  của slot còn được giữ; khi đạt giới hạn dung lượng thì chặn job kế tiếp.
  Chính sách thu hồi dữ liệu thuộc phạm vi rollover/GC chờ duyệt riêng.

#### Điều kiện nghiệm thu

- CP1 reader trên VMware dùng `sbk-edge-deployment-catalog-tests`,
  `sbk-edge-storage-source-tests` và `sbk-edge-release-files-tests` để kiểm
  v1, v2 và schema mismatch. Ca dương dùng một state root cho hai cây
  executable khác nhau; đảo current/fallback với cùng record vật lý. Ca âm
  gồm bundle/manifest sai, cùng cây hoặc alias, sai slot/generation/job,
  stale reference của release cũ, thay record/root đang pin và redirect bằng
  symlink hay mount ở cây executable.
- Báo cáo v1 đã lưu ca signed pair dương, `wrong-role` lỗi 7, `same-slot`
  lỗi 14 và `wrong-bundle-binding` lỗi 8 sau khi kiểm chữ ký. Dùng làm đối
  chứng cho các điều kiện phải giữ. Hash verifier và parser khớp source hiện
  tại; probe và runner đã có thay đổi sau báo cáo.
  [Báo cáo v1](../../build/evidence/native-cow-signed-pair/attempt2/manager-pair.json).
- CP1 nối Manager/Root dùng `sbk-edge-config-branch-bootstrap-tests`,
  `sbk-edge-installed-release-probe` và `ota-rauc-install-contract` khi có
  thay đổi ở đường install. Kiểm dừng sau clean receipt trước publish,
  thiếu quota, lỗi sync, resume đúng job và không có grant khi thiếu record.
  Sau khi thay candidate trong staging và khởi động lại owner, cả hai slot
  được giữ vẫn phải xác minh được bundle bằng đúng identity của chúng.
  Kiểm ảnh đã ký và giữ nguyên SHA raw khi provision reference ngoài slot.
  Nghiệm thu boot A/B và rollback trên target ARM64 với NOR và slot thật.

Người dùng duyệt phương án v2 ngày 05/12/2026. Reader và schema đã qua CP1
native. [Contract và kết quả](ota-installed-pair.md#installed-trust-và-reference-v2).
Resolver Manager, các caller Root và publication/recovery đã nối. CP1 trên
VMware kiểm signed pair ngoại tuyến và publication fail-closed. Ca
publication dương qua NOR, signed boot và rollback ARM64 còn mở.
[Publication v2](ota-installed-pair.md#root-publication-và-recovery-v2).

Note/capability phải mô tả code thực của cả Manager và Root, bind actual measured
ELF trong signed images. Trước khi ghi storage profile mới, mọi slot còn được
boot/recovery phải đọc được nó; candidate declaration hoặc variant name không
thay actual reader floor. Bridge chạy legacy writer khi peer còn baseline.

Rollout signed reader images rồi writer images, boot chọn physical source/
target thật; giữ source saves/reset fencing và chứng minh source preserved,
target fork/mutation độc lập, fallback đọc đúng old pair, sau đó còn update tiếp.
Kiểm pre-confirm và post-confirm faults, cold reboot, quota/ENOSPC, missing/
foreign inode/extent, lost ACK/response, suspend/producer change, partial job,
reset/GC conflict, no-grant và consumed-grant recovery. Không dùng process death
để tuyên bố mất điện/eMMC/HIL; ghi rõ phạm vi fault đã thực hiện.

### Đề xuất quản lý mount của slot đích khi cài v2

Trong lab, `Job::begin_effect` giữ `VerifiedInstalledPair` và các descriptor
của slot đích qua `Installer::start`, `install` và `publish_reference`.
Service tạo mount namespace riêng bằng cách sao chép mount đang có. RAUC tại
commit `4fb7c798d6ae412344fb8f8d310d773046af3441` kiểm mount của slot trước
khi cài và mặc định từ chối raw install nếu thấy slot đang mount. Trên Ubuntu
VMware, một descriptor của file ngăn unmount thường. Sau khi đóng descriptor
và unmount bên cha, namespace con đã tạo trước đó vẫn đọc được mount cũ.
[Bằng chứng native](../../build/evidence/native-installed-slot-v2-mount-lifecycle/report.json).

RAUC 1.15.2 CLI chạy trên hai ảnh ext4 tạm đã tái hiện lỗi trong namespace
con kế thừa mount. Tạo namespace sau khi gỡ mount cho phép ghi từ signed
verity bundle. Full raw readback và SHA Manager từ mount mới đều khớp.
Phép kiểm dùng `bootloader=noop` và backing file, thử adapter RAUC trước khi
ghép Root owner, NOR và publication.
[Báo cáo RAUC](../../build/evidence/native-installed-slot-v2-rauc-filebacked/report.json).

Phần bổ sung giao cho Root quyền quản lý mount chỉ đọc của inactive slot
trong mỗi phase của job, đã được người dùng duyệt ngày 05/12/2026.
Dùng chung helper dưới `tests/lab/`
dựa trên `rauc_reader_source.hpp`. Các caller dự kiến gồm
`rauc_config_reservation.hpp`, `rauc_config_branch_writer.hpp`,
`rauc_install_lab.cpp`, `rauc_config_install.hpp`,
`rauc_config_installed_reference.hpp` dùng chung cho recovery,
`rauc_config_activation_launch.hpp` và kiểm kê retention. Helper và fixture
mới được kiểm trên storage thử cách ly.

Supervisor tạo Root process riêng cho `reserve`, `hold`, `prepare`, `install`
và `activate`. Khi lỗi ở `install` hoặc `activate`, Supervisor đợi cleanup
phase rồi mới gọi process recovery. `resolve_installed_slot_archive` trả
policy có `component_root` và verifier mở lại đường dẫn để kiểm freshness.
Manager v2 chọn reference cho slot đang boot. Từ các ranh giới này, mỗi Root
actor mở view inactive slot tại `component_root` trong mount namespace riêng
khi cần kiểm cặp. Kiểm directory đích và thiết bị theo trust/NOR trước khi
gắn view. Mỗi actor giữ và nhả view theo lifetime của proof đã cấp. Supervisor
tiếp tục điều phối phase và chờ process kết thúc. Quyền quản lý view thuộc
Root actor đang giữ lease. [Supervisor](../../packaging/service/sbk-edge-supervisor.py#L693),
[resolver](../../apps/update-agent/installed_catalog.cpp#L186),
[Manager](../../apps/manager/config_branch_foreground.hpp#L199).

1. Dưới cùng Root owner và job, đo current và inactive slot từ đúng thiết bị,
   kiểm reader floor và chuẩn bị archive. Ràng buộc proof trước cài với
   job/slot, raw preimage và boot/NOR đã đo. Giữ proof của current và hold của
   Manager. View của inactive slot phải có owner và lifetime rõ ràng.
2. Khi inactive slot đã bị disable, đóng reader/descriptor slot đích và unmount
   mount do owner quản lý trước khi khởi động RAUC service. Kiểm đúng block
   device bằng một lần mở `O_RDONLY | O_EXCL` và đối chiếu identity. Nếu lỗi
   unmount hoặc open thì dừng. Đóng probe trước khi bàn giao vì RAUC ext4 lấy
   claim riêng bằng `O_WRONLY | O_EXCL` lúc mở để ghi. Gate dispatch kiểm lại
   boot/NOR, identity thiết bị, preimage và durable job dưới cùng lease. Root
   owner và quyền mở thiết bị kiểm soát cả những actor có thể giữ fd thường.
   Proof trước cài hết hạn hoặc đổi lineage thì dừng trước raw effect.
3. Sau khi RAUC đã dừng, kiểm full raw readback và clean receipt. Mở view ext4
   chỉ đọc với `noload` từ đúng thiết bị đích, đo lại executable và metadata rồi
   mới publish reference. Recovery có process riêng, đọc lại raw, dùng đúng
   clean receipt và mở view mới để publish idempotent. Activation mở view
   riêng sau publication và giữ qua lúc kiểm pair, job và NOR trước khi cấp
   quyền boot. Nếu bất kỳ bước nào lỗi, giữ activation gate đóng.

Giữ schema, layout và đường đọc v1. CP1 native trên Ubuntu VMware kiểm ranh
giới descriptor/mount bằng namespace thật, thứ tự tạo service, ca mount bận
hoặc sai thiết bị, và fail-closed khi mở lại view hoặc khi receipt không khớp.
Kiểm hai lần khởi chạy Root liền nhau với namespace độc lập, gồm recovery
sau clean receipt và activation sau khi process publication đã thoát. Dùng
thêm ca mount từ actor trước còn tồn tại để kiểm preflight bị chặn.
Thử nghiệm kernel đã xác nhận exclusive open phát hiện mount nằm ngoài
`mountinfo` tại chỗ, gồm cả detached ext4 còn root fd.
[Báo cáo claim](../../build/evidence/native-installed-slot-v2-block-holder/report.json).
CP2 dùng signed install và readback trên image/thiết bị file-backed cách ly
khi lab hỗ trợ. NOR, boot trial và rollback còn cần target ARM64 đã duyệt.

Helper Root v2 và các call site đã được nối. CP1 native có test loop thật cho
helper và hồi quy host. Ca chạy đủ Root job, RAUC, publication và activation
với NOR còn mở, gồm recovery qua process restart sau clean receipt.
[Checkpoint](../../build/evidence/native-installed-slot-v2-mounted-owner/report.json).

## Checkpoint và tương thích

### QEMU ARM64 trong Ubuntu VMware

Người dùng duyệt ngày 05/12/2026 việc dựng QEMU ARM64 và tự động kiểm
boot A/B cho RL09, kèm dọn file tạm ở mỗi checkpoint. Phạm vi này thay
điều kiện native-only của đợt VMware trước.

1. Chuẩn bị QEMU và dependency trong prefix LAB riêng từ chỉ mục APT có
   chữ ký, lưu version/hash. Dùng lại firmware U-Boot, kernel, module và
   sysroot ARM64 đã khóa. Đầu ra là công cụ chạy được và manifest input.
2. Boot fixture 256 MiB, hai NIC và ổ đĩa file-backed. Kiểm U-Boot chọn
   slot, số lần thử, NOR readback, fallback và cold reopen qua log UART.
3. Nối ảnh Manager/Root hiện tại vào luồng cài, khởi động, health confirm,
   rollback và bảo toàn cặp software/profile/data. Kiểm COW branch/registry,
   source hold và thu hồi qua quota theo các gate RL09 hiện có. Đầu ra cần
   có job/boot/slot, hash ảnh và dữ liệu trước/sau cùng trạng thái NOR.
4. Lưu bằng chứng, xác minh process đã kết thúc rồi dọn ảnh trung gian,
   khóa LAB tạm và tệp chuyển nguồn. Giữ cache build, input đã ghim và
   artifact còn được checkpoint tham chiếu.

Component dự kiến gồm runner/packager trong tools/qemu, harness guest
trong tests/qemu và tests/integration, provisioning LAB và tài liệu boot.
Nếu chạy phát hiện lỗi ở Root/Manager trong phạm vi này, sửa cùng source
và chọn regression trực tiếp trước khi tiếp tục QEMU. Reader v1/v2 và
registry v3 dùng cùng codebase đã kiểm native; mỗi lượt tạo bộ ảnh LAB
riêng với manifest truy vết. Kết quả QEMU ghi riêng với board/HIL.
CP0 kiểm script hoặc component sửa; CP1 kiểm boot và luồng liên quan.
Chốt RL09 theo bằng chứng confirm/rollback cùng cặp dữ liệu hợp lệ.

Gom code của từng luồng trước một CP1 incremental + focused native/process/
UID tests; CP2 gom ASan ownership/parser, TSan khi đổi concurrency và ARM/QEMU.
Không full matrix sau từng file. Source/schema/dependency/toolchain thay đổi
phần nào thì chạy lại phần đó; mode5 R2 chỉ dùng cho exact frozen source.
Mỗi batch cập nhật technical tương ứng và SESSION; plan này chưa là feature.

Storage profile/capability mới ở root/version riêng, reader-first trước writer;
không sửa bytes/manifest/notes của R1/R9 để làm chúng tương thích. Required
lease/capability vẫn deny cho tới actual composition. Sau khi cả ba nhóm có
evidence thực mới rà đủ gate RL09 trong kế hoạch tổng; không gạch RL09 từ một
API hoặc standard five-boot pass.
