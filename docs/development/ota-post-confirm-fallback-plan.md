# RL09 — phục hồi sang slot còn lại sau khi đã confirm

Trạng thái: codec/journal, native health/inventory đã triển khai; QEMU R8
đạt CP2 đủ11boot/3signed install/7native confirmation ngày03/12/2026.
Xem [checkpoint và giới hạn](ota-post-confirm-fallback-qemu-checkpoint.md).
Tiếp nối [OTA reciprocal](ota-reciprocal-install-plan.md). Gate reader-first,
COW/GC/reservation và RL09/P0 vẫn mở, chưa nghiệm thu board/HIL.

## Mục tiêu

Sau khi candidate đã confirm nhưng không khởi động được ở lần sau, bootloader
có thể tiêu thụ hết attempt và chạy slot còn lại. Phần mềm phải xác minh đúng
cặp image, hardware profile, dữ liệu và identity trước khi nhận slot phục hồi
là khỏe. Không xóa lịch sử hoặc đổi tên generation để làm cho state hợp lệ.

## Ràng buộc hiện có cần xử lý

- `rauc_generation_source.hpp::capture` thử last-good của slot đã confirm,
  activation lineage và same-boot health resume. Same-boot resume không thể
  thay bằng chứng boot mới của slot còn lại; không nới điều kiện này để cho
  fallback qua gate.
- `rauc_install_journal.hpp::HistoryIndex::verify` yêu cầu revision last-good
  kế tiếp cùng running slot. Vì vậy không thể chỉ append một proof của slot
  khác rồi coi nó là cold boot bình thường. Đây là giới hạn thấy từ source,
  chưa phải evidence chạy guest mới.
- `rauc_generation_source.hpp::health_binding` có thể ràng buộc health của
  source slot với install job nhưng release là image thực đang chạy. Health
  của slot phục hồi đạt không có nghĩa candidate của job đã thành công. Luồng
  job/report phải giữ target release gốc và báo rollback/recovery riêng; không
  chuyển trạng thái candidate thành confirmed chỉ từ local health đó.
- Stamp hiện hành có vai trò source/target. Khi bootloader chuyển slot, hai
  counter có thể cùng thay đổi so với proof cũ. Không bỏ counter khỏi hash
  rộng hơn rồi mặc định mọi NOR khác đều hợp lệ. Cần giữ order, marker,
  layout/CRC, sector tail và toàn bộ biến ngoài tập thay đổi được duyệt.
- History/GC phải giữ proof mà slot phục hồi và branch dữ liệu còn tham chiếu.
  Chốt fallback lineage trước compaction để tránh xóa mất nguồn phục hồi.

## Phạm vi triển khai tiếp theo

1. Thêm regression component ở `rauc_install_record_test.cpp` cho cả hai chiều:
   confirm candidate → bootloader hết attempt → slot còn lại; xác định chính
   xác nơi state hiện hành bị chặn. Các ca sai boot/slot/image/marker/counter,
   journal pending và cặp dữ liệu không tương thích vẫn phải bị từ chối.
2. Định nghĩa proof chuyển vai trò riêng, pin previous last-good, install/
   activation, hai image, boot mới, actual NOR trước effect và giới hạn counter
   của bootloader. Native assembler kiểm bytes thực. Không suy ra native
   admission chỉ từ record do caller cung cấp. Record không cấp effect lần hai.
3. Từ proof đã kiểm, tạo health intent/plan cho slot phục hồi với original
   deadline, readback và publication như luồng đã có. Journal kiểm chuyển vai
   trò bằng bằng chứng riêng thay vì bỏ điều kiện cùng slot vô điều kiện.
   Lần install kế tiếp lấy đúng source image/last-good đã phục hồi.
   Tách trạng thái boot health hiện tại với kết quả install job gốc; kiểm cả
   API/diagnostic/event không báo nhầm release của candidate đã thành công.
4. Nối `rauc_generation_source.hpp`, `rauc_health_native.hpp`, plan/journal,
   reader inventory và observer QEMU; technical docs đi cùng source. Chọn
   version/format và bố trí field sau regression, trước writer. Nếu bổ sung
   format, cập nhật ELF reader declarations C++/Python và đo executable thực.

## Tương thích và migration

Không đổi nghĩa proof cũ để reader cũ hiểu sai. Trước writer mới, cả retained
slot và candidate phải khai báo đọc được format mới và mọi format còn tồn
tại. Cài reader trước, bật writer sau là gate độc lập, không được thay bằng
fresh image đã có đủ readers. Config/profile/credential được giữ theo owner;
schema có COW chỉ được dùng branch có receipt tương ứng. Shared-compatible
không là bằng chứng migration COW đã chạy.

