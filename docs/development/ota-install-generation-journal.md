# Record cài đặt OTA theo generation

Checkpoint C3C3.1 của RL09. Codec nằm trong `tests/lab/rauc_install_record.hpp`
và thao tác journal Linux nằm trong `tests/lab/rauc_install_journal.hpp`.
Hai phần dùng cho native LAB. Luồng ghi slot và kích hoạt R9 vẫn dùng receipt
v1/v2 tới khi reader-floor và owner thực được nối xong.

## Dữ liệu đã triển khai

- `sbk.edge.qemu.install-intent` v1 giữ generation dương 32 bit, job ID,
  SHA-256 release manifest, UUID boot, vai trò nguồn/đích, kích thước ảnh,
  SHA-256 bundle/policy/inventory và ba hash ảnh, gồm ảnh nguồn, ảnh đích cũ
  và candidate. Hai slot khác nhau. Đích cũ phải khác candidate. Layout LAB
  nhận slot 64 hoặc 256 MiB.
- `sbk.edge.qemu.install-receipt` v1 giữ cùng generation, SHA-256 chính xác
  của bytes intent, post-state quan sát và kết quả `installed` hoặc `unchanged`.
  `recovered` ghi rõ receipt được chốt từ readback phục hồi. Record mở lại
  phải match cả raw intent hash và post-state theo cùng bộ phân loại.
- Hai parser chặn record vượt 4 KiB, schema/version lạ, key trùng, số ngoài
  miền, slot lạ và digest sai. Chỉ cho phép đích đã bị vô hiệu hóa boot.

## Phân loại readback

Assembler có trách nhiệm dùng lease, xác minh layout và đọc lại thiết bị
đúng vai trò. `NorStamp` chứa SHA-256 sector raw, SHA-256 phần ổn định sau
khi loại đúng bộ đếm nguồn và CRC liên quan, cùng bộ đếm nguồn/đích. Việc tạo
stamp từ NOR thật thuộc bước tích hợp.

Sau khi installer đã quiesce, nguồn phải trùng slot, kích thước và hash của
intent. Cùng boot thì NOR phải khớp exact stamp. Khác boot chỉ chấp nhận hash
phần ổn định giữ nguyên, raw sector thay đổi và bộ đếm nguồn giảm. Đích phải
giữ boot count bằng 0. Đích khớp candidate là `installed`, khớp ảnh cũ là
`unchanged`, còn hash thứ ba là `partial`. Khi thiếu quiescence hoặc sai binding,
codec trả trạng thái từ chối tương ứng. `unchanged` chỉ tạo receipt trong luồng
recovery. Receipt không cấp quyền dispatch, activation hoặc nâng quyền boot.

## Journal Linux

Journal nhận descriptor thư mục và `owner.lock` do owner giữ. Mỗi lần đọc
hoặc publish kiểm lại kiểu file, mode, chủ sở hữu và lock inode. Các tên từ
`install-1-intent.json` và `install-1-receipt.json` dùng generation decimal
canonical. Scan tối đa 256 mục, yêu cầu history liên tục, receipt khớp raw
intent và nhiều nhất một generation cuối dang dở. Các tên của loại journal
khác vẫn do Root reader inventory phân loại. Journal giữ chỗ cho receipt trước
khi bắt đầu generation mới. Giới hạn là hàng rào dung lượng. Retention có thể
loại history không còn tham chiếu thuộc phần tích hợp sau.

