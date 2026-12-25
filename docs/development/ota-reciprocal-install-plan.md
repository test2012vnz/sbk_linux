# RL09 — OTA lặp lại và đổi vai trò hai slot

Ngày 02/12/2026. Kế hoạch nối tiếp [C3C2B](ota-root-candidate-readers-checkpoint.md)
và tiêu chí RL09 trong [backlog](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#11-danh-sách-công-việc).
R9 đã kiểm cài từ A sang B, kích hoạt, no-effect recovery và fallback A. Commit
chứa R9 là `5a8a3f4`. CI của baseline sau sửa fixture đã đạt cả sáu job trên
`f3f402c`. [Run 46923314816](https://github.com/test2012vnz/sbk_linux/actions/runs/46923314816).

## Các điều kiện phải thay để cài lần hai

- `tests/lab/rauc_install_lab.cpp` ghi `signed-install-receipt.json` bằng `O_EXCL`
  và chỉ nhận A active, B disabled. Receipt cũ được giữ để phục vụ luồng đọc hiện
  hành. Lần cài mới cần định danh và transaction riêng.
- `tests/lab/rauc_trial_lab.cpp`, `rauc_candidate_reader.hpp` và
  `rauc_health_native.hpp` diễn giải `active_sha256` là A,
  `candidate_sha256` là B. Khâu install, activation và boot health phải lấy vai
  trò từ trusted boot/layout và transaction, rồi đọc lại đúng thiết bị.
- Native health admission hiện được giữ theo boot. Cặp hash thay khi ghi slot
  inactive trong cùng boot. Luồng mới phải ràng buộc generation cài đặt, vai trò
  slot và đúng cặp ảnh. Lần install tiếp theo chỉ bắt đầu khi boot hiện tại đã
  xác nhận được slot đang chạy và không còn giao dịch activation chưa giải quyết.
- Inventory journal kiểm tập format đóng và reader floors trước khi ghi. Cần
  chứng minh reader của cả slot giữ lại và candidate đọc được format mới, kể cả
  khi journal còn trống. Ràng buộc này áp dụng trước intent đầu tiên.

## C3C3.1 — mô hình và journal theo generation

Mục tiêu là tạo một transaction bền vững cho mỗi lần ghi inactive slot. Phạm vi
đầu gồm helper/codec dưới `tests/lab`, fixture và unit test RL09, khai báo format
và reader floor trong `tests/lab/rauc_journal_readers.hpp` cùng verifier tương ứng.
Technical docs ghi schema và điều kiện recovery khi đã có kết quả kiểm thử.

1. Dùng binding bất biến gồm generation tăng dần, job, release, boot ID cài đặt,
   slot đang chạy và slot đích, SHA-256 bundle, hash ảnh hiện tại, hash trước ghi
   của đích và hash candidate. Hai slot phải khác nhau và đúng layout. Bind thêm
   danh tính policy và snapshot inventory làm căn cứ admission.
2. Dưới cùng lease, publish intent bền trước dispatch. Receipt hậu ghi link exact
   intent digest và thực đo hash ảnh đích sau khi child đã thoát. Dùng thao tác
   publish nguyên tử, fsync file/directory và phát hiện conflict khi có record cũ.
   Retry cùng generation phải đối chiếu exact job, release và pre/post-state.
3. Khi thấy intent chưa có receipt, đối chiếu NOR, ảnh active và hash slot đích
   với pre/post-state. Đích còn nguyên, đích khớp candidate, và đích thiếu hoặc
   hỏng là ba kết quả khác nhau. Chỉ dùng readback sau khi xác minh các binding
   cần thiết. Mọi trạng thái chưa giải quyết chặn activation và lần ghi tiếp.
   Admission lỗi/hết hạn phải được cấp lại qua đúng policy, định danh và lease.
4. Interop định nghĩa nhánh receipt v1/v2 cũ riêng. Lượt QEMU mới bắt đầu từ hai
   slot có reader khai báo hỗ trợ generation. Lượt bridge từ R9 sẽ cần chứng minh
   reader được triển khai trước writer khi chuyển format. Cấm giả lịch sử bằng
   cách đổi tên hoặc xóa receipt one-shot. Giữ giới hạn đọc, số record, và xử lý
   dọn theo cặp còn được boot/recovery tham chiếu.

CP1 kiểm cả A→B và B→A, chống ghi active, generation lặp/sai thứ tự, đổi job/release,
intent/receipt sai hash, cut trước và sau từng publish, resume có đích nguyên,
đích đã ghi và đích ghi dở. Unit FS dùng temp regular files, có fault injection
tại interface thao tác bền để chứng minh state machine. Kết quả phải phân biệt
recovered receipt và activation đã xảy ra.

### Thứ tự triển khai C3C3.1

1. `tests/lab/rauc_install_record.hpp` định nghĩa intent/receipt có version,
   generation, job, SHA release manifest, boot UUID và cặp slot. Mỗi record
   tối đa 4 KiB. Intent giữ hash policy, bundle, inventory, ảnh nguồn, ảnh
   đích trước ghi và ảnh candidate. Bằng chứng NOR gồm hash raw, hash phần
   ổn định đã loại đúng bộ đếm nguồn, cùng hai giá trị bộ đếm. Receipt ràng
   buộc exact intent digest và post-state. Phân loại readback khi child đã
   quiesce. Kiểm parser và recovery trong `rauc_install_record_test.cpp`.
   Bước codec đã dùng `sbk-edge-boot-effect-tests`. Khi nối filesystem Linux,
   chuyển test sang `sbk-edge-root-reader-source-tests` sẵn có để dùng đúng
   Linux headers, thư viện và build options của sanitizer.
2. Nối journal Linux dưới descriptor/lease, bounded scan theo generation, cut
   quanh stage/publish, nhận lại receipt sẵn có. Tiếp theo gắn extension
   reader-floor với ELF, inventory và verifier. Mỗi bước dùng component check
   incremental. Luồng install/activation hiện hành tiếp tục chạy schema cũ tới
   khi tầng tích hợp C3C3.2 đã nối đủ kiểm chứng.

Journal thử nghiệm trong `tests/lab/rauc_install_journal.hpp` dùng tên
`install-<generation>-intent.json`, `install-<generation>-receipt.json` và
staging cùng generation. Trước khi ghi, kiểm history liên tục và chỉ để một
generation cuối pending. Intent đã publish chỉ trả lại trạng thái tồn tại,
không trả grant lần hai. Phục hồi staging yêu cầu đúng tên và readback hợp lệ.
Chấp nhận prefix của record dự kiến hoặc record staging hoàn chỉnh, đúng
binding, cần thay sau khi vừa kiểm lại boot và trạng thái thực tế. Dưới lease, full write,
fsync file, rename no-replace và fsync thư mục. Unit chỉ thao tác regular file
trong thư mục tạm. Các ca cut trước/sau rename, cạnh tranh lease, nonregular
file, generation gap và receipt conflict chạy qua target Root reader sẵn có.

### Phạm vi reader-floor C3C3.1

- Giữ nguyên ELF note và metadata artifact v1 cho sáu format cũ. Thêm note
  `SBKEDGE` type `0x53424b47` khai báo hai format install generation. Parser
  C++ và Python quét bounded PT_NOTE, kiểm payload riêng và đối chiếu bằng
  hash toàn ELF đã pin. Bộ đọc cũ vẫn nhận note v1 trên cùng ELF.
- `rauc_reader_inventory.hpp` thêm chế độ opt-in đọc history generation, dùng
  chung luật filename, pairing và thứ tự đã có của journal. Kết quả tách riêng
  hai format và flags pending/staging, không pha vào catalog v1. Chế độ cũ vẫn
  chặn record lạ. Gate writer mới yêu cầu inventory đã kiểm, cả hai slot đọc
  được format v1, slot đang chạy khai báo writer v1 và các range ghi công bố
  đều có reader tương ứng. Pending và staging chặn lần ghi generation mới.
- Thêm đường trích và đo note vào `tools/qemu/ota_root_readers.py`. Chiều đóng
  gói mặc định giữ schema v1. Thử ELF hai note trên host, bao gồm parser cũ,
  trường hợp thiếu/nhầm note và image metadata bị đổi. Chạy targeted Debug,
  ASan/UBSan và test Python. ELF hai note ở bước này chỉ build làm fixture;
  các owner đang chạy R9 chưa công bố năng lực mới cho tới khi C3C3.2 nối đủ.

### Kiểm tra lại ranh giới journal và chuyển phiên bản

- Giữ cùng `owner.lock` từ lúc đo NOR/slot và snapshot inventory qua publish,
  dispatch, quiesce đến readback. Luồng cũ đo hash/NOR trước khi lấy lease.
  Luồng mới phải lấy lease trước lần đo dùng để cấp quyền ghi. Khóa một lần,
  chuyển descriptor qua các helper như C3C2B, giữ cặp tên và inode hiện tại của
  lock trong suốt transaction.
- Chọn `generation` kế tiếp từ những record đã xác minh trong journal. Dùng tên
  từ generation canonical và file staging riêng, ghi và `fsync` staging, publish
  no-replace, rồi `fsync` thư mục. File staging có thể còn sau khi process chết.
  Recovery chỉ dọn staging đã xác minh nằm trong transaction đang giữ lease.
  Stage lạ, conflict và lỗi durability làm dừng dispatch.
- Recovery yêu cầu xác minh installer của transaction đã thoát hoặc không còn
  quyền sửa slot trước khi đo post-state. Hash đích giống candidate, hash nguồn
  ổn định và NOR đúng mới đủ để ghi receipt readback. Hết thời hạn admission có
  thể cần đọc lại và cấp quyền riêng cho recovery. Receipt từ recovery không
  đưa slot vào `BOOT_ORDER`. Đích ghi dở chặn activation và install generation
  tiếp theo cho đến khi xử lý giao dịch dang dở.
- Cùng boot, cùng intent chỉ được nhận lại kết quả đã xác minh. Nếu đích còn
  nguyên, ghi kết quả `unchanged` liên kết intent sau kiểm chứng quiescence và
  pre-state. Job muốn ghi lại phải qua admission mới và tạo generation mới.
  Do boot ID của intent bất biến, reboot không làm sống lại quyền dispatch cũ.
- Trong cùng boot, readback yêu cầu NOR giữ nguyên theo hash đo trước write.
  Khi khôi phục qua reboot, U-Boot có thể đã giảm bộ đếm của slot đang chạy.
  Cần lưu pre-state NOR đã kiểm CRC và so toàn bộ biến với readback. Chỉ cho
  phép thay đổi bộ đếm mà bootloader của layout này thực hiện trên đúng slot
  nguồn đã xác minh. Đổi thứ tự, đổi slot chạy hoặc thay đổi ngoài bộ đếm
  phải chặn recovery tự động. CP1 có ca reboot với bộ đếm giảm hợp lệ và ca
  từ chối khi fallback/biến khác thay đổi.
- `inventory_sha256` admission là digest trước intent. Sau reboot, kiểm chính
  xác intent, trạng thái storage và các journal đã nhận diện. Không yêu cầu
  digest của cả thư mục trùng sau khi thư mục đã có record mới, và không bỏ
  qua file lạ khi lập inventory. Health hoặc activation không được GC intent
  đang chờ hay xóa receipt mà slot còn dùng để chứng minh generation.
- Dùng lại các thao tác đọc bounded và xác minh descriptor của
  `rauc_reader_source.hpp`. Quy trình publish theo `rauc_health_no_effect.hpp`
  dùng `renameat2(RENAME_NOREPLACE)`. API `DurableFiles::replace_file` ghi đè
  đích, còn `DurableFiles` trên Linux tự sở hữu lock. Journal RL09 nhận lease
  hiện hữu và không mở thêm owner cho cùng thư mục.
- ELF note hiện tại dùng tập đúng sáu format. Thêm format vào cùng note sẽ khiến
  parser R9 từ chối cả image khi journal chưa có dữ liệu mới. Giữ nguyên note
  mà R9 đọc được trong image chuyển tiếp. Thiết kế khai báo version mới độc lập,
  được đo trên cùng ELF đã xác minh, và chỉ bật writer mới khi các slot còn có
  thể boot đều có support tương ứng. Thiếu extension là thiếu bằng chứng về
  generation; không suy ra hỗ trợ từ range v1/v2. Test parser R9 trên ELF note
  kép và test từ chối write nếu còn một reader R9. Quy trình đưa cả hai slot
  R9 đã chạy one-shot lên reader mới là một gate riêng trước khi cho phép ghi
  format mới trên cặp image đó.

## C3C3.2 — nối install, activation, health và kiểm QEMU

Mở rộng `rauc_install_lab`, `rauc_candidate_reader`, `rauc_trial_lab`,
`rauc_health_native`, `rauc_reader_inventory` và adapter/verifier dưới `tools/qemu`
sau khi CP1 chốt contract. Root owner đọc lại boot/layout trước khi chọn các thiết
bị cố định. Candidate gate đo ảnh của slot giữ lại dưới cùng lease và kiểm writer
floor trước write. Activation đọc lại ảnh cài thật và nhận diện đúng generation.
Health của boot mới ràng buộc job/release và cặp ảnh thực tế. Boottime/deadline,
private namespace và quiescence của C3C2B tiếp tục được kiểm.

### Hạ quyền boot của slot đích trước khi ghi

Ở R9, slot A vẫn có lượt boot dự phòng sau khi B xác nhận. Khi chạy trên B và
cài lần hai vào A, chỉ xác định đích là slot không chạy chưa đủ. Bootloader
vẫn có thể chọn A nếu B lỗi hoặc hết lượt boot. Lệnh cài R9 chặn tình huống này
bằng điều kiện đích B phải có `BOOT_B_LEFT=0` từ trước.

1. Xác minh slot đang chạy là last-good đã confirm và còn lượt boot. Chốt
   candidate gate, maintenance và reader floors trước khi đổi quyền boot đích.
   Kịch bản QEMU cold boot lại slot nguồn để kiểm trạng thái này qua reboot.
2. Dưới cùng lease, ghi intent hạ quyền boot, đổi bộ đếm đích về `0` và kiểm
   lại NOR. Giữ nguyên thứ tự, bộ đếm nguồn và mọi biến ngoài phạm vi đã công
   bố. Scope effect cần bổ sung trong `rauc_effect_instance.hpp` và test
   boot-policy tương ứng. Ràng buộc receipt xác minh NOR vào intent install.
   Khi đích đã có `LEFT=0`, ghi nhận proof đọc lại dưới lease, bỏ lượt ghi NOR.
3. Từ khi hạ quyền boot đến hết readback, slot đích phải giữ `LEFT=0`. Khi bị
   ngắt, reboot trên slot nguồn và đối chiếu NOR cùng hai ảnh. Nếu đích còn
   nguyên, việc cấp quyền boot lại cần proof riêng về ảnh cũ và policy đã pin.
   Nếu đích đã đổi hoặc đang ghi dở, giữ đích disabled. Sau readback đầy đủ,
   chỉ bước activation mới cấp lượt boot thử cho candidate và giữ slot nguồn
   làm fallback. Mất luôn slot nguồn trong khoảng này cần đường recovery riêng.
4. Gắn marker `SBK_TRIAL` và kết quả health với install generation mới. R9 dùng
   sự có mặt của `SBK_TRIAL_OP` và `SBK_CONFIRM_OP` để chọn nhánh one-shot.
   Lần cài kế tiếp cần đọc lineage của đúng generation và giữ receipt cũ để
   truy vết. Không xóa marker cũ để giả trạng thái máy vừa cài lần đầu.

CP2 cần quan sát quiesce/reboot giữa hạ quyền boot và ghi, giữa ghi và receipt,
và giữa receipt và activation. Kiểm boot slot nguồn khi đích disabled, sau đó
kiểm cold boot của slot đã confirm và fallback của slot chưa confirm.

### Ghép vào đường gọi thật

1. `rauc_candidate_reader{,_wire}.hpp` và `rauc_install_lab.cpp` lấy current
   slot từ native boot source dưới lease, đối chiếu lại ở child và bind cặp
   slot/generation vào request/proof mới. Giữ v1 riêng cho luồng R9. Thay
   điều kiện `/sys/class/block/vdb/ro` cố định bằng kiểm thiết bị nguồn đã chọn
   ở layout. Policy cài generation mới pin signed candidate và release cùng
   tên và size của layout hiện có. Khi thiếu extension hoặc còn boot effect
   chưa giải quyết, dừng trước thay đổi trạng thái.
2. `rauc_effect_instance.hpp`, `boot_effect_support.hpp` và codec NOR bổ sung
   effect hạ quyền boot đích, scoped vào đúng thế hệ install và readback đã
   liên kết. Luồng RAUC install chỉ nhận action nhắm đến đích đã hạ quyền.
   Lấy slot nguồn từ native boot source, cấp journal `prepare`, ghi inactive,
   quiesce, rồi đối chiếu thực tế qua `complete`. Không tái dispatch khi mở lại.
   Các action NOR mới cần format/version và range writer riêng trong phần
   hỗ trợ generation. Parser R9 kiểm danh sách action của từng version, nên
   thêm action vào version cũ sẽ làm reader floor khai báo sai. Chỉ phát hành
   khai báo của các format mới sau khi reader, inventory và recovery tương
   ứng đã được nối; thư mục journal giữ record v2–v4 cũ để đọc lại lịch sử.
3. Mỗi lần cold boot trong runner QEMU, gắn disk theo layout A/B ổn định và
   đổi quyền từng drive khi VM đã dừng. Bắt đầu từ A readonly. Lượt chạy B để
   cài A phải gắn B readonly và chỉ cho ghi A. Xác minh sysfs trong guest và
   hash hai disk ở host để chứng minh không ghi vào slot nguồn. Các verifier
   của luồng mới dùng cặp role được pin theo giao dịch; giữ proof cũ của R9.

Thứ tự sửa phần đầu C3C3.2 là `rauc_install_support.hpp` và
`rauc_install_lab.cpp`. Tách mapping closed A/B, kiểm major/minor với root
thật, serial đích theo boot policy và tính readonly từ kernel. Serial giúp
chặn ghi nhầm thiết bị cùng kích thước khi thứ tự drive thay đổi. Dùng chung mapping cho RAUC config, action
backend và readback. Dời lock lên trước lần đọc boot/slot ban đầu. Policy
v1–v3 vẫn chỉ mở luồng A→B để giữ contract R9. Test mapping cả hai chiều,
trùng/sai device, readonly sai, trạng thái BOOT_ORDER và counter không hợp lệ;
chạy thêm process contract v1–v3 trên build Debug incremental.

Phần candidate generation sửa `rauc_install_policy.hpp`,
`rauc_candidate_reader{,_wire}.hpp`, `rauc_reader_inventory.hpp` và
`rauc_install_lab.cpp`. Policy v4 pin job, hash `sbk-release.json` trong
bundle verity và hash bundle. Request/proof v2 pin cặp slot, generation kế
tiếp, job, release, hash đích cũ và snapshot inventory. Child đối chiếu vai
trò với native boot và thiết bị thật, kiểm manifest trên signed bundle, rồi
áp dụng cả floor R9 và floor generation. Mở `--candidate-only` với policy
v4, cho phép preflight khi đích vẫn bootable vì bước này chỉ đọc. Cả slot,
NOR và inventory phải giữ cùng hash sau khi child quiesce. Đường ghi cũ
tiếp tục nhận v1–v3; v4 cần NOR guard và writer transaction trước khi bật
dispatch. Thêm verifier Python cho event v2 và các ca đổi boot/slot/job,
inventory, manifest hoặc generation. Kiểm host Debug/ASan theo component.

Journal hạ quyền boot đã có hai format v1 và check proposal/raw readback.
Mốc nối inventory sửa `rauc_journal_readers`, `rauc_reader_source`,
`rauc_reader_inventory`, candidate preflight C++ và verifier Python. Note
generation lên version 2 với bốn format, giữ note và metadata R9. Note
generation v1 của fixture chỉ được đọc để đo, không đủ cho preflight v4.
Inventory v4 bắt buộc cặp disarm cho mọi install intent. Một disarm không
có install hoàn tất giữ trạng thái pending. Proof v2 pin hash hai note mới.
Kiểm declaration, chuỗi record, proof và ELF ở native/ARM64 trước khi nối
effect.

Trước khi chạy `fw-env-guarded`, nối inventory mới vào cả hai reader floors,
đối chiếu nguồn last-good với evidence gắn đúng ảnh và kiểm lại proof candidate
trong cửa sổ đã cấp. Dùng cùng lease từ lúc đọc NOR đến khi child kết thúc và
receipt được publish. Đích đã disabled bỏ lượt spawn. Trường hợp phải ghi chỉ
gửi grant sau khi intent đã durable và đúng preimage. Đối chiếu proposal/stamp,
raw readback và exit của child độc lập. Reopen theo hướng recovery khi gặp intent
cũ, không tự cấp lại grant. Kế tiếp mới bật RAUC dispatch theo install intent đã
ràng buộc. Kiểm targeted Linux rồi đưa vào kịch bản QEMU dưới đây.

Khi nối last-good, cần pin hash ảnh A ban đầu ngoài chính filesystem A.
Runner hiện ghi policy vào stage A trước khi tạo image. Hash toàn image không
thể tự chứa trong policy đó. Dùng nguồn tin cậy đi cùng cấu hình boot LAB hoặc
handoff readonly được pin riêng. Các lần sau ràng buộc xác nhận đã lưu với
generation và cặp hash của lần install trước. Cần kiểm bằng native boot source
dưới cùng lease để phân biệt slot đang thử, slot đã confirm và fallback.

Mốc nối writer dùng `--install-generation` với policy v4 trong guest LAB.
Trước hết xác minh ảnh A provision ban đầu bằng `sbk-last-good.json` trên
volume payload readonly do runner tạo sau khi hash image A. Chỉ nhận
bootstrap tại generation 1, A đang chạy và chưa có marker trial/confirm/health
hoặc receipt one-shot. Helper mới dưới `tests/lab` gửi script đúng một counter
qua đường `fw-env-guarded` hiện có. Raw sector, proof, danh tính hai disk và
owner lease được đối chiếu trước grant. Sau quiescence, readback quyết định
receipt. Ghi install intent trước RAUC và kiểm hai ảnh cùng NOR sau RAUC.
Luồng này dừng ở installed receipt. Nguồn đã confirm ở generation sau cần
reader activation/health tương ứng. Policy v1–v3 giữ hành vi hiện có.
Kiểm bootstrap và request scope trên file/fixture, host process contract,
cross-build, rồi dùng kịch bản QEMU 256 MiB bên dưới.

Mốc activation thêm `activation-N-intent/receipt.json` v1 liên kết exact bytes
của install intent và receipt. Chỉ bật trial sau installed readback đã kiểm,
với đích một lượt boot, nguồn giữ số lượt và marker generation/operation.
Script và request NOR chỉ nhận tập thay đổi này. Journal dùng cùng publish
bền vững và giữ intent cũ để recovery, không tái grant. Mode
`rauc-trial-lab --activate-generation` đo cả hai ảnh, reader floors và native
boot dưới lease trước effect. Khai báo generation lên v3 cho sáu format,
parser tiếp tục đo note v1/v2. Hiện chỉ bật note mới ở fixture cho tới khi
health/retention của owner thực đã nối. Kiểm codec, publish cuts, stale
receipt, slot đảo, readback sau reboot và contract host, rồi cross-build.

Health owner nhận config v4 để chọn nguồn journal generation dưới cùng lease.
`NativeSource` đo đúng image theo vai trò source/target, xác minh kernel và
app của root đang chạy, rồi dùng startup/service-health gate hiện có. Job
admission lấy từ install intent, native digest pin generation và các record
install/activation. SlotPair chọn candidate theo vai trò đã lưu. Confirmation
vẫn dùng scoped request, health sequence/deadline và RAUC writer hiện có.
Inventory mode guarded kiểm tất cả record. Mốc này giữ generation journal
trong giới hạn `ready_limit` và bảo toàn history, trước khi bổ sung retention
cho bằng chứng last-good qua cold boot. Chạy targeted Debug/ASan, hai owner
contract cũ và cross-build health owner trước khi bật note ở ảnh guest.

Một lượt QEMU ARM64 256 MiB có hai NIC WAN/LAN, ba release LAB có danh tính riêng
và một journal dùng chung. Xác nhận cài A→B, xác nhận health B, cold boot B, sau đó
cài B→A với release mới. Chạy trường hợp rollback về B khi A chưa confirm và
trường hợp A confirm rồi cold boot. Với mỗi write, hash slot đang được giữ lại,
NOR và journal theo phase. Audit ảnh sau VM dừng và kiểm hardware config, revision
cấu hình, archive và danh tính vẫn hợp lệ. Nghiệm thu còn cần evidence reader-first
và hành vi khi có migration dữ liệu. Power cut vật lý, NOR dự phòng, board thật
và tunnel giữ ở các checkpoint riêng.

Chạy component checks incremental trước khi đóng gói QEMU. Tránh giữ nhiều bộ
image sau khi đã xác minh, lưu log/manifest trước khi dọn artifact tái tạo được.
Giữ ít nhất lượt đã chốt và các bằng chứng phục vụ hồi quy.

## Phạm vi dữ liệu cần xác minh trước khi đóng RL09

- Release manifest hiện phân biệt `shared_compatible` và `copy_on_write`.
  `assess_release` trả `needs_migration` cho COW phù hợp schema nguồn.
  `assess_storage_readers` chỉ chứng minh tương thích shared khi các owner đã
  cung cấp đầy đủ schema/format thực tế. Hai kết quả này không tạo branch dữ
  liệu hoặc cấp quyền install. Dùng lại owner catalog, revalidate binding khi
  bắt đầu install và kiểm catalog của đúng release sau reboot.
- Với dữ liệu dùng chung, chạy ghi thật qua Manager và Connector trước OTA.
  Qua mỗi confirm/rollback, kiểm hardware/profile, revision file config và
  lần mở store, cùng lineage/quota/replay cursor của archive. So identity và
  credential bằng kiểm tra cục bộ trên fixture có quyền tương ứng. Evidence
  chỉ ghi kết quả kiểm quyền và so khớp, không ghi nội dung bí mật.
- Với release khai báo COW, cần owner cụ thể chuẩn bị branch mới, giữ branch
  cũ, kiểm hash nguồn và lưu receipt theo release/generation. Boot trial dùng
  branch đã chuẩn bị kiểm chứng, fallback đọc được branch cũ. Thử dừng giữa
  prepare/commit, reboot, xác nhận và rollback. Candidate cần COW trước khi có
  bằng chứng branch hợp lệ phải bị chặn. Nếu chỉ chứng minh được đường shared
  và chưa nối một migration thực, giữ tiêu chí migration mở.

Luồng COW được cụ thể hóa ở [kế hoạch Manager config](ota-config-cow-plan.md):
giữ JSON file, owner prepare và actual branch selection/old-reader recovery;
không dùng inventory fingerprint như migration receipt. Manager COW đã có
native implementation và signed QEMU evidence cho prepare/install/activation,
target branch selection, health và release nguồn trong
[checkpoint RL09](rl09-qemu-vmware.md). Cold health sau confirm đã đạt trên
Root261/cold5 với last-good1→2 và actual Root/Main/NOR; COW rollback, ghi dữ liệu
service trước OTA và toàn bộ chuỗi năm job còn mở. Các checkpoint shared
trước đây không thay các gate COW này.

### Đợt kiểm dữ liệu thật trước OTA trong phạm vi RL09 đã duyệt

Thực hiện sau khi baseline/cold health hiện tại ổn định; không sửa helper đang
được pipeline hiện tại pin. Dự kiến nối `gateway_cow_preservation.py` với
`gateway_cow_rl09.py`, `gateway_cow_health.py` và runner COW. Nếu cần lấy expected
inventory từ store sau khi Manager dừng sạch, bổ sung chế độ inspect read-only
tường minh cho LAB factory/probe; giữ initialize riêng và không sửa registry,
selection, binding hoặc inventory bằng Python để làm plan khớp.

1. Trên source A trước hold/reserve, chạy cùng ba service/UID như health flow.
   Ghi site/polling bằng lệnh Manager thực, đọc lại revision/content/hardware/
   profile; để Connector ghi archive từ telemetry thật của simulator khai báo.
   Lấy expected source version/inventory của trạng thái đã ghi, rồi để chính
   Manager/Root kiểm lại khi hold và prepare. Không dùng version1 của factory
   cho store đã thay đổi.
2. Giữ cùng service store và credential paths qua install, trial, confirm,
   cold boot và fallback. Reference của LAB chỉ phục vụ đối chiếu, không là
   đầu vào admission hoặc migration receipt. Không khởi tạo store rỗng thay
   dữ liệu cần kiểm, không factory-reset giữa các bước.
3. Qua mỗi reopen, kiểm đúng branch/version/content và reader thực, hardware/
   profile, archive lineage/quota và replay cursor/sequence theo tính đơn điệu
   cùng retention policy; telemetry mới có thể append nên không đòi DB bytes
   bất biến. Kiểm identity/secret cục bộ dưới quyền tương ứng, chỉ xuất boolean/
   số file, không xuất giá trị hoặc hash secret.
4. CP1 gom helper/codec và boundary lỗi trước một lượt build/test phù hợp;
   CP2 dùng fresh signed cohort, lưu evidence từng boot và cleanup sau terminal.
   Chỉ ghi gate preservation đạt khi cả confirm và fallback có actual service
   writes/reopen evidence; cold credential comparison riêng chưa đủ.

## Last-good qua cold boot và quyền cài tiếp

Last-good dùng record v1 `last-good-N-R.json`, trong đó N là install generation
và R là revision xác nhận trong generation đó. Record pin install/activation,
health intent/receipt, slot đã xác nhận, hai image và raw/stable NOR. Mỗi lần
health của boot mới chỉ append revision mới, pin hash revision trước, không
ghi đè proof cũ. Journal kiểm liên tục revision và cặp health trước khi mở
generation kế tiếp. Disarm lần sau pin exact last-good record và cặp image.
Owner ghi proof sau scoped confirmation hoặc khi phục hồi receipt cùng boot.
Cold boot chỉ được nhận khi đúng slot, image và stable NOR, với counter nguồn
giảm như bootloader đã tiêu thụ. Reader note lên v4 cho format thứ bảy,
inventory và verifier theo đó. Giữ history dưới quota trước khi triển khai
GC generation. Kiểm codec, chuỗi hai chiều, publish cuts và recovery bằng
Debug/ASan chọn lọc, rồi cross-build các executable liên quan.

Trước checkpoint boot hai chiều, bổ sung proof NOR chuẩn bị trước health
effect để recovery khi reboot nằm giữa scoped confirmation và last-good
commit. Kiểm cả receipt thiếu và staging chưa hoàn tất, giữ các marker cùng
hash image làm điều kiện. Sau đó nối collector generation có transaction,
bảo toàn reader floor của cả hai slot và ca fallback sau confirm. Không đóng
RL09 bằng riêng kết quả cold boot sau một proof đã commit đầy đủ.

### Prepared health-proof — phạm vi component trước khi nối native

Triển khai `rauc_health_plan_record.hpp` và `rauc_health_plan_journal.hpp`,
kiểm bằng fixture trong `rauc_install_record_test.cpp`. Plan v1 lưu raw/stable
NOR trước effect, last-good dự kiến, hash exact health intent và cặp image.
Last-good dự kiến dùng receipt recovery xác định trước, chưa là xác nhận
effect. Phân loại chỉ sau readback cùng slot/image và đúng biến NOR; tách
confirmed, no-effect và unresolved. Trước health có thể có thứ tự boot khác
slot đang chạy khi fallback, nên hash preimage chuẩn hóa hai counter nhưng
giữ boot order, marker, CRC/layout và phần đuôi sector trong phép đối chiếu.

PlanStore dùng cùng owner lease, file riêng theo operation, `.next`, fsync và
rename không thay đích. Kiểm quota, prefix staging và immutable bytes khi
gặp plan đã tồn tại. Không cấp quyền NOR hoặc install từ plan. Chạy codec,
readback/reboot, negative binding và publish-cut checks ở Debug/ASan chọn lọc,
cập nhật technical/session. Không đổi format last-good v1 đang có.

Sau checkpoint component mới nối callback trước grant trong scoped writer,
đo reader floor cho format plan ở cả hai slot, recovery receipt/proof trong
Owner và quota native có thêm entry plan. Chưa bật writer hoặc ELF declaration
cho format mới khi đường đọc/recovery native chưa có. Legacy owner/policy và
production schema giữ contract hiện hành; đây vẫn là format LAB riêng.

Khi nối native, đồng thời sửa publish/recovery intent và receipt để không
kẹt ở một file `.json` bị ghi dở trước/sau effect. Thứ tự bắt buộc là intent
bền vững → plan bền vững → kiểm lại original window/native context → grant.
Chỉ quiescence/readback mới cho phép dựng receipt/proof. Nếu no-effect được
chứng minh sau reboot, terminal evidence phải pin actual boot/NOR mới cùng
plan, không tái dùng giả định raw hash của outcome v1. Nâng reader floor cho
mọi format mới trước write. Tách quota generation với legacy để chừa năm
entry health và sáu entry disarm/install/activation trong trần 128. Kiểm lại
trường hợp intent cũ không có plan khi chuyển reader, không mặc định đó là
effect chưa từng được grant.

### Nối native và phục hồi publication dở

Đợt tích hợp thay `boot_effect_record/support`, RAUC Instance, PlanStore,
generation source, NativeSource/Owner và inventory/reader notes cùng các
regression/Python verifier liên quan. Scoped intent/receipt v5 đánh dấu rõ
protocol bắt buộc durable plan trước grant; v4 legacy tiếp tục đọc/ghi theo
mode cũ. Publish intent/receipt v5 dùng `.next`/fsync/no-replace. Receipt v5
resolved bằng readback có bytes xác định trước như plan, giữ exact scope cũ.

Outcome v2 giữ operation/boot/intent gốc, đồng thời ghi actual observation
boot/NOR/image và plan hash khi có. Phân biệt không cấp grant khi plan chưa
commit với preimage đã chứng minh không đổi. Không suy rằng intent v4 thiếu
plan là chưa grant. Recovery giữ lease, kiểm native image/context và reader
floors trước mutation; không gia hạn original window hoặc replay effect.

Nâng generation declaration cho plan và base reader ranges cho scoped v5,
outcome v2. Reader cũ bị chặn trước write qua compatibility gate. Quota
generation fresh health là 123 entry và pre-install là 117 để chừa năm record
health cùng sáu record install/activation trong trần 128; quota legacy giữ
nguyên. Kiểm Debug/ASan theo component, các process contract và cross-build
ARM64 sau khi nối đủ. QEMU/GC/COW và rollback sau confirm còn checkpoint riêng.

Trước fault injection quanh startup, thay direct publication của admission
trong `rauc_health_owner_lab.cpp::protected_write` bằng unnamed temporary inode,
fsync rồi link nguyên tử không thay đích và fsync directory. Giữ nguyên bytes
format v1 và namespace đã publish. Kiểm filesystem support, các điểm ngắt,
quyền file và target đã có; không fallback sang direct write khi primitive
không được hỗ trợ. Sau đó đóng gói runner v5 và kiểm QEMU như phạm vi trên.

Definition của `protected_write` nằm trong `rauc_health_native.hpp`, được
Owner gọi cho admission và runtime identity. Tách byte publisher vào
`rauc_atomic_file.hpp`, giữ wrapper và kiểm tại `rauc_install_record_test.cpp`.
Test các điểm ngắt kể cả `_exit` khi đang ghi prefix, complete-file visibility,
no-replace, quyền/loại file, input bound và primitive không được hỗ trợ.
Publisher không tự cấp lease; caller Owner tiếp tục serialize bằng lease hiện
có. Đã probe O_TMPFILE/linkat trên WSL root và UID 65534, chưa coi là kết quả
filesystem QEMU. Không đổi payload/version, reader declaration hoặc dependency.

### Đóng gói và chạy chuỗi generation v5 trên QEMU

Phạm vi kế tiếp là `run-ota-signed-install-lab.py`, module mới
`ota_generation_lab.py`, init LAB riêng và integration harness
`gateway_image_boot.py`, `gateway_rauc_health.py`, `gateway_generation.py`.
Packager tái dùng builder đã có, pin helper ARM64/note v5 thực và stage lại
Python harness theo hash. Production config/API và runner legacy giữ mode cũ.

Dựng ba image A0 provision, B1 và A2, hai bundle verity ký bằng key LAB mới.
Policy v4 riêng từng job nằm trên payload readonly, bind vào file placeholder
trong rootfs; không embed candidate hash vào hai rootfs tham chiếu lẫn nhau.
Proof provision A0 cùng volume readonly và pin actual A0 image. Cả hai file
disk slot được QEMU mở writable, init kiểm serial và đặt block readonly cho
root đang chạy, writable cho slot còn lại trước native measurement. Không
dùng readonly mount thay bằng chứng BLKROGET.

Năm lần chạy QEMU độc lập: A0 install/activate B1; B1 confirm; cold B1 confirm
rồi install/activate A2; A2 confirm; cold A2 confirm. Mỗi lần 256 MiB, đúng hai
NIC WAN/LAN. Lượt provision không tự ghi health marker trước bootstrap proof.
Ở các source sau, native health/proof hoàn tất trước install generation kế.
Checkpoint harness lưu bước ngoài journal authority; verifier đối chiếu boot
ID, release/image, install/activation/health/last-good và dữ liệu owner thực,
không coi số bước là bằng chứng OTA thành công.

Kiểm syntax/fixture và contract legacy trực tiếp trước packager. Chạy actual
guest sau khi package/manifest khớp source hiện tại, giữ log từng boot và
readback disk/NOR quiescent. Đây là positive reciprocal + cold-boot checkpoint;
fault cuts, fallback sau confirm, retention, reader-first rollout và COW
vẫn là điều kiện RL09 riêng, chưa đánh dấu hoàn tất bởi riêng chuỗi này.

QEMU r2 đã cài/activate B1 nhưng health chặn lineage. Audit quiescent chứng
minh ba biến scratch `sbk_selected`, `sbk_root`, `sbk_kernel_device` bị U-Boot
saveenv đổi theo slot; khôi phục riêng ba giá trị A tái tạo chính xác stable
hash activation. Sửa builder `ota_uboot_lab.py::boot_script` và
`ota_gateway_image.py::paired_boot` với mode generation dùng biến local Hush
cho scratch, giữ counter/marker trong environment persistent. Runner legacy
giữ mặc định cũ; không nới phép hash hoặc bỏ qua biến lạ trong native guard.
Kiểm script/observer trước fresh QEMU run, xác minh actual NOR qua reboot.

R3 đã qua lineage và physical health v5, nhưng Main chờ quá original 500 ms
khi Owner hoàn tất journal/proof, fence channel rồi thoát. Nối recovery có
giới hạn trong harness `gateway_rauc_health.py`/`gateway_generation.py`: chỉ
restart một lần sau khi Owner cũ đã reaped và protected receipt/last-good
cùng boot/operation đã tồn tại. Native Owner mới phải kiểm lại actual context
và NOR; Main dùng journal resume, confirm_calls=0, không cấp effect mới.
Giữ deadline và quy tắc fence; không tăng timeout để che nhánh này. Sửa event
resume trong `rauc_health_owner_lab.cpp` lấy version receipt thực thay vì
hard-code 4; legacy vẫn báo 4. Verifier kiểm cardinality/handoff và một physical
effect duy nhất. Kiểm fixture reject malformed recovery, process contract,
incremental Owner Debug/ASan/ARM rồi fresh QEMU để xác minh đường chạy thực.

R4 đạt install A→B/native confirm B, nhưng cold B tạo intent/plan rồi guard
không ghi vì original 500 ms hết trước effect. Audit NOR quiescent khớp exact
preimage và giữ health marker boot B trước; không đủ committed evidence để
harness resume. Cấu hình request mới của generation dùng ngân sách 1000 ms,
đã nằm trong contract channel, qua option LAB `--operation-budget-ms=1000`.
Default 500 ms và các mode legacy giữ nguyên. Thay `apps/update-agent/lab_main.cpp`,
fixed Root launcher trong `rauc_health_owner_lab.cpp`, integration channel
fixture và technical docs; không đổi Core options/API/schema/dependency hoặc
gia hạn request đã phát. Thêm regression delay 600 ms trong window 1000 ms,
reject budget ngoài 10..1000; giữ các ca lost-reply/no-regrant. Gom build hai
target updater/Owner Debug/ASan/ARM, chạy trực tiếp các contract liên quan,
stage gateway package mới để pin đúng updater ELF rồi fresh QEMU toàn chuỗi.

Sau positive reciprocal, xử lý [fallback sau confirm](ota-post-confirm-fallback-plan.md)
trước khi chốt compaction/GC. Source hiện yêu cầu last-good revisions cùng slot;
không coi đổi sang slot còn lại là cold boot cùng image hoặc nới hash để ép qua.

Trong R5, cold health B đặt lại counter B=3 trước install/activation sang A.
Verifier cũ dự đoán B=2 từ counter lúc vào boot, bỏ sót effect health ở giữa.
Sửa mô hình counter phía host để suy boot tiếp từ actual activation receipt
hoặc last-good của boot trước; giữ source counter và chỉ tiêu thụ slot được
boot. Không sửa guest/firmware hay nới gate. Bổ sung regression cho cold health
trước reciprocal activation. Nếu run terminal chỉ vì expectation này, xác
minh toàn prefix raw observations bằng model mới và continuation từ đúng
progress trên image đã quiesce, rồi chạy boot còn lại. Giữ status lỗi cũ,
source observer cũ/hash và status continuation riêng; không cài/boot lại phần
đã kiểm không đổi chỉ vì lỗi bookkeeping của host.

Continuation R5 xác minh lại prefix bốn boot, nhưng cold A cuối vẫn lỗi scoped
confirmation trước receipt. Trước chỉnh thêm deadline/cache, dựng một run debug
riêng từ bản sao regular-file images/state/NOR đã quiesce. Slot images và helper
ELF giữ nguyên hash. Payload debug readonly thêm `sitecustomize.py` chỉ dump
các log guard/scoped-mark đã giới hạn khi exception; boot script truyền
PYTHONPATH và giữ đúng kích thước cũ để U-Boot không làm đổi biến filesize
persistent. Không đếm debug boot này vào checkpoint positive, không sửa data
gốc hoặc block device host. Đọc actual denial rồi mới chọn sửa phần nghẽn.

Log debug cho thấy child RAUC backend trả code 3, guard log rỗng và lỗi nội bộ
bị `Instance::serve` nuốt. Bổ sung instrumentation exception chỉ trong debug
clone: một ARM64 shared library interpose `__cxa_throw` để in tối đa 160 byte
message của `std::runtime_error`, không sửa helper ELF hoặc đổi native gate.
Giữ cả PYTHONPATH/LD_PRELOAD ở kernel init environment của debug run, strip
indent và pad comment để kích thước boot.scr/filesize vẫn bằng bản gốc.
Không dùng kết quả instrumentation này làm positive OTA evidence.

### Giảm quét journal lặp trong original confirmation window

Debug clone bổ sung mốc monotonic cho recv/poll/exception cho thấy confirm
issued 24189, deadline 25189 và native/config check bị chặn đúng 25189 ms.
Không có receipt mới; lỗi input trong log này là kiểm tra không còn window,
chưa phải bằng chứng file hardware bị thay. Giữ request cap và fencing.

Phạm vi sửa: `rauc_install_journal.hpp` cung cấp snapshot State theo giá trị
từ một lần scan đầy đủ dưới owner lease; `rauc_health_plan_journal.hpp`,
`rauc_generation_source.hpp` và `rauc_activation_guard.hpp` dùng snapshot cho
các accessor liên tiếp không có mutation xen giữa. Không dùng snapshot cũ
qua publication/effect; các gate trước grant vẫn đọc dữ liệu/context thực.
Không thêm cache sống qua operation, đổi wire/version/schema/dependency hay
giảm validation. Chuẩn bị native hiện đọc latest/activation/good bằng ba
full scan, rồi prepare đọc latest/good bằng hai full scan; gộp thành một scan
cho từng nhóm. Recovery/startup áp dụng cùng quy tắc khi phù hợp.

Thêm regression snapshot giữ độc lập lifetime, đọc mới phát hiện file bị
thay và không bỏ qua history/binding lỗi. Gom incremental build/test Debug
và ASan/UBSan cho source/journal component, kiểm process contract Owner và
cross-build helpers bị ảnh hưởng. Cập nhật technical/SESSION trong cùng đợt.
Sau đó fresh QEMU 256 MiB/hai WAN-LAN NIC kiểm chuỗi năm boots; không dùng
instrumentation debug hoặc sửa image đã đo để nhận positive acceptance.

R6 đạt ba boot đầu và cả hai install/activation nhưng native health A thiếu
receipt mới; snapshot grouping chưa đủ cho positive sequence. Giữ terminal
fail và audit quiescent. Bước tối ưu kế tiếp giới hạn trong parser LAB
`boot_effect_record.hpp` và plan preparation: memoize chỉ **byte đã validate
thành công + Kind**, tối đa 128 entry × 4096 byte (512 KiB logical key), theo
thread của helper. Hit vẫn parse JSON thành giá trị mới; không giữ DOM mutable,
file authority hoặc snapshot filesystem. Miss kiểm đầy đủ schema/duplicate/
bound/canonical context như cũ, invalid không cache. File bytes/stamp/hash,
reader floors, native context/window và before-grant kiểm lại như hiện tại.
Thêm regression wrong Kind, byte thay đổi, caller sửa JSON không ảnh hưởng,
invalid không chiếm cache và eviction/bound; đo CPU lặp trên corpus record
thực trước fresh QEMU, không dùng benchmark host để nhận timing board.

`rauc_health_plan_journal.hpp::prepare` tái dùng cùng một fresh history snapshot
cho bound-to-files và revision check khi chưa mutation/callback; private
overload chỉ dùng nội bộ, load riêng vẫn scan mới. Không truyền snapshot từ
caller làm grant. Gom hai tối ưu và regression vào cùng checkpoint Debug/
ASan parser/source/Owner, cross-build helpers liên quan rồi đóng gói fresh
QEMU. Không gia hạn window, replay operation cũ hoặc sửa image đã đo để ép pass.