## Kiểm thử và điều kiện hoàn thành

Gom codec, state transition, native binding và observer rồi incremental build
nhóm target. Chạy Debug component; ASan/UBSan chọn parser/lifetime có thay đổi,
process contract và cross-build helper liên quan tại checkpoint tích hợp.
Không lặp full matrix sau từng file.

QEMU ARM64 256 MiB, hai Ethernet WAN/LAN, các disk image regular-file cách ly:
chạy signed install/confirm trước; sau đó làm candidate không khởi động theo
fault fixture khai báo rõ, để bootloader tự tiêu thụ attempt và chọn slot còn
lại. Xác minh actual slot/kernel/boot ID, image hash, NOR, health proof mới,
config revision, archive/cursor và identity qua reboot. Kiểm tiếp một lần
install từ slot đã phục hồi. Thử dừng quanh publication/effect/recovery; không
replay control hoặc cấp lại health effect đã hết hạn. Tách fixture phá boot
khỏi hỏng image không được hỗ trợ; không bỏ image admission để ép test pass.

Chỉ đóng checkpoint khi verifier độc lập và disk/NOR/journal quiescent khớp.
HIL/physical power-cut, tunnel, generation compaction, storage reservation và
production admission vẫn báo riêng. Không ghi block device host/board.

## Bước mô hình trước khi bật native writer

Triển khai codec `rauc_fallback_record.hpp` cho observation v1 và phép đối
chiếu raw NOR trong `rauc_install_nor.hpp`; regression tại
`rauc_install_record_test.cpp`. Record pin generation, previous revision/raw
SHA, install/activation SHA, boot mới, slot cũ/mới, hai image, actual preimage
và stable hash khôi phục. Nó chỉ mô tả một boot đã chọn source sau khi candidate
hết attempt; không là health receipt, grant hoặc kết quả job đã confirmed.

Chỉ cho chuyển từ installed target đã confirm sang installed source. Counter
candidate phải bằng 0; counter source phải đã giảm so với last-good trước.
CRC/layout/padding/tail phải hợp lệ. Tính lại stable hash bằng cách khôi phục
đúng counter source mà bootloader đã tiêu thụ; counter candidate bị loại theo
quy tắc stamp cũ sau khi đã kiểm bằng 0. Giữ nguyên order, markers và mọi biến
khác. Không chấp nhận arbitrary stamp từ caller như bằng chứng native.

Codec/binding kiểm raw previous proof, release/image/slot/boot, fresh planned
health v5 và completed health evidence. Health của source được phân loại phục
hồi, không đổi target release gốc của job. Giữ last-good v1 và đường journal
hiện hành chưa chấp nhận chuyển slot; chưa publish format, nâng ELF note hoặc
cho native writer dùng observation ở bước mô hình. Reader floor/publisher và
Source admission được nối trong đợt sau trước QEMU fallback.

Kiểm CP0 Debug target source/journal trực tiếp để chốt regression hiện hành
và codec/NOR mới. Gom ASan/ARM/process/QEMU sau khi luồng native, floor và
observer đã nối đủ; không chạy ma trận cho riêng codec. Đợt source đi cùng
technical docs/SESSION; không có migration dữ liệu hoặc đổi public API/schema.

### Bổ sung kiểm JSON trọn vẹn

Probe chỉ đọc bằng benchmark binary của cohort R7 đã tái hiện base codec
`boot_effect_record` nhận JSON hợp lệ kèm literal NUL và suffix. Khác với codec
install mới, parser cũ chưa chặn byte NUL; lexer dừng ở đó. Trước khi dùng
record cũ làm evidence của fallback, thêm guard NUL trong full validation và
regression intent/receipt, cả direct parser và memoized parser. Invalid không
được chiếm cache. Không đổi JSON hợp lệ, wire/version hoặc dữ liệu do writer
đang tạo. Gom kiểm Debug parser/source cho hardening này; ASan/ARM vẫn để mốc
tích hợp native theo phạm vi trên. Log probe ở
`build/evidence/ota-post-confirm-fallback/model/`.

## Luồng nối journal và native kế tiếp