Publish dùng file `.next` do owner tạo với mode `0600`, ghi đủ và `fsync`,
`renameat2(RENAME_NOREPLACE)` rồi `fsync` thư mục. Khi intent đã tồn tại,
retry cùng bytes trả `already_recorded`. Scope khác bị chặn. Recovery staging
chỉ thay đúng tên đã nhận diện khi có prefix hợp lệ hoặc record hoàn chỉnh có
cùng binding và readback mới. Receipt hậu ghi từ staging phải giữ cùng outcome
đã xác minh. Nếu target chưa xác định, generation vẫn pending. Các lối vào
`prepare` và `complete` hiện được kiểm bằng regular file với chứng cứ boot/slot
do fixture cung cấp. Việc gọi RAUC và chứng minh trạng thái thật ở QEMU thuộc
[bước tích hợp RL09](ota-reciprocal-install-plan.md#c3c32--nối-install-activation-health-và-kiểm-qemu).

## Kiểm chứng cục bộ

Ngày 03/12/2026, lượt codec đầu dùng incremental Debug build target `sbk-edge-boot-effect-tests`
trên WSL. **23/23** ca record/policy đạt, gồm 6 ca mới. Bằng chứng tại
`build/evidence/ota-c3c3.1/debug-record.log`. Hai chiều slot, cut logic ở mức
post-state, thay đổi job/release/boot/NOR và binding hash có coverage unit.
Target `sbk-edge-root-reader-source-tests` dùng cho lượt codec + journal sau đó
để dùng cùng Linux headers và các cờ sanitizer của Root reader.

Binary cuối chạy dưới UID `nobody` trên WSL và đạt **38/38 Debug**, **38/38
ASan/UBSan** với leak detection và halt-on-error. Trong đó có 23 ca mới,
gồm cut tại 5 điểm publish cho cả intent lẫn receipt, một tiến trình `_exit`
ngay sau khi đồng bộ thư mục, retry sau reboot mô phỏng, cùng các ca lease,
capacity và phát hiện file ngoài contract. Đã xem lại log `ldd` để xác minh
ASan và UBSan được link vào đúng target. Xem `debug-final.log`, `asan-final.log`
và manifest `sources.json` trong `build/evidence/ota-c3c3.1/`.

Các lần ngắt quanh publish chạy trên regular files Linux. QEMU còn cần kiểm
reader floors, hạ quyền boot slot đích, cài và quay lui trên ảnh A/B thực.

## Khai báo reader của format generation

ELF note `SBKEDGE` type `0x53424b47` khai báo riêng hai range đọc/ghi của
intent và receipt. Note `0x53424b52` vẫn mang catalog sáu format trước đây.
`FileView` đo cả hai trong cùng lượt đọc PT_NOTE với trần 64 KiB, rồi kiểm
hash toàn ELF đã pin bằng metadata v1. Bản Python `measure(include_install=True)`
trả metadata v1 và kết quả đo extension riêng. Đường gọi mặc định giữ nguyên
kiểu kết quả v1. Việc đọc note chỉ đo nội dung, còn nguồn artifact và liên kết
với slot phải được xác minh ở tầng tích hợp.

Inventory opt-in dùng chung bộ kiểm tên, sequence và cặp intent/receipt với
journal. Facts của generation giữ riêng hai range version cùng cờ pending và
staging. Gate ghi yêu cầu inventory đã kiểm, nguồn khai báo writer v1 và cả
nguồn lẫn candidate đọc được dữ liệu đang lưu cùng các range ghi công bố. Cặp
record thiếu, receipt chưa hoàn tất, file staging hoặc thiếu note đều chặn ghi.
Hiện ELF hai note được bật riêng cho fixture host. Owner R9 đang dùng mode v1.

## Vai trò slot của native installer

Luồng legacy lấy lease trước khi đo boot, NOR và ảnh slot. Nó xác định cặp
nguồn/đích từ native boot source, dùng `major:minor` và serial để xác minh
root đang chạy, kiểm serial đích theo policy và dùng `BLKROGET` xác minh quyền
readonly. Cùng mapping đó tạo RAUC config, nhận action backend và chọn thiết bị
readback. Trong lúc cài, nguồn phải đứng đầu boot order và còn lượt boot, còn
đích phải có bộ đếm `0`. Policy v1–v3 vẫn chỉ hỗ trợ A→B. B→A đã được kiểm ở
mức mapping host. Hạ quyền boot đích và nối journal vào writer thật thuộc các
bước tiếp theo của C3C3.2.

### Kết quả reader-floor và vai trò slot ngày 03/12/2026

- WSL với UID thường đạt **71/71 Debug** và **71/71 ASan/UBSan** trên hai
  target Root journal reader và Root reader source. Gồm các tình huống
  reader thiếu, writer vượt range, pending/staging, hash ELF thay đổi, thiết
  bị trùng, sai serial và readonly sai.
- Python ELF measurement đạt **11/11**. Hai owner legacy đạt **6/6** ca
  process. Contract host của `rauc-install-lab` và `rauc-trial-lab` đạt **1/1**.
- Parser Python lấy từ `f3f402c` và parser mới đọc cùng ELF đã strip. Cả hai
  cho metadata v1 giống hệt. Parser mới đọc được extension của fixture, còn
  owner legacy có extension vắng mặt. Xem `reader-bridge-final.json` và
  `reader-floor-sources.json` trong `build/evidence/ota-c3c3.1/`.

## Candidate preflight theo generation

`rauc-install-lab --candidate-only` dùng policy v4 từ rootfs LAB đã pin. Policy
chỉ nhận bundle `valid`, pin job, hash bundle verity và hash bytes của
`sbk-release.json` trong bundle. Khi ký đúng và image digest khớp, child mới đọc
manifest trên mount readonly để so hash. Phần kiểm này xác minh danh tính bytes
của manifest phục vụ LAB.

Request/proof v2 thêm một object `transaction` có cặp slot, generation kế
tiếp, job, release, hash ảnh đích cũ và hash inventory. Child kiểm native boot,
device identity, lease, job/release và sequence bằng cùng snapshot generation
với parent. Cả phép kiểm reader R9 và phép kiểm generation phải đạt. Parent
chỉ xuất event sau khi child đã quiesce và đo lại cùng hash hai slot, NOR và
inventory. Có thể đo candidate khi slot đích còn quyền boot. Policy v4 chỉ
đi qua preflight trong checkpoint này. Request/proof v1 và verifier R9 giữ
hợp đồng trước đây.

`verify_generation` trong `ota_candidate_reader_gate.py` đối chiếu event v2
với pins độc lập của runner. Verifier kiểm đúng clock window, boot, cặp slot,
release, generation, source/candidate và kết quả đóng namespace. Kiểm thử host
dùng fixtures bytes cho verifier và regular file cho manifest. Chạy QEMU với
bundle v4 và nối proof vào effect hạ quyền boot thuộc checkpoint tích hợp.

Ngày 03/12/2026, WSL đạt **15/15 candidate Debug**, **15/15 candidate
ASan/UBSan**, **11/11 policy Debug**, **11/11 verifier Python** và **1/1
contract process host**. Cross-build incremental target `sbk-edge-rauc-install-lab`
đạt với môi trường toolchain R9. `readelf` xác nhận ELF64 little-endian AArch64.
Log và manifest source nằm trong `build/evidence/ota-c3c3.1/`, tên có
`generation-preflight` hoặc `generation-policy`.

## Journal hạ quyền boot của slot đích

Preflight v4 xác minh CRC của U-Boot environment trên erase sector đang đọc.
Slot nguồn phải đứng đầu `BOOT_ORDER` và còn lượt boot. Hash dùng khi đọc lại
cùng boot bao phủ toàn sector. Hash dùng để đối chiếu sau reboot sắp biến
theo tên, bỏ CRC và chuẩn hóa bộ đếm nguồn. U-Boot `saveenv` sắp lại biến
sau khi `fw_setenv` đã dời biến vừa đổi xuống cuối. Parser vẫn kiểm CRC, byte
đệm bằng `0`, bộ đếm đích và nội dung mọi biến khác. Phần ngoài environment
được tính nguyên byte vào hash ổn định. Đề xuất ghi chỉ có thể đổi biến lượt
boot của đích về `0`. Phải bảo toàn các giá trị khác và toàn bộ phần sector
ngoài environment.

`disarm-N-intent.json` và `disarm-N-receipt.json` là hai format v1 riêng.
Intent pin SHA-256 của bytes dự kiến ghi vào install intent, bằng chứng
confirm nguồn, boot ID, slot nguồn và raw/stable hash trước và sau. Receipt
pin exact bytes của disarm intent. Nó chỉ được lập sau khi writer quiesce và
có readback phân biệt `disabled` với `unchanged`. Hình học, bằng chứng confirm
và cửa sổ cho phép ghi thực nằm ở tầng owner sẽ gọi journal.

Journal guarded dành đủ chỗ cho sáu record trước khi bắt đầu, gồm cả activation.
Sau khi intent
đã durable, API phân biệt đích cần ghi, đích đã disabled và intent đã tồn tại.
Đích đã disabled chỉ cần readback. Intent cũ không cấp quyền dispatch lại.
Install intent cần receipt `disabled` trong cùng boot, khớp đúng generation,
slot, NOR và hash bytes. Reopen kiểm lại liên kết này cho từng generation.
Receipt reconciliation sau reboot lưu kết quả quan sát và giữ giao dịch ở
trạng thái chờ quy trình phục hồi. Chưa có đường cấp quyền cài mới hoặc bật
lại đích trong trường hợp đó.

Các record mới dùng chung publish `.next`, đồng bộ file, rename no-replace
và đồng bộ thư mục. Reader của mô hình install v1 ban đầu chặn tên `disarm-*`.
Owner legacy R9 vẫn đọc format cũ. Chỉ bật writer khi catalog, reader note,
luồng recovery, xác minh source last-good và hiệu ứng `fw-env-guarded` đã nối
cùng lease. Trong checkpoint này executable vẫn chỉ chạy preflight v4.

### Kết quả checkpoint hạ quyền boot ngày 03/12/2026

WSL với UID 65534 đạt **50/50 Debug** và **50/50 ASan/UBSan** trên
`sbk-edge-root-reader-source-tests`. Bảy ca mới bao gồm counter của hai chiều,
CRC, thay đổi byte ngoài environment, proposal sai phạm vi, raw intent lệch,
intent đã durable, đích đã disabled và phục hồi receipt qua reboot mô phỏng.
`ota-rauc-install-contract` đạt **1/1**. Cross-build incremental
`sbk-edge-rauc-install-lab` xuất ELF64 AArch64. Log, source hash và hash
artifact ở `build/evidence/ota-c3c3.2-disarm/`. Phần readback chạy với byte
fixtures của sector và journal trên file thường. Hiệu ứng ghi NOR và boot
QEMU thuộc checkpoint tích hợp.

## Reader floor của journal hạ quyền boot

Ở checkpoint reader v2, note generation giữ type `0x53424b47` và lên version 2. Danh sách đóng gồm
install intent, install receipt, disarm intent và disarm receipt. Mỗi record
hiện dùng version 1. Parser vẫn đo được note generation v1 của fixture cũ.
Preflight v4 tại checkpoint đó bắt buộc note v2 trên cả slot nguồn sẽ giữ lại và signed candidate.
Metadata artifact và base note của R9 dùng schema v1 với sáu format như trước.
Hash toàn ELF trong metadata v1 ràng buộc cả hai note với đúng file đã đo.

Inventory `guarded_install` kiểm chuỗi bốn record dưới owner lease, dùng cùng
`HistoryIndex` với writer. Thiếu receipt, còn file `.next` hoặc mới đối chiếu
phần hạ quyền boot sau reboot thì generation còn pending. Chế độ fixture
`install_model` chỉ đọc cặp install model cũ. Inventory v4 từ chối lịch sử
install model vì mỗi install intent phải được ràng buộc với disarm receipt.

Proof v2 có `current_install_note_sha256` và `candidate_install_note_sha256`.
Cả hai bắt buộc với decision `compatible`. Verifier Python so chúng với hash
note đo độc lập từ các ELF đã pin. C++ kiểm actual writer range và reader của
cả hai ảnh, kể cả trước generation đầu tiên, khi inventory còn trống. Note
v2 hiện emit trong fixture. Health owner của ảnh guest sẽ dùng note này khi
đường đọc, retention và recovery cho journal generation đã được nối vào owner.

### Kết quả checkpoint reader v2 ngày 03/12/2026

WSL đạt **94/94 Debug** và **94/94 ASan/UBSan** trong ba nhóm reader,
inventory và candidate. Python đạt **12/12** đo note, **12/12** kiểm candidate
proof và **4/4** kiểm verifier R9. Process contract cho install/trial cũ đạt
**1/1**. Parser ở `f3f402c` đọc đúng metadata v1 từ cùng ELF fixture đã strip.
Parser mới đọc thêm note version 2 với đủ bốn format. Cross-build installer
xác nhận ELF64 AArch64. Log, SHA-256 và phép so note ở
`build/evidence/ota-c3c3.2-guarded-reader/`.

## Đường cài theo generation trong guest LAB

`rauc-install-lab --install-generation` chạy preflight v4 trong cùng process
và giữ một lease qua NOR, RAUC và readback. Lượt đầu dùng
`/bundle/sbk-last-good.json` version 1 từ volume virtual `SBKLAB-payload`
readonly. Nó pin full image SHA-256 của root A provision ban đầu, xác định
sau khi tạo ảnh. Bootstrap chỉ có hiệu lực ở generation 1 với A đang chạy,
còn lượt boot và chưa có marker trial/confirm/health hoặc receipt one-shot.
Proof không cho đăng ký B đang thử làm nguồn cho lần cài tiếp.

Khi đích còn lượt, owner khởi chạy helper `fw-env-guarded` với script
memfd đã seal, chỉ có đúng biến đếm của đích về `0`. Request ràng buộc
PID, lease, đúng MTD, layout, full CRC, preimage và postimage sector. Owner
publish intent trước grant, kiểm lại boot context và original preflight
window. Guard hiện có kiểm time và raw preimage trước erase. Sau khi child
thoát, owner đọc lại toàn sector. Trường hợp đích đã disabled đi thẳng qua
journal và đọc lại, không spawn helper.

RAUC kiểm artifact readonly, source/target, preimage và journal trước một
lần dispatch. `set-state … bad` chỉ nhận đích đã disabled, giữ cấu hình
`activate-installed=false`. Sau khi các process cài kết thúc, owner đọc lại
hash cả hai slot và NOR rồi ghi install receipt. Bản ghi lỗi hoặc một giao
dịch dở giữ cài đặt tiếp theo bị chặn. Nối đường đọc phục hồi sau ngắt, kích
hoạt, health và cài từ B sang A trong các bước còn lại. Các mode đọc và
installer v1–v3 giữ contract riêng. RAUC dùng mount directory theo operation,
cho phép preflight riêng và install chạy trong cùng boot mà dùng thư mục khác.

### Kết quả kiểm tra writer ngày 03/12/2026

WSL UID 65534 đạt **53/53 Debug** và **53/53 ASan/UBSan**, gồm các kiểm tra
bootstrap, geometry/preimage của guard và đổi thứ tự biến qua reboot. Host
process contract **1/1** gồm từ chối mode cài mới ngoài guest. Incremental
cross-build xuất installer ELF64 AArch64. Log và hash đầu vào ở
`build/evidence/ota-c3c3.2-writer/`. Đợt này kiểm codec, journal, scope guard và
build. Note v2 chỉ emit ở fixture. Chưa đo thao tác ghi NOR hoặc RAUC v4 trên
QEMU. Runner cần đóng gói proof bootstrap, reader thực và đường activation.

## Kích hoạt slot theo generation

`activation-N-intent.json` và `activation-N-receipt.json` version 1 pin exact
bytes của install intent/receipt. Activation chỉ nhận install receipt đã
đọc lại thành công trong boot cài đặt. Bản ghi chứa boot ID, operation, slot
nguồn và hash NOR trước/sau. Nó dùng chung lease, giới hạn record, staging,
fsync và rename no-replace với journal cài đặt. Intent đã publish chỉ cho
đối chiếu và phục hồi, không cấp lại grant.

`rauc-trial-lab --activate-generation` đo native boot, serial, quyền readonly
và hash toàn bộ hai image. Owner đo reader declarations từ cả hai image thực.
Proposal chỉ được đổi `BOOT_ORDER` sang đích/nguồn, cấp đúng một lượt cho đích
và ghi `SBK_TRIAL_GENERATION`, `SBK_TRIAL_OP`, `SBK_TRIAL_BOOT`. Counter nguồn,
các marker health/confirm trước và mọi biến khác được giữ nguyên. Helper NOR
dùng chung với bước disarm, kiểm PID, lease, geometry và full raw preimage
trước khi nhận grant. Intent phải durable trước grant. Receipt được ghi sau
child quiesce và exact sector readback.

`--inspect-generation` đo lại hai image và native boot dưới lease. Nó phân
biệt còn ở boot cài đặt, đang trial, fallback hoặc activation chưa diễn ra.
Sau reboot, hash ổn định chuẩn hóa hai counter vì U-Boot có thể đã tiêu thụ
lượt của candidate rồi lượt fallback. Số lượt thực vẫn được kiểm theo đường
boot. Các biến khác và sector tail phải khớp. Nếu intent thiếu receipt, đường
này chỉ lập receipt phục hồi từ quan sát. Receipt đã có phải cùng outcome.
Lệnh này không xác nhận health ứng dụng.

Note generation version 3 khai báo sáu format, thêm hai format activation.
Parser vẫn đo note version 1 và 2 của fixture cũ. Preflight và activation
đòi version 3. Inventory giữ generation có activation ở trạng thái pending
đến khi owner health được nối vào journal. Note mới hiện emit cho fixture.
Kiểm ghi NOR, boot trial/fallback và xác nhận health trên QEMU còn chờ đóng
gói runner và owner generation.

### Kết quả checkpoint activation ngày 03/12/2026

Ba nhóm record, reader và candidate đạt **111/111 Debug** và **111/111
ASan/UBSan**. Các ca mới kiểm cả hai chiều slot, hash exact receipt, giữ
fallback, proposal vượt phạm vi, trial/fallback sau reboot và mười điểm
ngắt publish activation intent/receipt. Record và reader chạy UID 65534.
Python measurement/verifier đạt **24/24**, host process contract đạt **1/1**
với hai mode activation/inspection mới. Incremental cross-build của installer
và trial xuất ELF64 AArch64. Parser ở `f3f402c` đo cùng metadata legacy từ
ELF fixture có note generation v3 đã strip. Log, SHA-256 và phép so reader ở
`build/evidence/ota-c3c3.2-activation/`. Đợt này kiểm component và cross-build.
Thao tác activation, boot và health generation trên QEMU còn ở checkpoint
đóng gói guest.

## Health owner với journal generation

Config `sbk.edge.qemu.health-owner` version 4 dùng nguồn generation, cùng
catalog startup và UID/GID updater đã pin. Owner giữ lease trong lúc đọc
install/activation và health. NativeSource đo hash cả hai slot theo vai trò
trong install intent, kiểm kernel của root đang chạy cùng bốn application
file, rồi đối chiếu executable, PID và birth của các process do Supervisor
quản lý. SlotPair chọn candidate theo slot đã lưu, kể cả khi cài B→A.

Native digest pin generation, job, release, hash của install/activation và
context hardware/config/data. Job của admission lấy từ install intent.
Owner dùng ServiceHealthAdapter, TrialHealthGate và scoped RAUC confirmation
đã có. Nó vẫn kiểm reporter, graph, sequence, tuổi mẫu, probation, requester
và original deadline trước grant. Mỗi lần capture kiểm lại marker trial của
đúng generation/operation/boot. Marker trôi sang generation khác đóng gate.

Nguồn generation nhận trial/fallback đã liên kết với activation readback.
Khi process khởi động lại trong boot vừa confirm, nó kiểm receipt của đúng
job/boot/image và full NOR hash. Nếu writer đã đổi NOR mà receipt chưa ghi,
intent bền vững và readback được kiểm trước khi Owner phục hồi receipt.
Ở checkpoint nguồn health ban đầu, khởi động nguội sau confirm còn thiếu
bằng chứng last-good sau khi bootloader tiêu thụ counter. Phần đã nối sau
đó và giới hạn recovery được ghi ở mục last-good bên dưới.

Inventory guarded tại checkpoint nguồn health ban đầu kiểm sáu format và
các bản ghi health trước mọi lần ghi.
Health được đọc khi activation đang pending, còn install gate tiếp tục chặn.
Owner generation bảo toàn history và yêu cầu tối đa 124 entry trước startup,
để chừa chỗ cho admission/intent/receipt trong giới hạn scan hiện có. Nó
từ chối GC đang dở. Retention cho history generation và bằng chứng last-good
được nối trong mốc kế tiếp. Owner legacy tiếp tục dùng collector hiện có.

ELF của full health owner ở checkpoint đó phát note generation v3 cùng base note v1. Target
limited reader giữ khai báo giới hạn cho kiểm thử từ chối. Đóng gói guest dùng
generation phải chọn config version 4 và bộ binary khớp image đã đo.

### Kết quả checkpoint nguồn health ngày 03/12/2026

Component đạt **118/118 Debug** và **118/118 ASan/UBSan**, gồm 71 ca
source/journal, 28 ca reader và 19 ca retention/no-effect. Vector cuối kiểm
health của candidate và fallback, sai job/boot/image, intent thiếu receipt và
marker generation thay đổi. Source, reader và retention chạy UID 65534.
Hai nhóm owner contract Debug đạt **8/8** Python case, nhóm full owner
ASan/UBSan đạt **4/4**. Contract đo note v3 từ binary full owner đã strip và
kiểm từ chối role trên host. Cross-build health owner xuất ELF64 AArch64,
note v3 có đủ sáu format. Log và SHA-256 ở
`build/evidence/ota-c3c3.2-generation-health/`.

Sau vector fallback cuối, chạy lại 71 ca source và contract chịu ảnh hưởng.
Dùng lại 28 reader và 19 retention vì đầu vào liên quan đã kiểm giữ nguyên.
Đợt này chưa chạy owner config v4 trong QEMU. Bằng chứng last-good qua cold
boot, retention generation và phép nghiệm thu OTA hai chiều còn mở.

## Last-good bền vững và quyền cài generation kế tiếp

Journal guarded bổ sung format riêng `sbk.edge.qemu.last-good` version 1.
Tên `last-good-N-R.json` chứa install generation N và revision R, bắt đầu
từ 1 và tăng liên tục. Record pin hash exact bytes của install intent,
activation intent, health intent/receipt cùng operation, boot, slot và hai
image. Revision sau pin hash revision trước và phải thuộc boot mới trên
cùng slot. Health evidence phải là scoped v4, khớp job của install, boot,
release image, action của slot và raw NOR hash đã đọc lại. Journal đồng thời
xác minh install/activation receipt và tất cả revision lịch sử.

Owner config v4 gọi lưu last-good sau scoped confirmation đã có receipt,
trước khi công bố confirmed cho Main. Nếu process restart trong cùng boot,
Owner đối chiếu admission/receipt hiện có rồi hoàn tất lưu proof. Publish
dùng `.next`, fsync file, rename không thay đích và fsync directory dưới cùng
owner lease. Các điểm ngắt publish có thể tiếp tục trong cùng boot mà không
ghi đè proof đã commit hoặc cấp thêm lượt NOR.

NOR proof giữ cả hash nguyên sector và hash chuẩn hóa đã kiểm CRC/layout.
Trong cùng boot, observation phải khớp hoàn toàn. Qua cold boot, chỉ chấp
nhận cùng slot với stable hash không đổi, counter của slot đó giảm và
counter còn lại giữ nguyên. NativeSource vẫn đo root readonly, cặp image,
kernel/app, process của Supervisor, hardware/config/data và marker generation.
Một boot mới cần qua health gate để tạo revision mới; việc đọc proof cũ
không tự xác nhận health của boot mới.

Installer thế hệ đầu dùng bằng chứng provision A trên volume LAB readonly
như trước. Từ thế hệ thứ hai, nó yêu cầu last-good của generation trước
khớp slot đang chạy, hash cả hai image và NOR hiện tại. Disarm intent pin hash
exact last-good và install intent; journal kiểm lại chuỗi này trước publish.
Generation đã install nhưng chưa có last-good tiếp tục pending, kể cả khi
chưa activation. Health và activation có gate riêng để hoàn thành generation
đang pending, không dùng điều kiện cấp phép install mới.

Reader note generation lên version 4, khai báo bảy format. Parser vẫn đo
được note v1–v3 để phân loại, nhưng chúng không cấp quyền writer guarded mới.
Base note và metadata legacy giữ nguyên contract. Cả current và candidate
phải có reader/writer ranges phù hợp trước effect.

Preflight native chỉ cho bắt đầu khi có tối đa 118 entry. Sáu entry dành cho
disarm/install/activation đưa journal lên tối đa 124; bốn entry còn lại dành
cho admission, health intent/receipt và last-good, trong trần native 128.
Các lần health ở boot sau cũng phải còn chỗ theo gate startup. Journal chung
của component có trần scan 256; con số đó không tăng quota của native owner.
History generation được giữ nguyên, chưa có collector cho chuỗi mới.

### Giới hạn cần xử lý trước nghiệm thu RL09

- Nếu reboot xảy ra sau khi health đổi NOR nhưng trước khi last-good commit,
  hiện chưa có đủ bằng chứng stable NOR để tự phục hồi qua boot mới. Nhánh
  này fail closed. Phép thử publish cuts hiện chứng minh recovery cùng boot.
  Cần proof chuẩn bị trước NOR effect hoặc transaction tương đương để xử lý
  cả receipt/staging dở mà không tin mù vào NOR sau reboot.
- Sau khi một slot đã confirm, fallback sang slot còn lại cần health/recovery
  có lineage phù hợp. Chuỗi revision hiện chỉ nhận cùng slot; không suy ra
  hỗ trợ rollback sau confirm từ ca fallback trước lần confirm đầu tiên.
- Retention/GC generation, image/runner QEMU v4 và migration dữ liệu thực
  chưa được nghiệm thu. Kết quả component/cross-build được ghi riêng ở
  checkpoint, không thay bằng chứng boot A→B→A hoặc HIL.

### Kết quả checkpoint last-good ngày 03/12/2026

Targeted Debug đạt **123/123** và ASan/UBSan đạt **123/123**, gồm 80 ca
source/journal, 28 reader và 15 candidate. Source/reader chạy UID 65534.
ASan bật `detect_leaks=1:halt_on_error=1`, UBSan bật `halt_on_error=1`.
Các vector mới kiểm health của candidate/fallback ở cả hai chiều slot,
cold boot tiêu thụ counter, bắt buộc last-good trước B→A, chuỗi revision,
record lịch sử bị sửa và năm điểm ngắt publish proof trong cùng boot.
Hai CTest process contract đạt **2/2** ở cả Debug/ASan, bao gồm bốn Python
case của full owner và một case installer/trial. Python measurement và
candidate verifier đạt **24/24**. Không chạy lại full matrix.

Cross-build incremental của health owner, installer và trial xuất ELF64
AArch64. Đo note từ binary owner thực xác nhận version 4 với bảy format.
Parser baseline `f3f402c` và parser hiện tại trả cùng metadata legacy khi
đo cùng ELF native đã strip. Kiểm 34 hash source và `ninja -n` trên ba cache
xác nhận artifact hiện hành. Evidence ở
`build/evidence/ota-c3c3.2-last-good/`, gồm log, `sources.sha256`,
`arm64-artifacts.json`, `arm64-reader.json` và
`legacy-reader-compatibility.json`. Base commit `f3f402c`, code còn cục bộ.

Đây là checkpoint component và cross-build. Chưa chạy luồng last-good v4
trên guest. Tiếp theo xử lý recovery qua reboot khi proof chưa commit,
retention generation và rollback sau confirm, rồi kiểm OTA hai chiều trên
QEMU ARM64 256 MiB với hai Ethernet WAN/LAN. COW migration vẫn là gate RL09.

## Prepared health-proof — component lưu trước effect

`rauc_health_plan_record.hpp` định nghĩa format LAB
`sbk.edge.qemu.health-plan` version 1. Plan gồm NOR preimage và
`expected_last_good`. Phần expected pin install/activation, exact health
intent, boot, operation, slot và cặp image như last-good hiện có. Hash receipt
trong expected là hash của receipt recovery xác định trước, có
`reconciled=true` và `observed_exit=null`. Nó mô tả kết quả dự kiến, chưa
chứng minh child đã chạy hoặc NOR đã thay đổi.

Preimage stamp chuẩn hóa cả hai counter để nhận biết bootloader tiêu thụ
lượt khi chưa có health effect. Hash vẫn giữ boot order, marker, mọi biến
khác và phần đuôi erase sector sau khi kiểm CRC/layout. Phép đo nhận được
thứ tự candidate-first khi root đang chạy fallback. Hash NOR cho install
và activation giữ quy ước hiện có.

`classify` yêu cầu actual observation, đúng slot và cả hai image, cùng bằng
chứng child đã quiesce. Nó phân biệt ba kết quả.

- `confirmed` cần NOR khớp expected last-good. Cùng boot phải khớp nguyên
  sector; boot khác phải giữ stable hash và giảm counter của slot đang chạy,
  giữ counter còn lại. Hai stamp observation phải đo từ cùng sector/vai trò.
- `no_effect` cần preimage nguyên vẹn. Qua reboot phải giảm counter của
  chính slot đang chạy và không tăng counter còn lại; chỉ giảm counter của
  slot khác không đủ bằng chứng.
- `unresolved` không tạo receipt hoặc last-good, không cấp thêm lượt ghi.

`resolve` chỉ trả receipt/proof khi plan đã bind lại với exact evidence và
readback là confirmed. Nếu receipt gốc hợp lệ đã có, giữ nguyên bytes và hash
của nó. Nếu chưa có, tạo bytes recovery đã pin trong plan. Proof vẫn ghi boot,
operation và NOR của lần xác nhận cũ, kể cả khi observation được đo sau reboot.
Boot mới vẫn cần health gate và admission riêng để xác nhận sức khỏe hiện tại.

`rauc_health_plan_journal.hpp` lưu `health-plan-OP.json` dưới cùng owner lease.
File phải bind với install/activation đã commit và health intent đã có trên
disk. Revision sau yêu cầu predecessor last-good bền vững, đúng hash, khác
boot và cùng slot. Không tạo plan mới khi health tương ứng đã commit.
Publish dùng `.next`, fsync file, rename không thay đích rồi fsync directory.
Stage chỉ được tiếp tục khi bytes là prefix của cùng plan. Target và stage
cùng tồn tại, file sai quyền/type, stage khác hoặc GC đang dở đều bị từ chối.
PlanStore chừa hai entry cho receipt và last-good trong trần native 128.

### Checkpoint component ngày 03/12/2026

Debug **96/96**, strict ASan/UBSan **96/96**, đều dưới UID 65534. Có 16 ca mới
cho codec, hai chiều slot/candidate/fallback, counter qua reboot, receipt
thiếu/đã có/sai binding, quota, predecessor, staging xung đột và năm điểm
ngắt publish. Dùng cùng binary component để hồi quy NOR/install/activation
và last-good. Evidence và source hashes tại
`build/evidence/ota-c3c3.2-health-plan/`. Chỉ incremental build target
`sbk-edge-root-reader-source-tests`, không lặp full matrix.

Ở checkpoint component ban đầu này, code chưa được gọi bởi native scoped writer/Owner. Note generation
vẫn v4 với bảy format; inventory native tiếp tục reject file plan để tránh
mở writer trước khi đường đọc/recovery sẵn sàng. Chưa có cross-build hoặc
QEMU mới cho component plan. Checkpoint này chưa đóng khe hở reboot của
luồng native đã mô tả ở trên.

Bước tích hợp cần callback durable intent → durable plan → grant, receipt
publish/recovery nguyên tử và reader floor chứa plan ở cả current/fallback.
Recovery qua reboot phải giữ nguyên scope cũ, kiểm image/hardware/config/data,
không yêu cầu digest có boot cũ bằng digest boot mới và không dùng proof cũ
để cấp grant mới. Nhánh no-effect qua reboot cần terminal evidence có actual
boot/NOR; không ghi raw hash cũ thành observation hiện tại trong outcome v1.
Quota fresh health sẽ phải chừa năm entry thay vì bốn, giữ quota legacy riêng.

## Native planned health v5 và phục hồi publication

Owner config v4 đã nối PlanStore vào RAUC Instance. Scoped intent/receipt
version 5 đánh dấu protocol bắt buộc durable plan trước grant. Các mode
legacy tiếp tục dùng v4. Parser và assembler vẫn kiểm đầy đủ original request,
admission, requester, health sequence/window và exact action theo slot.
V5 thiếu một trong hai callback prepare/persist bị từ chối trước truy cập
device hoặc journal.

Trình tự ghi là intent v5 nguyên tử → plan nguyên tử → kiểm lại original
window/native context/requester → grant cho child → child quiesce và đọc lại
NOR → receipt nguyên tử → last-good → công bố confirmed cho Main. Intent,
receipt và plan dùng `.next`, fsync, rename không thay đích và fsync directory.
Receipt v5 được resolve bằng readback với bytes xác định trước trong plan,
`reconciled=true`, `observed_exit=null`. Không lấy completion ACK làm bằng chứng
effect. Duplicate intent/plan không mở một fresh grant.

NativeSource đo preimage/proposal dưới cùng lease, kiểm full sector/tail,
scope biến và image/slot trước chuẩn bị plan. Ở startup, Owner lấy lease mới
trước khi spawn writer, đo lại root readonly, hai image, kernel/app/process,
hardware/config/data và reader floors rồi mới phục hồi file. Lease mới chỉ
lấy được khi writer cũ đã nhả, không dùng flock trên descriptor chia sẻ làm
quiescence. Danh sách intent được chụp có giới hạn trước mutation, tránh
đếm lặp file mới trong khi duyệt thư mục gần quota.

Khi NOR đã khớp planned postimage, recovery hoàn tất receipt và last-good kể
cả sau cold boot tiêu thụ counter. Proof giữ operation, boot, context và hash
NOR của lần health cũ. Nó không xác nhận sức khỏe của boot mới. Digest native
cũ được bind với admission protected của boot cũ; hardware/config/data và
image được đối chiếu riêng với actual source mới. Không yêu cầu hai digest
chứa boot ID khác nhau bằng nhau. Admission và probation cho boot mới giữ
luồng riêng.

Outcome v2 của `sbk.edge.nor-guard-lab-no-effect` giữ scope intent gốc và thêm
`observation` với boot thực, slot đang chạy, `measurement_slot`, cặp image,
NOR và plan hash khi có. Image/counter trong observation lấy theo vai trò
measurement_slot. `unchanged_observed` cần preimage được chứng minh không đổi;
qua reboot, counter của slot thực sự boot phải giảm và các counter không tăng.
Điều này nhận được fallback trước health effect mà không confirm nhầm slot
khác. `not_granted` chỉ dành cho intent v5 chưa có durable plan; marker không
được chỉ tới operation đó. Intent v4 thiếu plan không được suy ra là chưa grant.
V1 legacy giữ điều kiện raw preimage cũ, không ghi hash cũ thành observation
mới trong v2.

Intent `.next` chưa publish không thể có grant theo protocol v5 và được xử lý
trong recovery đã kiểm context. Plan `.next` được bỏ/resolve theo nhánh chưa
grant. Receipt `.next` phải là prefix của canonical receipt cùng scope. Outcome
stage hoàn chỉnh giữ bằng chứng cũ nếu bind hợp lệ; partial stage được xử lý
sau actual no-effect readback. Staging không mở install gate. Plan đã no-effect
vẫn đọc được sau khi slot dự phòng confirm hoặc generation khác tiến lên.

Base note vẫn version 1 với sáu format, nâng scoped intent/receipt range tới
5 và outcome tới 2. Generation note version 5 có tám format, thêm health-plan
v1. Parser đo được declaration v1–v4 để phân loại; writer guarded yêu cầu note
mới từ cả current và candidate. Inventory kiểm exact plan/evidence, receipt,
outcome và last-good; các intent chưa terminal/proof và staging giữ pending.
Root health gate có thể phục hồi pending đã kiểm, install gate tiếp tục đóng.

Preflight và activation còn yêu cầu candidate khai báo writer cho đủ tám
format generation. Read compatibility đơn thuần không chứng minh candidate
có thể persist health/proof sau boot. Giữ phép đánh giá read compatibility
riêng cho consumer; không dùng nó thay điều kiện cấp phép install/activation.

Quota generation fresh health giảm xuống 123 entry và pre-install là 117.
Sáu entry disarm/install/activation cộng năm entry admission/intent/plan/
receipt/last-good nằm trong trần 128. Legacy retention giữ ready limit 124.
Đây là quota metadata entry, chưa là reservation dung lượng/inode trên storage.
Collector generation và kiểm storage fault vẫn là các gate tiếp theo.

### Checkpoint native integration ngày 03/12/2026

Các group chọn lọc đạt **221/221 Debug** và **221/221 ASan/UBSan**. Gồm 120
source/journal, 29 reader, 19 retention legacy, 15 candidate, 29 effect và 9
scope. Source/reader/retention chạy UID 65534; scope chạy root để kiểm child
UID 21005/pidfd. ASan bật leak detection và halt-on-error, UBSan halt-on-error.
Hai process contract đạt **2/2** ở cả Debug/ASan, Python measurement/verifier
đạt **24/24**. Có 24 ca source mới, gồm 20 publish cuts trên bốn phase và
fallback trước grant, cùng một scope gate v5 mới. Regression writer-floor
kiểm thiếu writer ở từng format trước install. Không chạy full matrix.

Ba executable installer/trial/full owner cross-build ELF64 AArch64 đạt. Đo
binary owner thực xác nhận note generation v5/tám format và base ranges mới.
Parser baseline `f3f402c` và parser hiện tại đo cùng kết quả base metadata trên
cùng ELF native đã strip; điều này không cấp khả năng đọc scoped v5 cho binary
baseline. Actual reader ranges vẫn quyết định compatibility trước write.
Sau sửa collection của NativeSource, chỉ owner cần compile lại trên ba cache;
chạy lại process contract của binary cuối và dùng lại group Debug có input
không đổi. Sau writer-floor fix, build lại target phụ thuộc và chạy lại
source/reader/candidate cùng process contract ở Debug/ASan; dùng lại 57 ca
effect/scope/retention có input không đổi.

Evidence, 48 source hash, log và phép đo artifact ở
`build/evidence/ota-c3c3.2-native-health-plan/`. Source cục bộ trên `f3f402c`,
chưa commit/push hoặc có hosted CI mới. Code native đã nối và đã compile;
positive device/boot flow v5 chưa chạy trên guest. Không coi process contract
từ chối host invocation là bằng chứng ghi NOR/boot A/B đạt.

Tiếp theo đóng gói reader/config/runner khớp v5, kiểm first install, health,
cold recovery và OTA hai chiều trên QEMU ARM64 256 MiB, hai Ethernet WAN/LAN.
Retention generation, rollback sau confirm và COW migration còn mở. Các ca
fallback trước grant ở checkpoint này không đóng gate rollback sau confirm.
Admission v1 đã chuyển sang publication nguyên tử ở checkpoint bên dưới.
Reader-first rollout từ các declaration cũ và reservation storage vẫn cần
evidence riêng trước đóng RL09.

## Publication nguyên tử của admission và runtime identity

`rauc_atomic_file.hpp` tạo inode chưa có tên bằng `O_TMPFILE`, ghi đủ bytes,
fsync file rồi `linkat(AT_EMPTY_PATH)` không thay đích và fsync directory.
Owner gọi qua `protected_write` cho admission persistent và identity trong
`/run`. Không đổi bytes JSON v1, reader declaration, tên record hoặc dependency.
Publisher không cấp owner lease; caller vẫn serialize theo lease hiện hành.

Trước link, mọi interruption chỉ để lại inode vô danh, kernel thu hồi khi
descriptor đóng. Sau link, tên chính chỉ trỏ tới file đầy đủ. Startup gặp
record hợp lệ đã có sẽ kiểm exact bytes, owner, mode 0600, regular file,
nlink 1 và named inode rồi fsync file/directory trước khi dùng. Việc này hoàn
tất durability khi tiến trình cũ dừng giữa link và directory fsync. Không
ghi đè file, symlink hoặc FIFO đã có; file hỏng do writer cũ tiếp tục bị chặn.

Giới hạn publication là 4 KiB, leaf 128 byte trong directory đã được neo và
không cho group/other ghi. Filesystem không hỗ trợ primitive bị từ chối,
không fallback sang direct write. WSL hỗ trợ anonymous create/link ở root
và UID 65534; hỗ trợ ext4/tmpfs trong guest phải được kiểm ở checkpoint QEMU.

Checkpoint ngày 03/12/2026: **136/136 Debug + 136/136 ASan/UBSan**, UID 65534,
gồm 16 ca publication mới. Fault tests ngắt bằng exception và `_exit` ở sáu
phase, có partial body thực, kiểm absent/complete và restart/synchronize.
Owner process contract **1/1** ở mỗi build, cross-build Owner ELF64 AArch64
đạt, note generation giữ v5/tám format. Evidence và 49 source hash tại
`build/evidence/ota-c3c3.2-atomic-admission/`. Đây là kiểm component và contract
host; chưa là bằng chứng power-cut guest hoặc eMMC. Không chạy full matrix,
chưa commit/push hoặc có hosted CI mới cho scope này.

## Runner reciprocal generation trên QEMU

`run-ota-signed-install-lab.py --generation-lab` gọi `ota_generation_lab.py`,
dùng cùng kernel/module/sysroot và các builder LAB đã pin. Mode này yêu cầu
gateway package v2, full Owner v5, installer, trial helper và guard launcher.
Không kết hợp với mode trial/fault/limited-reader legacy. `--prepare-only`
chỉ hợp lệ với generation và dừng sau khi tạo image/bundle/manifest.

Packager tạo A0, B1, A2 với release marker riêng, hai bundle verity có chữ ký
LAB và `sbk-release.json` riêng pin job/image. Đây là release descriptor LAB,
không thay release manifest production. Policy v4 trên payload readonly pin
bundle, release và image; init bind policy vào placeholder của rootfs. Proof
provision A0 ở cùng volume payload readonly pin hash A0. Secret signing key
chỉ nằm ở thư mục private ngoài guest. Image chứa CA public và key LAB tách
biệt sản phẩm.

Hai file disk A/B của host được mở writable; init kiểm đúng serial và slot
từ cmdline, đặt block root hiện tại readonly và block đích writable trước
native measurement. Rootfs mount readonly đơn thuần không thay BLKROGET.
Bootloader load kernel từ chính slot đã chọn. Mỗi bước là một process QEMU
256 MiB với đúng hai NIC WAN/LAN; tắt VM hoàn toàn giữa các boot.

Chuỗi dự kiến gồm A0 install/activate B1, B1 confirm, cold B1 confirm rồi
install/activate A2, A2 confirm và cold A2 confirm. Provision A0 chỉ dùng
file health gate cho readiness của service, không tạo native health marker
trước bootstrap proof. Các source sau hoàn tất native health/last-good trước
khi gọi installer generation kế. Installer và native Owner lấy lease tuần tự.

`gateway_generation.py` lưu progress của scenario ngoài NOR authority. Trước
tiến bước, harness yêu cầu receipt thực và last-good từ Owner. Host verifier
đối chiếu boot ID, kernel/slot/counter, RAM/NIC, cặp image, health v5, chuỗi
last-good và persistent owner/identity; cuối run hash độc lập các disk và NOR
tail khi VM đã dừng. Progress file không cấp quyền install hay xác nhận OTA.

Package runtime cache chỉ tái dùng binary ứng dụng/stdlib được manifest pin.
Toàn bộ module integration đã khai báo được overlay từ cùng worktree, cộng
module generation mới; `inputs.json` lưu hash từng source thực sự đưa vào
image ký. Không trộn một entry script mới với helper cache cũ. Lượt guest
đầu ở `build/evidence/ota-generation-v5/r1/` đã phát hiện chính lỗi closure
này trước install; đã sửa packager. Output lỗi được giữ để truy vết.

Kiểm observer/step/script/resume có chín regression Python và được đăng ký thành
`ota-generation-lab-policy`; fixture không là chứng cứ physical OTA. Kết quả
positive guest được ghi riêng sau khi chạy đủ chuỗi. Retention generation,
fallback sau confirm, storage-fault matrix, reader-first rollout và migration
COW vẫn là điều kiện mở của RL09.

### Lineage qua actual U-Boot saveenv

R2 cài B1 và đọc lại đúng image, cấp một lượt trial rồi actual boot B. Native
health từ chối lineage. Audit trên image VM đã dừng cho thấy boot script cũ
saveenv cả `sbk_selected`, `sbk_root`, `sbk_kernel_device` đã đổi theo slot.
Khôi phục riêng ba giá trị A trong phép đo offline tái tạo đúng stable hash
activation; xem `build/evidence/ota-generation-v5/r2/lineage-audit.json`.

Mode generation truyền `transient_scratch=true` qua `paired_boot` tới
`boot_script`. Ba biến dùng assignment local Hush, không lưu vào environment
persistent. Counter và marker vẫn được saveenv; hash native vẫn giữ mọi biến
khác. Script legacy mặc định giữ nguyên. Đây là sửa integration bootloader
LAB, không nới contract kiểm chứng NOR hoặc thay format journal/note. Actual
chuỗi reboot sau sửa được kiểm ở fresh run; R2 không được ghi là health pass.

### Nhận lại kết quả khi phản hồi confirmation đến muộn

R3 vượt lineage, ghi/readback health v5 và persist last-good, nhưng Main fence
channel sau original window 500 ms rồi thoát. Root không được mở lại grant
chỉ vì mất phản hồi. Audit journal thực phải replay ext4 trên một bản sao
file riêng sau khi VM đã dừng; đọc debugfs trực tiếp filesystem chưa replay
có thể chưa thấy metadata đã commit trong journal. Original image được giữ
nguyên và đối chiếu hash. Evidence R3 có raw intent/plan/receipt/last-good,
NOR quiescent và thông tin rõ phần Main phase vẫn là fixture từ console.

`confirm_gateway` ở mode generation cho phép đúng một restart Owner/Main sau
khi attempt cũ đã reaped. `committed_resume` lấy owner lease mới, đọc file có
owner/mode/nlink/size hợp lệ, yêu cầu cùng boot/operation, original Main journal
ở confirm-intent/confirmed, receipt v5 quiesced/readback, plan và last-good
khớp exact hashes, NOR actual đúng postimage. Native Owner mới vẫn xác minh
image, process, config, admission và NOR độc lập; observer không cấp quyền.

Main mới resume journal cũ, `confirm_calls=0`; Root emit resume với actual
receipt version và `physical_dispatches_this_process=0`. Harness kiểm PID Main
đã đổi, native digest/operation/receipt/proof/NOR giữ nguyên. Host yêu cầu một
physical confirmation và handoff đúng scope. Không tăng original deadline,
không tái gửi effect. Thiếu bằng chứng committed, lease chưa nhả, scope khác
hoặc restart vẫn lỗi thì cả scenario tiếp tục fail.

Generation dùng cùng quota fixture 1024 archive record như scenario native
recovery dài; SQLite page/cache budget giữ nguyên. Đây là ngân sách của bài
năm boots/hai installs cùng các owner restarts, không đổi policy production.
Checkpoint component: chín Python case, ba group Debug gồm owner contract,
observer và gateway startup đạt; Owner contract ASan/UBSan đạt 1/1, cross-build
Owner AArch64 đạt. Source/journal cases của admission không đổi được dùng lại.
R4 kiểm actual rejoin và phần còn lại của chuỗi, kết quả partial được ghi ở
mục ngân sách bên dưới; không nhận end-to-end pass từ component/receipt R3.

### Ngân sách request của generation LAB

R4 đã đạt install/activate A→B và native confirmed B. Cold B ghi intent/plan,
nhưng scoped command hết original 500 ms; audit trên journal đã replay và
NOR quiescent cho thấy exact preimage giữ nguyên, không có receipt/proof mới.
Guard không ghi khi quyền đã hết hạn. Nhánh committed-resume không được dùng
để suy đoán đã có effect trong trường hợp này.

`sbk-edge-update-lab --development-boot-confirmation FD JOURNAL` nhận thêm
`--operation-budget-ms=N`, số nguyên 10..1000, không trùng option. Default
500 ms giữ nguyên; Root generation launcher truyền 1000 ms ngay từ khi
request mới được tạo. Bootstrap inspect và owner operations dùng ngân sách
đã khai báo; health expiry vẫn clamp deadline, peer/backend tiếp tục fence
khi hết hạn. Không tăng trần protocol, không cấp lại operation của R4.

Hai executable updater/Owner được gom incremental build ở Debug/ASan/ARM64.
Debug channel/Owner/observer **3/3 group**, ASan/UBSan channel/Owner **2/2**
đạt. Channel fixture kiểm delay 600 ms trong original 1000 ms và reject 9/
1001 ms trước dispatch, giữ default/lost-reply/no-regrant regression. Root
fixture vẫn synthetic trong test này; actual NOR/cold boot phải kiểm riêng.

Package mới `/var/tmp/sbk-edge-generation-package-r5` pin updater sau build,
không dùng lại ELF updater trong package R9. QEMU R5 đã thực hiện bốn boot
đầu trên 256 MiB/hai Ethernet nhưng observer báo sai counter source khi chuyển
từ cold B sang A. Host verifier đã sửa để dùng actual activation receipt hoặc
last-good thay vì counter lúc vào boot; regression 10/10 và revalidation
prefix bốn boot đạt. Cold A còn lại trên đúng image fail trước receipt; chưa
nhận full-sequence pass. Debug trên bản sao regular-file xác định exception
`main channel revoked before grant`; không sửa helper ELF/native gates và
không tính debug vào positive acceptance. Các scope fault/recovery, COW,
retention và production admission vẫn giữ gate riêng. Evidence ở
`build/evidence/ota-generation-v5/r5/`; kết quả partial của R4 giữ ở `r4/`.

### Snapshot journal cho các lượt đọc liên tiếp

Debug clone của cold A ghi confirm issued 24189/deadline 25189 ms; native
check bị từ chối đúng 25189 ms. Chưa có receipt mới. Root giữ nguyên original
window và Main fencing; các log input/config ở thời điểm này không tự chứng
minh file cấu hình đã bị sửa.

`rauc_install_journal::Journal::snapshot()` trả State sở hữu giá trị từ một
full scan có kiểm lease, tên file, toàn bộ history và binding như các accessor
cũ. Native plan preparation lấy install/activation/good từ một snapshot;
prepare lấy latest/good từ một snapshot mới. Recovery, generation capture
và activation inspection cũng gộp các lượt đọc liên tiếp trong cùng lease.
Không giữ view qua mutation để cấp quyền cho operation sau. Các method ghi
và before-grant gate vẫn quét/kiểm trạng thái thực tại boundary của chúng.

Thay đổi này giảm ba full scan thừa trong bước chuẩn bị plan, không thêm
cache persistent, bỏ record check, đổi payload/version hoặc gia hạn request.
Hai regression kiểm view sở hữu độc lập, refresh thấy publication mới và
refresh từ chối historical proof bị đổi dù đã từng đọc bản hợp lệ. Nhóm source/
journal đạt **138/138 Debug + 138/138 ASan/UBSan**, UID 65534, bật leak detection
và halt-on-error. Owner contract **1/1** ở cả hai build. Ba helper install/trial/
Owner cross-build ELF64 AArch64; đo actual Owner note v5/tám format. Đối chiếu
72 source hash, ba selected build cache không còn pending. Evidence tại
`build/evidence/ota-generation-v5/snapshot-scan/`. Fresh QEMU R6 đã khởi chạy
với đúng helper cohort này; chưa nhận kết quả chuỗi năm boots.

### Memoization của codec LAB theo exact bytes

R6 terminal fail sau ba boot đã được host xác minh, cả hai signed install/
activation đã chạy. Native A có plan nhưng thiếu receipt; audit NOR quiescent
khớp exact preimage A0/B3. Snapshot grouping là tối ưu đã kiểm ở component,
chưa giải quyết đủ positive sequence. Giữ nguyên fail status và evidence R6.

Parser record LAB thêm bộ nhớ kết quả validation thuần theo `(bytes, Kind)`.
Chỉ record đã qua đầy đủ schema, duplicate/depth/event/size bounds và canonical
context mới được ghi nhớ. Hit parse lại đúng bytes thành JSON mới cho caller,
không chia sẻ DOM mutable. Miss hoặc byte/Kind đổi đều đi qua validation đầy
đủ; record sai không chiếm cache. Kind ngoài tập đóng bị reject.

Cache theo thread, FIFO tối đa 128 key, mỗi key tối đa 4096 byte: trần logical
key bytes 512 KiB, cộng metadata/allocator của STL; đây không là hard RSS bound.
Không cache file descriptor/stamp/quyền, reader floor, native health hoặc
deadline. Các tầng đó vẫn đọc/kiểm thực tại boundary hiện hành. Không dùng
cache làm authority hoặc lưu xuống disk. Plan prepare dùng một fresh snapshot
cho binding và revision trước mutation, không nhận snapshot từ caller.

Đợt này đạt coverage **181/181 Debug + 181/181 ASan/UBSan**: 33 parser, 139
source/journal, tám scope chạy UID 65534 và một requester cần root chạy riêng
ở cả hai build. Owner contract 1/1 mỗi build; sanitizer bật leak detection và
halt-on-error. Năm helper cross-build AArch64, Owner v5/tám format; 72 input
hash và ba selected cache không pending. Không nhận cả chín scope là một lượt
UID 65534, vì ca requester được bổ sung riêng.

Benchmark host dùng mười biến thể từ năm record R6 thực, 300 lượt mỗi biến
thể: full validation 758283 µs, hit 63301 µs (8,35%), giữ 26961 byte key. Harness
O2 dùng channel codec Debug; không dùng số này làm timing QEMU/board. Source
manifest `9d0fca002977619dba22cfd546ed73c3706078d8680c8a1d7348bfe373cfd836`,
evidence tại `build/evidence/ota-generation-v5/byte-validation/`. R7 dùng helper
cohort mới, updater bytes giữ nguyên và đã đạt năm boots A0→B1→cold B1→A2→cold
A2, terminal 0 sau 954,803 giây. Bốn native/Main confirmation giữ original
1000 ms window, mỗi effect một lần; không cần transport resume. Post-run audit
kiểm exact proof chains, image hash, persistent pair và actual NOR A3/B3/order
`A B`, không pending staging. [Báo cáo và giới hạn](ota-reciprocal-qemu-checkpoint.md).
Gate RL09 và production admission vẫn giữ mở.

Chuỗi năm boots không phải nghiệm thu latency tại trần history 128 entry.
Sau khi chốt fallback/retention, cần kiểm original request window tại high-water
history được hỗ trợ, đồng thời có storage pressure và cold boot. Không suy
hard RSS hoặc deadline trên eMMC thật từ logical cache bound/benchmark host.

### Mô hình quan sát fallback sau confirm

Đang triển khai bước mô hình của
[fallback plan](ota-post-confirm-fallback-plan.md); chưa nối native writer.
`rauc_fallback_record.hpp` có observation v1 riêng, pin raw previous last-good,
install/activation, boot khác, chuyển từ installed target sang installed source,
hai image và NOR trước health. Evidence kiểm cả health intent/receipt của proof
trước; chỉ hash cùng generation hoặc một stamp caller cung cấp không đủ.

`rauc_install_nor::observe_fallback` đọc/kiểm sector trong memory: candidate
phải hết attempt, source đã tiêu thụ attempt, order vẫn giữ slot đã confirm
trước. Khôi phục đúng counter của source để đối chiếu stable SHA cũ; không
bỏ qua marker, biến lạ, padding/CRC hoặc tail. Refactor canonical digest dùng
chung với stamp cũ, giữ phép hash của install/activation/health hiện hành.
Không ghi NOR hoặc cấp grant trong component này.

Observation chỉ có thể ràng buộc fresh health intent v5 đúng boot/job/running
image và preimage. Completed source proof phải giữ failed-candidate counter
bằng 0, pin revision/hash trước và có đầy đủ health receipt. Đây là local
recovery health, không báo candidate của install job thành công. Không cho
switchback cùng generation về candidate hỏng.

Reader inventory/journal/native admission vẫn ở note v5/tám format; chưa khai
writer cho observation và chưa publish record này vào guest. Đường cũ tiếp
tục chặn cross-slot last-good và unknown format. Test mới kiểm hai chiều,
counter, CRC/padding/tail, serialization/raw binding, codec bounds, health
binding, immutable history và fail-closed của writer cũ. Kết quả kiểm pending.

Bước mô hình codec/NOR đã đạt 151/151 Debug. Bổ sung guard literal NUL của
base record codec sau khi binary cũ nhận JSON kèm NUL/suffix trong probe. Bản
sửa đạt 151 source +34 codec =185/185 Debug, UID 65534; valid JSON/format giữ
nguyên. 73 input/source ZIP ở
`build/evidence/ota-post-confirm-fallback/model/`, manifest
`1c9e724f6017cf49d7617ce1e51c40369f4530f9ee406f310d3d3fcd511a7791`.
Đây là cohort trước bước journal; ASan/ARM/QEMU chưa được build lại cho scope
mới. R7 thuộc cohort đã đóng băng riêng, không nhận là QEMU fallback pass.

Journal đang nối qua `FallbackPolicy::supported` opt-in; mặc định reject giữ
nguyên. `rauc_fallback_journal.hpp` là component publisher không cấp effect,
dùng descriptor/lease và O_TMPFILE/fsync/no-replace. Observation pending chặn
next generation, cross-slot good phải consume exact record cùng boot và full
health evidence. Nhiều source boot phải tiêu thụ counter giảm dần; chỉ boot
có counter thấp nhất còn pending được commit. Một source khỏe đã phục hồi có
thể cold boot cùng slot và trở thành source cho install tiếp. Native writer,
reader declaration và QEMU observer chưa nối. Journal component đạt 167/167
Debug UID 65534, gồm sáu publication cut, lease/permission, immutable/referenced
record, quota-only fixture, pending/counter ordering, cold source và next
generation. Dùng lại 34 codec test có input không đổi/no pending target; tổng
coverage Debug 201. Không nhận capacity-only fixture là complete native
inventory hoặc exception cut là physical power-cut.

Evidence mới ở `build/evidence/ota-post-confirm-fallback/journal/`. Native
helpers/ASan/ARM chưa rebuild cho scope này, không stage ELF cũ với source mới.
Full metadata reader, prepared health-plan/cross-slot historic recovery,
native admission/digest, job recovery status và QEMU còn ở đợt tích hợp kế.

### Prepared health và phục hồi proof lịch sử sau fallback

Checkpoint tiếp theo đã nối `rauc_health_plan_journal` với policy fallback
opt-in mặc định reject. Prepared plan chuyển slot phải có observation cùng
boot, full previous health/install/activation, exact previous revision/hash
và exact preimage. `rauc_health_plan_record::follows` dùng chung ở file owner
và inventory. Trước publication mới, pending fallback chỉ nhận source boot
có counter thấp nhất; không cho candidate renewal hoặc boot source cũ vượt
boot mới. Load một plan cũ không phải quyền cấp effect lại.

Inventory có chế độ `fallback_install` chỉ đọc, kiểm namespace và full history,
plan/pairing bằng cùng quy tắc. Facts đánh dấu observation tồn tại; predicate
reader floor hiện hành từ chối facts đó vì note v5 vẫn chỉ có tám format.
Không coi inventory đọc được format là native writer đã được enable. Các
caller native hiện chưa chọn mode này hoặc publish observation.

Historical effect là trường hợp NOR đã nhận health effect ở boot cũ nhưng
receipt/last-good chưa commit xong, sau đó U-Boot hết attempt và chạy slot kia.
`rauc_install_nor::historical_health_stamp` kiểm CRC/layout/sector đầy đủ,
order, marker operation/boot gốc, planned-slot counter bằng 0 và other-slot
counter đã giảm. Chỉ restore other counter về giá trị trong planned proof
để so stable hash; giữ marker, biến khác và tail. Images được bind riêng với
plan; không quiesced hoặc readback sai vẫn unresolved. Không hạ trường hợp
đã effect thành no-effect để bỏ staging.

Classifier có kết quả `historical_confirmed` riêng. Recovery publish receipt
và proof cho **boot/slot/effect gốc**, không xác nhận boot hiện tại hoặc dispatch
effect mới. Caller native đã nối phép đo này ở generation capture và pending
plan recovery; vẫn kiểm full images, live process/config/data context và
reader gate trước publication. Event `uboot_planned_health_recovered` bổ sung
`origin_slot`, `origin_boot_health_confirmed`, `current_boot_health_confirmed`;
`phase=historical_confirmed` luôn giữ current-boot flag false. Không sửa terminal
install job hoặc dùng proof candidate cũ làm recovery health của source.

Debug đạt **192/192** source/journal UID 65534, gồm hai chiều, wrong image/
marker/counter/CRC/tail, exact predecessor/preimage, superseded source và 15
exception cuts quanh plan/receipt/historical proof. Dùng lại 34 codec test
không đổi/no pending: coverage Debug 226, Owner contract riêng **1/1**.
Đây là component/temp-file và kiểm contract trên host; caller native mới chỉ
compile, chưa có actual historical fallback trên QEMU. Không nhận exception
cut là power-cut vật lý. Source ZIP 74 input đã round-trip; manifest SHA
`7e0bf4729daaf6226ccef25b6bf2580ede7a27f883e092ef20f580dbe72d1920`,
evidence `build/evidence/ota-post-confirm-fallback/prepared/`.

Đã đo Debug Owner thực sau strip: note v5/tám format, chưa advertise observation.
ASan/ARM helpers chưa rebuild cho scope mới. Tiếp theo nối observation native
admission/digest qua restart, ninth-format reader floor C++/Python và recovery
incident trước fresh QEMU 256 MiB/hai WAN-LAN NIC. Reader-first rollout, COW,
GC/high-water, storage reservation/fault, board/HIL và production vẫn mở.

### Native observation admission và reader floor v6

Đã nối writer mới trong private NOR LAB; chưa nghiệm thu QEMU fallback.
Install note v6 có chín format, thêm `sbk.edge.qemu.fallback-observation` v1;
base note sáu format không đổi. C++/Python nhận diện các note v1..5 theo đúng
tập format cũ, nhưng generation writer mới yêu cầu current và retained/
candidate reader v6 có đủ range, cả khi journal rỗng. Metadata cũ đọc được
không có nghĩa nó được nhận writer mới. Inventory dùng range thứ chín thay
flag tạm ở checkpoint trước và kiểm observation chỉ tồn tại cùng last-good/
activation đầy đủ. Reader-first rollout thực từ image cũ vẫn chưa nghiệm thu.

`capture_sector` tách phép đo component để kiểm state/restart trên host;
native wrapper vẫn cấp boot/root/device scope và sector NOR thật. View đọc
immutable observation **của current boot trước latest-good**, pin SHA canonical
vào native binding. Nếu observation chưa có, chỉ derive từ actual sector và
full previous proof/health/install/activation. Trước effect phải khớp exact
preimage; sau effect phải có prepared current-boot health readback hợp lệ.
Mất observation, đổi preimage, thiếu plan hoặc dùng marker của boot khác đều
không thành admission. Cùng boot giữ binding qua publication/effect/proof và
restart; cold boot tiếp theo dùng proof source nhưng không nhận observation
của boot trước là record hiện tại.

Historical proof chưa commit tạo View `recovery_only`; `binding()` từ chối
tạo admission từ View đó. Owner kiểm actual reader/file/image, process và
config/data context trước khi recovery lưu proof gốc. Sau đó refresh View,
chạy native/reader gate và publish observation dưới lease qua atomic publisher,
kiểm lại actual sector/context rồi mới freeze digest/publish admission. Writer
mới không sửa NOR. Health grant vẫn theo original request/deadline và prepared
intent/plan; operation cũ không được regrant. Nếu context hết hạn sau khi record
đã durable thì Owner dừng, lượt restart phải xác thực lại đúng immutable record.

Install preflight/candidate reader, activation và health Owner đều chọn history
có fallback hỗ trợ rõ ràng. Native floor phải chấp nhận mọi stored/declared
write range; một caller cũ không được bỏ qua observation khi install tiếp.
Pending source health chặn install; source đã khỏe/cold boot có thể làm source
cho generation mới. Không đổi health wire v5, plan/last-good v1, app config,
public UpdateBackend hoặc dependency. Đây chưa là migration dữ liệu COW.

Hai event LAB mới tách incident với install job history:

- `uboot_generation_fallback_observed`: original job/target release/image,
  from/current slot, running image và observation SHA, current-boot health flag
  theo proof thực; có thể là record đã có khi Owner restart.
- `uboot_generation_recovery_health_confirmed`: chỉ sau native readback và
  last-good source commit; giữ target release gốc, running image source,
  operation/observation/proof SHA. `install_job_history_changed=false`, không
  ghi lại terminal candidate job thành kết quả của source health.

Nhánh historical recovery tiếp tục dùng `historical_confirmed` với origin và
current-boot health flags riêng. Event không thay raw evidence/native authority.
Native, floor, restart regression và actual ELF đang được chốt theo checkpoint;
kịch bản target được lập tại [QEMU fallback plan](ota-post-confirm-fallback-qemu-plan.md).

Checkpoint native/floor đã đạt **285 ca C++ coverage ở mỗi Debug và ASan/UBSan**:
197 source/journal, 34 codec, 30 reader floor, tám scope và 14 candidate chạy
UID 65534; hai ca cần root được bổ sung riêng. Candidate batch UID 65534 có
một skip dự kiến, đã được cover bằng đúng root case; không nhận cả 285 là
một lượt nonroot hoặc full project matrix. ASan bật leak detection và
halt-on-error. Debug có tám process/Python contract group đạt; ASan đạt bảy
group ở batch đầu, group effect ban đầu thiếu hai helper executable, đã build
đúng prerequisite và chạy lại focused 1/1 đạt. Giữ failure log gốc, không chạy
lại 197 source case hoặc toàn matrix. Debug/ARM cũng làm mới hai helper này
sau khi dry-run phát hiện stale; Debug effect contract focused đạt lại.

Đã đối chiếu **bảy ELF AArch64**, actual Owner note v6/chín install format và
base sáu format; ba selected cache không pending. Stripped ASan host ELF vượt
packaging cap 128 MiB nên packaging measurement từ chối đúng thiết kế; chỉ đọc
PT_NOTE có giới hạn để kiểm declaration, không nới cap hoặc coi binary đó là
artifact để chạy gateway. ARM release Owner được đo đầy đủ theo cap hiện hành.

74 source input khớp giữa Debug/ASan/ARM, archive round-trip; manifest SHA
`2e1dfaff60863def4158bc24b552cc6035fb2a30465e0d9d6885a28649241564`,
evidence `build/evidence/ota-post-confirm-fallback/native/`. Source cục bộ trên
`f3f402c`, chưa commit/push/CI. Native writer đã nối; checkpoint QEMU mới được
ghi riêng bên dưới. Reader-first rollout/COW/GC/storage fault/board/HIL giữ
gate riêng.

## Fixture fallback 11 boot và clock bootstrap

Đã triển khai marker LAB v2 `post-confirm-fallback-v1`, payload schedule
readonly, ba lần dừng có khai báo trước gateway startup và signed generation
thứ ba. Fixture chỉ đọc actual NOR, lưu tối đa 13 sector snapshot ngoài Root
journal và không ghi counter. Observer host kiểm 11 actual boot/root/kernel/
counter cùng raw records từ ext4 quiescent, prepared plan/intent/receipt/proof,
observation pin, incident và source health; giữ scenario reciprocal v1 cũ.
25 regression Python đạt, gồm ext4 thật cho quyền/namespace và NOR trắng trước
lần U-Boot provisioning đầu. Đây là kiểm harness, chưa là fallback pass.

R1 dừng trước khi chạy QEMU vì verifier đòi CRC trên NOR chưa provision.
Chỉ chấp nhận exact vùng environment toàn `0xff` trước boot đầu; mọi boot sau
vẫn kiểm CRC/padding/tail. R2 dùng lại đúng preparation chưa boot và đã vào A0
(256 MiB, hai MAC, root/kernel A). File updater đạt probation nhưng thoát 4
trong action install đầu; không có boot A0 hoàn tất hoặc fallback pass. Giữ
failure gốc ở `build/evidence/ota-post-confirm-fallback/qemu-r1/` và `qemu-r2/`.

Nhánh exit 4 đang chạy của file updater chỉ xuất hiện khi `LinuxClock::now()`
không lấy được sample. Private `lab_clock.hpp` cho phép tối đa bốn bracket mới
MONOTONIC/BOOTTIME/MONOTONIC nếu bracket bị kéo dài quá 2 ms. Không tái dùng
sample cũ, tăng ngưỡng, đổi suspend policy hoặc gia hạn operation window.
Syscall lỗi, timestamp sai/overflow hay clock lùi vẫn từ chối ngay; hết bốn
lần vẫn fail closed. Cả file backend và channel CLI dùng cùng helper. Không
đổi public UpdateClock/API, schema, wire, journal hoặc production authority.

Checkpoint clock: **34/34 C++ Debug và 34/34 ASan/UBSan**, gồm bảy ca mới với
injected clock; mỗi build thêm **2/2 process** file-backend/channel đạt. ARM64
incremental updater đạt, selected targets no-pending, không full matrix.
Evidence `build/evidence/ota-post-confirm-fallback/clock/`. R3 dùng package mới
chỉ đổi updater, giữ hash application còn lại và bảy helper đã đo; disk sạch
riêng, không tiếp tục disk R2 có thể đã partial-install. Chưa công bố kết quả
11 boot; RL09/P0 vẫn mở.

## R3 partial install và quan sát health sau confirmation

R3 đã terminal fail sau **826,284 s**. Hai boot A0/B1 qua raw audit; cold B1
đã có scoped confirmation/last-good g1 revision 2 nhưng dừng trong install A2
vì một snapshot `trial_candidate=false`. Không có install-g2 receipt hoặc
activation-g2. Không tính cold B1 là một boot hoàn tất hoặc fallback pass.
78 input, manifest
`d935564d477013855d2c3ee9b469df74a67d10883f534ce212c2b58521469536`,
archive SHA `ade64ac104341853ee0e2378265f4823e728fa1c9f638bac756489441828359c`.

Đã freeze 79 artifact/13 disk hash ở
`build/evidence/ota-post-confirm-fallback/qemu-r3/checkpoint.json`. Replay ext4
chỉ trên bản sao regular file, không sửa journal gốc. Snapshot cho thấy cả
ba service ready/restarts=0; Manager/Runtime healthy, Connector thiếu time view
(`time_ready=false`) trong khi Manager time vẫn valid. Chưa đủ evidence phân
biệt RPC timeout thoáng qua và clock/transport fence kéo dài. Giữ negative
record, actual image/NOR/journal và original exit. Dọn staged duplicates sau
freeze thu hồi 1.689.653.248 byte WSL, 71 file cấp cao nguyên hash/size; không
compact VHDX hoặc xóa shared package.

Private helper `gateway_action_health.py` chỉ áp dụng sau current-slot native
confirmation khi cài inactive slot. Pin PID/restart count của Manager/Runtime/
Connector vào PID vừa được native kiểm. Một outage được chờ tối đa 6 giây
monotonic, không trượt deadline qua các snapshot degraded; healthy tới đúng
cutoff vẫn thất bại. Process exit/PID/restart đổi chặn ngay, tối đa 16 incident
mỗi boot. Kết thúc action phải đợi `trial_candidate` thật trở lại trước action
kế hoặc boot-complete. Emit bounded wait/recovered/failure diagnostic và action
output tail; không có raw config hoặc secret trong diagnostic.

Đây là quan sát phục hồi của LAB, **không** sửa health producer, giữ dữ liệu
time cũ khi lỗi, bỏ native gate hoặc tăng original NOR window. Recovery event
có `native_authority=false`; chỉ native Owner/proof mới xác nhận boot. Nếu
time/health không phục hồi trong bound thì cohort vẫn fail và cần điều tra
transport. Python regression **33/33**, gồm tám ca monitor mới; syntax ba Python
và init shell đạt. C++/schema/flags/ARM artifacts giữ nguyên nên reuse checkpoint
trước, không full matrix. R4 dùng fresh disk và package R3 đã đo; chưa có kết
quả QEMU fallback toàn chuỗi.

## R4 negative và audit sau compact

R4 terminal fail sau 1978,113 s, có tám boot đã raw audit: năm prefix tốt và
ba startup fault đúng lịch. U-Boot tự chọn B1 với A=0/B=2; native Owner đã
publish observation, nhưng boot source chưa hoàn tất health. Không ghi
fallback pass hoặc đổi terminal candidate job history.

Sau khi người dùng compact WSL, đã kiểm 21 retained hash đúng, rồi replay
ext4 trên bản sao regular file và đọc SQLite từ bản sao DB/WAL riêng. Original
journal hash `a54a950cdf26bf514cb78f3590b36a83621bac67b1933d9641ffb141b0539c5e`
giữ nguyên; mọi private disk/DB copy bị xóa sau audit. Evidence
`build/evidence/ota-post-confirm-fallback/qemu-r4/quiescent-failure-audit.json`
và `quiescent-records-2/` không chứa credential export.

Operation `a1a7344f7496f014e3d4e4fa9ebccf14` có durable intent nhưng chưa có
health plan hoặc receipt. Actual NOR khớp exact intent.before, không khớp
intent.after: chưa có bằng chứng health effect. Request issued 30996 ms,
deadline 31523 ms, còn **527 ms**; Root health context valid_until 32517 ms.
Đây là dữ kiện timing/binding, chưa đủ kết luận nơi hết window hoặc model
reject; không gia hạn original request hay regrant operation này để thử lại.

Archive quick_check `ok`, 26 page so với cap 128; có đúng **1024 sample** bằng
configured max_records, cursor=0/expired=0. Quota records đã đầy ở cuối lượt,
không phải bằng chứng SQLite hỏng hoặc page cap quá nhỏ. `archive_ready=false`
có thể xuất hiện sau khi confirmation chờ kéo dài; chưa suy nó là nguyên nhân
đầu tiên. Không tăng quota hoặc bỏ health gate để nhận pass.

Bước kế tiếp: tái hiện `HealthPlanJournal::prepare_native` bằng chính raw
intent/observation/history đã freeze trên host, không grant/effect hoặc sửa
R4 journal. Phân biệt schema/reference với original-window trước khi sửa
source. Nếu model hợp lệ, đo các bước native capture/reader gate/intent/plan
trong original window và tối ưu đúng chỗ; giữ source health, reader, deadline
và no-regrant invariants. Fixture archive/recovery policy được đánh giá riêng,
không dùng điều chỉnh workload thay cho chẩn đoán Root pending intent.

## R4 host probe và timing diagnostic

Probe dùng 35 raw journal record R4 trên bản sao có owner lease riêng đã
make/publish/load health plan g2 revision 3 theo **after stamp giả định**.
Probe đã giả định boot order B A, chưa kiểm proposal thật từ guard; xem
đính chính R5 bên dưới. Original NOR/record
hashes giữ nguyên, không grant hoặc RAUC dispatch. Baseline host tổng probe
108,734 ms; sau tối ưu 107,523 ms trong một lượt. Đây không phải benchmark
hoặc bằng chứng giảm thời gian trên QEMU. Evidence
`build/evidence/ota-post-confirm-fallback/r4-repro/` và `r4-timing/probe/`.

`HealthPlanJournal::prepare_native` dùng cùng một fresh history snapshot cho
model make và private prepare, bỏ lần full scan trùng trong cùng call. Lease,
raw binding/reference checks, next revision, pending fallback/source attempts,
quota và durable no-replace publication giữ nguyên. Public `prepare(plan)`
vẫn tự lấy fresh snapshot; không mở API nhận authority từ caller hoặc cache
history qua operation. Không đổi record format, reader note hoặc migration.

Native Owner có diagnostic `uboot_confirmation_timing` phiên bản 1, tối đa
16 mốc steady-clock lưu trên stack. Mỗi mốc có tên và elapsed microseconds;
event có operation, original issued/deadline, unwinding/truncated và
`native_authority=false`. Chỉ serialize/emit khi confirm return/unwind,
không log I/O trong các hook mark. Lỗi diagnostic không đổi kết quả/recovery.
Trace không tham gia quyết định grant, không gia hạn request, không thay
fresh health/reader gates. Các hook vẫn chạy đúng thứ tự trước mutation.

CP0 Debug incremental hai target đã đạt: source/journal 197/197 và Owner
process contract 1/1 (bốn Python case). ASan/UBSan cũng đạt cùng 197 case và
contract; ARM Owner incremental build đạt, cả ba target group no-pending.
Checkpoint thực tế `r4-timing/checkpoint.json`. Các kết quả model/component
này không chứng minh native proposal pipeline hoặc fallback QEMU pass.

## R5 xác nhận order mismatch và sửa phạm vi fallback

R5 đã raw-audit tám boot (năm prefix khỏe và ba startup fault). Boot fallback
B1 tới `prepare_health` nhưng chưa plan durable; trace enter→leave 389,336 ms,
plan_enter→leave 30,230 ms, request window 1.000 ms, unwinding=true. Không dùng
window khai báo để suy thời gian còn lại khi Root nhận request, nhưng trace
đủ khoanh vùng vào native hook trước durable plan. Đã gửi SIGTERM tới exact
verified launcher để dừng sớm sau chẩn đoán, child exit -2 sau 1.738,667 s;
đây không phải natural-timeout hoặc 11-boot pass. Frozen 293 artifact, 13
disk hashes và 79 source inputs tại `qemu-r5/checkpoint.json`, controlled-stop
có record riêng. Giữ nguyên actual NOR/journal/images, không resume cohort.

Audit `r4-repro/proposed-order-audit.json` khôi phục **đúng raw intent.after**
R4 và R5 bằng semantics fw_setenv: key có giá trị đổi được dời xuống cuối; key
không đổi giữ vị trí. Raw after hash khớp duy nhất proposal giữ BOOT_ORDER
A B. `healthy_boot_state` mặc định cố ý giữ order để không hủy pending peer;
nhưng `stamp(after,{B})` yêu cầu B A và từ chối `install NOR primary scope`.
Do đó probe journal trước có after stamp giả định B A đã bỏ sót native hook;
không gọi tối ưu scan hoặc host probe là đã sửa nguyên nhân R4.

Sửa private policy `HealthBootOrder`: preserve là mặc định; nhánh
promote_exhausted_fallback yêu cầu peer counter=0 rồi đưa current lên đầu và
reset riêng current=3, giữ tail/unrelated variables và peer counter. NativeSource
chọn policy duy nhất từ current-boot fallback observation đã bind history/NOR;
request/wire không có boolean chọn policy. Owner truyền cùng policy vào
mark_scoped/guard và native expected proposal, nên strict after stamp được
giữ nguyên. Default legacy/pending-trial vẫn giữ order như trước. Không đổi
record/reader note/schema/dependency, deadline/health/quota hoặc migration.

Regression nối helper→actual encoded sector→strict stamp cho cả A/B, giữ ca
legacy tái hiện rejection, chặn promotion khi peer còn 1–3 lần thử hoặc policy
lạ. Timing thêm entered_monotonic_ms và total_elapsed_us độc lập cap16; chỉ
diagnostic sau return/unwind, không tham gia grant. CP1 Debug và ASan/UBSan
đều đạt 198 source/journal + 11 scope, ba process contract Owner/limited/effect.
ARM helper closure build đạt/no-pending; Owner mới SHA
`91ecb76efeb78098133936e82841860de5bf2f8f5abaa5e64418356cf0ebd1fa`,
sáu helper khác giữ nguyên byte. Evidence `order-fix/checkpoint.json`, không
full matrix hoặc TSan. R6 đã khởi chạy fresh images/package đã đo, source79
manifest `414e007014069d33da47a3e7f975c5dbc375fb2cae14643abb3deea7bf72223a`.
Chưa nhận sửa xong trên QEMU. R6 phải
kiểm đủ 11 boot, không regrant old R4/R5 operation. RL09/P0 vẫn mở.

## R6: order đã qua, window của Main còn bị clip

R6 natural exit1 sau1.211,511s, tám boot qua raw audit. Source79/archive
`bc24ea56d0d5e01580cbf8dfee8c5634b11e3fc57120c4707bf8a2b0cfbb0f3f`,
293artifact/13diskhash giữ nguyên. Quiescent audit có plan nhưng chưa receipt;
NOR khớp before, không khớp after, DB ok và897/1024sample. Audit proposal
khôi phục đúng intent.after với B A: order fix đã đi qua native stamp và
durable plan, không phải lỗi A B của R4/R5.

Main issued34014/deadline34452 (438ms), Root enter34015 còn437ms;
plan durable+457,420ms, unwind+466,193ms trước final grant. Guard deadline
không bị nới. Đã thêm opt-in admission chờ full configured window trước
backend confirm, giữ default và pending/no-regrant. Xem API/ABI, CLI, tests
và package mới trong [technical full window](ota-confirmation-full-window.md).
R7 đã terminal như checkpoint bên dưới; RL09/P0 vẫn mở.

## R7: fallback đã qua, quota của fixture chưa đủ chuỗi 11 boot

R7 natural exit1 sau 1492,210s, chín boot đã raw-audit. Native health của
fallback B1 nhận full1000ms, hoàn tất776,322ms; cold source B1 cũng đã commit
g2r4 trong926,784ms, nhưng dừng trước install A3 hoàn tất. Không có unwind
hoặc pending health trong quiescent audit. Frozen337artifact/13diskhash/
source82 tại `build/evidence/ota-post-confirm-fallback/qemu-r7/`.

Connector archive_ready false quá recovery deadline6s: DB quick_check ok,
1024/1024sample,26/128page, cursor0/expired0. Quota fixture cũ ở200ms chỉ
chứa204,8s ingestion, trong khi cohort dài có tám gateway boot và ba install.
ACK chỉ tiến cursor, không xóa lịch sử trước retention; không sửa quota/
health production để nhận pass. R7 chứng minh actual fallback/source health,
chưa chứng minh đủ11boot hoặc hoàn tất RL09.

Theo [budget fixture](ota-fallback-archive-budget-plan.md), exact marker v2
post-confirm-fallback-v1 được cấp4096record sau native_fixture_scope kiểm
root/ARM64, readonly root/payload, schedule và actual slot/progress. Getter
kiểm rate200ms/flush100ms,128page và retention10ngày giữ nguyên. Legacy
generation/recovery vẫn1024, ordinary512. Budget active600s+64seed cần3064
record; đây là planning margin, không phải deadline hay quyền bỏ health gate.
Capacity/ACK/retention/reopen cần pass real SQLite trước fresh R8; không tăng
page cap/cache/RAM hoặc sửa store/worker/schema. Kết quả ở checkpoint budget.

## R8: post-confirm fallback đạt CP2

R8 natural exit0/1872,426s, raw-audit đủ11boot/3signed install/7native health;
native fallback/cold B1 rồi install/activate A3/g3r1 đã đạt. Freeze452artifact,
13diskhash/source83. Audit private copy DB: quick_checkok,1342/4096record,
32/128page, lineage/cursor/config/profile/identity giữ nguyên. Service-health
incident0; A3 có một transport recovery cùng operation, receipt/good xác minh
thật và physical regrantfalse. Không nhận 0incident là không có transport recovery.

R8 cùng package R7/bảy helper nguyên hash, chỉ fixture budget được thay theo
scope. Chi tiết provenance, sampled RAM, timing A3/return sau window và giới hạn
tại [checkpoint CP2](ota-post-confirm-fallback-qemu-checkpoint.md). Hai slot
đều notev6/chín format; chưa chứng minh rollout reader-first từ O, COW,
GC/high-water/reservation, deliberate fault/power-cut hoặc board/HIL. RL09/P0 mở.

## Nhánh candidate chưa confirm — đang triển khai

Theo [kế hoạch pre-confirm recovery](ota-pre-confirm-source-recovery-plan.md),
generation capture đã thêm classification ephemeral cho original source sau
activation hợp lệ: latest generation chưa có last-good, target hết attempt,
source đã tiêu thụ attempt, actual markers/order/stable NOR khớp receipt.
NativeSource dùng existing exhausted-fallback promotion để source đứng đầu
BOOT_ORDER khi xác nhận; peer lỗi vẫn0. Không thêm persistent record/format
hoặc đổi generation binding, deadline1000ms hay native image/reader gates.
Existing after-effect plan/resume không dùng classification này để regrant.
Regression hai chiều slot, counter/boot/marker/order/tail và proof lifecycle
đạt: incremental Debug hai target, component206/206 (8regression mới) và
Owner process contract1/1group. Evidence `build/evidence/ota-pre-confirm-source/cp0/`.
Đó là component checkpoint trước ARM/QEMU, không full matrix. R8 vẫn chỉ là
evidence post-confirm của source đã freeze trước thay đổi này. ARM Owner sau
đó đã build một lượt, application bytes không thay.

Sau đó R1 đã đạt CP2:5boot/2signed install/3native confirmation, source A0
phục hồi/cold rồi cài và boot B2. Freeze157source/153artifact/12imagehash,
archive676/1024record và pair/identity giữ nguyên. Kết quả cuối cùng cùng
giới hạn tại [checkpoint](ota-pre-confirm-source-qemu-checkpoint.md); R8 không
được đổi nhãn thành test của ELF mới. RL09/COW/reader-first vẫn mở.

Đợt04/12 thêm [COW activation gate](config-branch-activation.md) vào Root callback
sau durable activation intent, trước NOR grant. Default legacy không tự bật COW;
required mode thiếu provider reject. Child deadline được cap theo Manager worker
proof expiry thay vì cố định5s. Native install/trial compile +host refusal đạt,
chưa positive NOR/QEMU cho bytes mới; R1/R8/R9 frozen evidence giữ nguyên scope.