- Observation được đặt tên theo generation + boot UUID, không chỉ revision:
  một boot có thể không hoàn tất health và boot sau vẫn cần xác nhận cùng
  next revision. Không ghi đè observation cũ để tạo retry. Pin full previous
  proof/evidence và dùng publisher no-replace dưới owner lease; chừa thêm một
  entry trước budget intent/plan/receipt/last-good. Publisher không cấp effect.
- Journal opt-in nhận format mới. Mọi observation phải trỏ đúng previous
  revision tồn tại, install/activation và full health evidence. Cross-slot
  good chỉ hợp lệ khi có observation cùng boot và đúng preimage. Observation
  chưa được consume chặn install tiếp; boot thất bại có thể được supersede
  bằng source health mới cùng predecessor, không thành xác nhận candidate.
- Giữ last-good v1; điều kiện chuyển slot là extension bằng format riêng,
  không bỏ kiểm cùng slot vô điều kiện. Reader cũ phải bị chặn trước write.
  Thêm format vào reader inventory/ELF declaration C++/Python chỉ khi reader
  và native write path tương ứng đã nối. Chưa có write declaration ở model.
- Native source đo actual boot, hai image, startup/config và NOR trước khi
  publish. Digest/admission pin exact observation; same-boot restart sau
  health effect phải giữ cùng binding dù latest-good đã đổi. Trước grant
  revalidate exact preimage; sau effect dùng actual plan/receipt/readback,
  không yêu cầu preimage cũ như thể effect chưa xảy ra. Không replay intent
  hết hạn; pending operation phải được resolve trước operation mới.
- Event/status phải nêu target release gốc và running release. Health của
  recovered source không báo candidate confirmed. Boot source đã phục hồi
  có thể cold boot cùng slot và làm source cho generation install kế tiếp.
- QEMU mới dùng helpers/declarations cùng cohort; giữ R7 đã đóng băng.
  Fault fixture làm candidate không đạt local health trong ba boot tiếp theo,
  không sửa image hash hoặc tự giảm counter trên host. U-Boot tự tiêu thụ
  attempt và chọn source; kiểm recovery, cold boot source và install tiếp.
  Frame/format, native gate, publisher và observer được gom trước ASan/ARM/
  QEMU; không coi model Debug hiện tại là bằng chứng luồng này hoàn tất.

Journal component được nối trước native bằng policy opt-in mặc định reject.
`HistoryIndex`/`record_good` chỉ cho cross-slot khi observation cùng boot đã
kiểm full reference; pending observation chặn next generation. Thêm publisher
riêng `rauc_fallback_journal.hpp` dùng protected descriptor/lease và atomic
unnamed inode; namespace file `fallback-N-<compact-boot>.json`, không `.next`.
Một boot sau có thể ghi observation khác cho cùng expected revision, nhưng
good cuối phải consume một observation hợp lệ đúng source slot. Không cho
candidate bỏ qua pending observation bằng một normal revision mới. Kiểm
idempotency, immutable bytes, quota reservation và các publish cuts bằng temp
regular files. Mặc định NativeSource/ELF declarations vẫn chưa bật feature
cho tới khi tầng native và reader floor đã nối đầy đủ.

Ngoài happy path có committed last-good, native recovery phải xử lý health
effect của candidate đã xảy ra nhưng receipt/proof chưa publish xong, sau đó
bootloader đã fallback sang source. Không coi current source đang chạy là
bằng chứng candidate khỏe hiện tại hoặc tự resolve plan thành no-effect.
Cần đối chiếu marker/boot/operation gốc, reconstruct đúng counter/sector,
hai image và scope cũ trước khi hoàn tất historical proof; tuyệt đối không
regrant. Model hiện giữ trường hợp này fail closed; không xóa staging hoặc
nới classifier để né dependency. Nối hồi quy riêng trước chốt native fallback.

Tách current boot health với lịch sử install job. Candidate có thể đã được
confirmed hợp lệ ở boot trước rồi mới cần recovery. Không sửa terminal job
history tùy ý; report một recovery incident gắn job/target release gốc và
running release thực, thể hiện candidate không chạy trong boot hiện tại.

### Checkpoint nối prepared health và inventory

Phạm vi hiện tại: `rauc_health_plan_record.hpp`, `rauc_health_plan_journal.hpp`,
`rauc_install_nor.hpp`, `rauc_reader_inventory.hpp`, `rauc_generation_source.hpp`,
`rauc_health_native.hpp` và regression source/journal.
Prepared health dùng policy fallback opt-in mặc định reject. Cả publisher và
inventory phải kiểm cùng predecessor, observation/full previous health và
exact preimage; pending source boot không được nhường grant cho candidate hoặc
boot cũ đã supersede. Không advertise format thứ chín trước native/floor.

Historical readback có kết quả riêng: boot hiện tại khác boot effect, đang chạy
slot đối diện, planned slot hết attempt và source đã tiêu thụ attempt. Native
measurement kiểm actual CRC/sector, marker operation/boot gốc rồi chỉ khôi phục
counter source để so stable hash của effect đã chuẩn bị; giữ mọi biến/tail.
Nó hoàn tất receipt/proof cho boot gốc với zero effect dispatch, không cấp
health cho boot mới. Thêm ca pending receipt/last-good cuts, sai marker/order/
counter/image, không quiesced và không effect. Nối nhánh historical readback
vào caller native hiện hành, giữ full image/process/context/floor trước mọi
publication. Event phải nêu origin slot/boot và health boot hiện tại riêng.
Native writer cho observation/reader note ở checkpoint tiếp theo; trước đó
helper mới không được stage sang QEMU.

Checkpoint prepared/inventory đã đạt 192/192 Debug source/journal UID 65534;
34 codec case giữ input không đổi được dùng lại, Owner contract riêng 1/1.
Nhánh historical measurement đã compile vào Debug Owner, note thực vẫn v5/
tám format. Full native observation writer/floor và QEMU chưa nối, không
coi kết quả component này là hoàn tất kịch bản fallback. Technical/evidence
tại [generation journal](ota-install-generation-journal.md#prepared-health-và-phục-hồi-proof-lịch-sử-sau-fallback).

### Checkpoint native writer và reader floor

Mục tiêu: Owner trên slot phục hồi xác thực images/process/config/data như cũ,
hoàn tất historical proof còn pending, rồi mới lưu observation và cấp health
request cho boot hiện tại. Phạm vi gồm generation source/native/Owner, journal
reader C++/Python và inventory, candidate/install/activation callers, test
source/floor/process contract cùng guard version của runner QEMU.

Nâng install reader note lên v6 với format thứ chín observation v1; base note
sáu format không đổi. Parser nhận diện v1..5 như metadata cũ, nhưng không cấp
generation writer mới cho reader thiếu format, kể cả journal đang rỗng. Cả
current và retained/candidate images phải qua actual ELF/file/hash binding.
Không đổi wire health v5 hoặc last-good/plan v1. Reader-first rollout từ image
cũ vẫn là gate riêng; không giả định fresh dual-v6 chứng minh migration đó.

Generation capture tách phép đo sector cho regression host, giữ native wrapper
đọc boot/NOR thật. View pin observation SHA theo immutable current-boot record
trước khi xét latest-good; trước effect kiểm exact preimage, sau effect dùng
plan/receipt/readback đã bind. Chỉ derive observation mới từ full predecessor
và actual sector. Recovery-only view chưa được dùng tạo digest/admission;
Owner hoàn tất historical recovery rồi refresh, publish observation dưới
full reader/native gates, sau cùng mới freeze digest và admission. Same-boot
restart phải giữ cùng digest, không regrant operation cũ.

Recovery incident giữ install job/target release ban đầu và running release
thực; health source không ghi lại terminal candidate history. Chặn install
khi observation/source health còn pending. Install kế tiếp và activation phải
đọc history có observation, không giữ một caller cũ bỏ qua namespace mới.

Kiểm Debug floor/parser/source và process contract sau batch source; regression
both directions, pre/post effect restart, missing/corrupt observation, pending
historical proof và mixed old/new reader (empty/present journal). Batch ASan/
UBSan cho parser/source và cross-build actual helpers khi native đã nối đủ;
đo note ELF thật trước stage. QEMU dùng cohort fresh 256 MiB/hai WAN-LAN NIC,
không dùng lại binary stale hoặc nhận component test là boot fallback pass.

Native/floor checkpoint đã triển khai và đạt 285 C++ coverage ở mỗi Debug và
ASan/UBSan, gồm hai root supplement; process/Python groups đạt tám coverage
(ASan bảy ban đầu + một focused sau bổ sung executable thiếu). Bảy actual
AArch64 helpers đã đối chiếu, Owner note v6/chín format; nguồn ba cache khớp
74 input. Chưa có target fallback pass. Tiếp theo thực hiện
[QEMU 11 boot](ota-post-confirm-fallback-qemu-plan.md); giữ riêng reader-first,
COW, GC và storage fault thay vì nhận các gate đó từ native checkpoint này.
