# RL09 — đề xuất tích hợp rollover trước signed job 5

R36 đã hoàn tất B3. R37 triển khai phạm vi dưới đây theo yêu cầu tiếp tục
roadmap và tự duyệt của người dùng. Checkpoint hiện tại chạy native trên
Ubuntu VMware. [Kế hoạch tích hợp RL09](rl09-remaining-integrated-gates-plan.md).

## Mục tiêu và phạm vi

Chứng minh B3 và A4 đã confirm và A4 đã release source trong cùng cohort ký.
Từ trạng thái A4/B3, xác minh nhánh âm quota trước khi thu hồi. Nhánh dương
publish checkpoint v3 đến generation 2, rollover Manager, thu hồi đúng phần
đã ký nhận của B1/A2 và mở đường reserve/install/confirm signed B5. Giữ cặp
A4/B3, identity, cấu hình và dữ liệu đã kiểm. Chỉ chạy trên QEMU LAB.

- `tests/lab/rauc_config_retention.hpp` ghim selected A4/B3 và policy foreground
  v2 của từng job, checkpoint v2 generation 0 làm predecessor, cùng rolling
  frontier generation 2 từ `Retained::Capture::retirement_history`. Proposal
  v3 có cùng bytes/digest của frontier và đúng cặp reservation metadata/record
  và archive đã xác minh của B1/A2. Trước prepare, publish và reclaim, yêu
  cầu reader checkpoint v3, rolling health và Manager registry v3 trên cả
  hai slot đã ký. Kiểm lại scoped Root lock, boot/NOR, raw slot/signed pair,
  metadata/selection, policy, registry và frontier ở cut. Writer tiếp tục
  dùng original deadline và stop của từng lệnh Root.
- `tests/lab/rauc_lineage_checkpoint.hpp` mở đường ghi v3 riêng cho caller
  retention có xác minh full source và final guard. Dùng lại canonical v3,
  writer hai bank và publish bằng exchange. Giữ exact predecessor, selected
  bytes và inode/extent. Khi lỗi sau exchange, mở lại và phân biệt old/new
  head đã commit. Chỉ tiếp tục rollover hoặc reclamation từ active v3 đúng
  digest với xác minh đủ guards. Giữ hành vi v1/v2 của call site hiện hữu.
- `tests/lab/rauc_journal_slot_adapter.hpp` xử lý map rolling theo danh sách
  retirement trong checkpoint v3 đã xác minh. Trước publish, map phải đủ và
  khớp. Sau publish, chỉ bỏ liên kết đúng record ID của B1/A2 đã commit
  retirement, rồi mở lại exact suffix B3/A4 với cùng last-good. Root đo quota
  từng loại sau thu hồi. Việc GC file health window cần có chứng cứ ownership,
  định danh file và cutoff trong plan. Nếu không có đủ chứng cứ, giữ được
  trạng thái an toàn và báo dung lượng còn tính riêng.
- `tests/integration/gateway_cow_health.py`, `gateway_cow_rl09.py` và
  `tools/qemu/run-rl09-cow-lab.py` nối các bước Root từ A4 đã xác nhận.
  Một fork read-only chứng minh quota chặn trước stage/reserve và giữ nguyên
  guard state. Một fork mới cùng hash parent thực hiện prepare → publish →
  rollover/reclaim → inspect; chỉ reserve B5 sau khi đọc lại registry v3,
  checkpoint v3, latest good, cặp archive và quota thật. Job B5 dùng map
  rolling suffix từ checkpoint. Dùng lại Manager rollover hiện có. Nếu phải
  đổi hành vi Manager runtime hoặc định dạng on-disk, trình bổ sung trước.

## Tương thích và kiểm thử

Giữ format, policy schema, public API, owner, hạn thao tác, chữ ký release
và cơ chế chọn slot. Reader cũ chỉ đọc checkpoint tới floor của mình. Fixture
âm dùng một slot ký hợp lệ thiếu reader v3 và tiêu chí thực tế từ cả hai
reader, trước mọi lần ghi checkpoint hoặc thu hồi.

- CP1 C++ và Python chứng minh positive v2 → v3, exact frontier và các
  trường hợp sai generation, sai policy/reader, stale or foreign head,
  archive còn được chọn, đổi metadata/reset/NOR, mất quyền hoặc hết hạn ở
  mỗi cut. Thử crash trước/sau exchange và sau mỗi bước rollover/reclaim,
  restart có cùng checkpoint, giữ exact suffix và không thu hồi trùng. Dùng
  `tests/unit/update/rauc_install_record_test.cpp` và `rl09_cow_runner_test.py`
  cho hồi quy.
- CP2 xác minh parity trước khi ký lại helper. Chạy một QEMU mỗi lúc, ghim
  parent đã dừng và artifact manifest của từng fork. Ghi đúng job/slot/boot,
  receipt/release, dung lượng thực thu hồi, v3 Manager active/pending, các
  rows/cursor dữ liệu và credential equality. Job 5 chỉ đạt sau khi native
  health, cold readback và kiểm bootstrap/rollback tương ứng có bằng chứng.
  Kết quả board và HIL được theo dõi riêng.

## Đối chiếu ảnh ký R31

Chạy lại audit reader hiện có trong sandbox chỉ đọc trên VMware.
Cả 7 bundle R31 xác minh chữ ký với mục đích codesign. Hash ảnh ext4
khớp bundle và manifest trước khi đọc ELF. Mỗi ảnh, gồm B3/A4/B5, có
note lineage checkpoint v3, rolling health và Manager registry v3.
Kết quả ghim theo checksum của từng bundle, ảnh và ELF. Khi ký cohort
mới cần đối chiếu lại các artifact đổi bytes.

Ảnh trial R31 vẫn còn guard chặn rolling retirement. Mã runner cũng
đang chặn reserve/install job 5. Audit tĩnh xác nhận capability được
khai báo trong đúng ảnh ký. Kiểm tích hợp ghi checkpoint v3, rollover,
reclaim, quota và boot B5 vẫn cần thực hiện theo kế hoạch.
[Bằng chứng ảnh ký R31](../../build/evidence/rl09-vmware-release-proof-20261207/r31-signed-reader-floor-checked.tar).

## R37 triển khai đường rollover B5

Đường ghi v3 riêng chỉ nhận factory checkpoint v2 revision 1 làm
predecessor, rolling frontier generation 2 từ journal được Root ghim và
cặp A4/B3 đã xác minh, với A4 đang chạy. Cả hai slot phải đáp ứng reader
v3 trước prepare. Trước khi ghi staging và ngay trước đổi active head,
Root kiểm lại nguồn của proposal, metadata, signed pair, reader, policy,
lock và thời hạn thao tác hiện tại. Atomic exchange giữ head v2 và
bank v2 để kiểm lại khi mở sau lỗi. Đường cũ v1/v2 giữ hành vi hiện có.

Sau publish, Manager và Root chỉ thu hồi reservation/metadata/archive của
B1/A2 trong checkpoint đang active. Adapter có thể gặp tên health root
lịch sử trong policy signed. Nó bỏ qua đúng ID đã nghỉ trong checkpoint
v3 và vẫn buộc suffix B3/A4 mở lại với cùng bytes last-good. Health window
đã nghỉ vẫn giữ trên đĩa khi chưa có chứng cứ sở hữu và cutoff để xóa.

Runner B5 yêu cầu `--job5-quota-evidence` trỏ tới report quota của một
fork A4 khác cùng hash parent. Trước reserve trong guest, phải có Root
prepare, publish, Manager rollover, reclaim và readback đúng checkpoint,
registry, last-good, quota, trạng thái được bảo vệ và NOR. Host đối chiếu
hai fork từ báo cáo thực và gắn SHA-256 báo cáo quota vào bằng chứng cài
B5. Target B5 yêu cầu bản cài đã qua kiểm chứng trên. Deadline xác nhận
1.000 ms và đường kiểm trước khi ghi NOR giữ nguyên.

Nghiệm thu tích hợp còn cần ký bộ ảnh mới từ helper R37 đã đối chiếu
ARM64, chạy A4 và hai fork B5, kiểm reader âm trên ảnh ký, cold readback
B5 và đối chiếu rollback. Kết quả fixture chỉ xác nhận hành vi native.

CP1 R37 trên Ubuntu VMware đạt **136/136 C++ và 50/50 runner**. Regression
v2 → v3 gây dừng tiến trình tại bốn cut để kiểm mở lại old/new head,
kiểm thu hồi quyền và stop trước exchange, giữ last-good khi tiếp tục.
Runner kiểm archive sai, quota chưa giải phóng và report quota khác
parent. Lượt đầu có một lỗi fixture do mount thử `/tmp` thuộc user
thường. Đã dùng đúng mount lab root-owned 1777 và chạy lại cả bộ.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-release-proof-20261207/r37-native-cp1.tar).

ARM64 R37 khớp 151 đầu vào giao với native, chỉ ba header đổi trong
dependency closure của trial helper. Đã tái tạo ELF R36 để kiểm nền,
đối chiếu hash input link trước/sau và giữ nguyên reader notes trên
trial helper mới. Đã ghim gói Gateway, Root helper và harness cho ký
cohort sau. [Đối chiếu ARM64](../../build/evidence/rl09-vmware-release-proof-20261207/r37-arm64-parity.tar),
[đầu vào ký R37](../../build/evidence/rl09-vmware-release-proof-20261207/r37-signing-input-provenance.tar).

## R38 đọc lại B5 sau boot nguội

Runner `--job5-cold-probe` làm việc trên một bản sao mới cùng thư mục
với snapshot B5 xác nhận. Nó kiểm signed A4/B5, receipt, source release
và snapshot NOR trước khi sao. Guest đo lại checkpoint v3, registry
Manager, journal giữ generation 3–5, selection, context và health head.
Nó mở các dịch vụ để đọc lại cấu hình, thời gian, polling, archive và
quyền sở hữu credential. Nếu trạng thái đã ghim đổi trong quá trình đọc,
runner từ chối báo cáo thành công.

Host ghim dấu vết bảo vệ từ lần xác nhận B5. Fork cold phải khớp dấu vết
đó, giữ cả hai raw slot và NOR ngoài vùng biến môi trường, và chỉ cho phép
counter B giảm tự nhiên khi boot. Đường đọc này không reserve, cài đặt,
xác nhận lại hay gửi release. Giữ deadline 1.000 ms và kiểm NOR của
đường xác nhận hiện có. Báo cáo `job5-cold-report.json` nằm trên fork
riêng. Chứng cứ rollback vẫn lấy từ một fork B1 riêng theo luồng
hiện có.

Native trên Ubuntu VMware đạt 53/53. Ca thử từ chối snapshot B5 thiếu
xác nhận, head/registry/release hoặc NOR sai, hiệu ứng OTA trong lượt đọc
và cursor/sequence lùi. Gói R38 tái dùng Root helper ARM64 và signing
inputs nền đã kiểm của R37, với bốn nguồn harness thay đổi. Chưa ký
cohort R38 và chưa chạy QEMU trong checkpoint này.
[Native R38](../../build/evidence/rl09-vmware-release-proof-20261207/r38-native-cold-readback.tar),
[đầu vào chuẩn bị ký](../../build/evidence/rl09-vmware-release-proof-20261207/r38-signing-input-provenance.tar).

## R39 ca từ chối reader v2 trên cặp A4/B3

`job5_reader_v2_fixture` tạo bộ ảnh LAB riêng cho ca âm. Khi đóng gói
A4, runner sao Root helper ARM64 đã ghim của R37, hạ đúng một byte trong
ELF note lineage từ `3` xuống `2` và tạo lại manifest đo reader. Note
rolling health và hỗ trợ đọc install giữ nguyên. B3 và B5 giữ reader v3.
Ảnh A4 này dành riêng cho ca âm và runner từ chối dùng nó cho ca B5
thành công. Trình tự, schema và deadline 1.000 ms của xác nhận NOR giữ
nguyên.

`--job5-reader-v2-probe` yêu cầu snapshot A4 đã xác nhận và ghim đúng
reader của bộ ảnh âm. Guest đo ELF trong slot đang boot rồi yêu cầu Root chuẩn bị
checkpoint v3 cho cặp A4/B3 với policy thật. Ca thử chỉ đạt khi Root từ
chối tại điều kiện reader của hai slot. Guest đọc lại registry, NOR,
selection, context, health head và cả namespace checkpoint. Host đối
chiếu hai raw slot, NOR ngoài vùng counter U-Boot và đúng định danh lần
boot. Báo cáo `job5-reader-v2-report.json` yêu cầu chưa reserve B5,
chưa ghi checkpoint và chưa reclaim.

CP1 Ubuntu VMware đạt 55/55 ca runner. Hai bundle RAUC LAB thu nhỏ cùng
CA đã được xác minh chữ ký, đo ảnh ext4 và đọc lại ELF/manifest. C++
`FileView` xác nhận cặp đạt v2, giữ rolling health ở cả hai phía và từ
chối ngưỡng v3. Lượt đo đầu phát hiện file manifest của mẫu thử có quyền
ghi nhóm từ `umask` của shell. Mẫu cuối dùng quyền hợp lệ và vượt qua
kiểm tra bảo vệ file hiện hành. Bộ ảnh CP2 dương và âm đã có cấu hình
riêng với 29 mục đầu vào ghim mỗi bộ. Chạy Root trong guest và chứng minh
trạng thái giữ nguyên vẫn là phần nghiệm thu CP2. Các bundle thu nhỏ
chỉ dùng để kiểm reader native. Chưa ký bộ ảnh boot CP2 hoặc chạy QEMU.
[Bằng chứng R39](../../build/evidence/rl09-vmware-release-proof-20261207/r39-reader-v2-native.tar).

## R39 ký và kiểm ảnh CP2 trên host

Hai bộ `r39-positive-lab` và `r39-reader-v2-lab` đã ký trên Ubuntu VMware.
RAUC host kiểm codesign của 7/7 release mỗi bộ, liên kết metadata ký với
manifest và đối chiếu SHA-256 ảnh ext4. Trích ELF và manifest reader từ
ảnh đã kiểm cho thấy chỉ helper ở A4 của bộ âm hạ reader lineage xuống
v2. B3 và các ảnh khác giữ reader v3. Rolling health, Manager và tám
tệp harness đọc từ payload khớp giữa hai bộ. Mỗi bộ dùng CA LAB riêng.

Lượt chuẩn bị lấy bản ghi phiên bản QEMU từ R36 sau khi đối chiếu SHA-256
của executable và 38 gói host/kernel. Kernel và firmware cũng khớp R36.
Quy trình ký đã ghi nhận 0 lần khởi chạy QEMU. Chứng chỉ ký LAB dương hết
hạn lúc 18:56:32 UTC ngày 09/12/2026. Chứng chỉ bộ reader v2 hết hạn lúc
19:01:44 UTC cùng ngày. Trước CP2 cần kiểm thời hạn theo quy tắc xác minh
chữ ký hiện hành.

Ubuntu VMware giữ bộ dương với đủ bảy rootfs đã tái tạo và đối chiếu SHA
từ bundle ký. Bộ reader v2 giữ các bundle, đĩa boot và đầu vào đã ghim trên
VM. Bảy rootfs của bộ này đã được lưu trên Windows, phục hồi thử và đối
chiếu SHA-256. Hồ sơ ký giữ khai báo reader, kết quả verify, checksum ảnh,
log thu hồi dung lượng và cách phục hồi rootfs từ bundle. Khóa ký tạm đã
dọn sau khi xác minh. [Hồ sơ ký R39](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-offline-signing.tar) ·
[Rootfs bộ dương](../../build/evidence/rl09-vmware-release-proof-20261207/r39-positive-rootfs-storage.tar.gz) ·
[Rootfs bộ reader v2](../../build/evidence/rl09-vmware-release-proof-20261207/r39-reader-v2-rootfs-storage.tar.gz).

CP2 còn cần rollback B1 tới receipt và readback toàn sector NOR, chạy
nhánh dương tới A4, tách fork quota và B5, rồi đọc lại sau boot nguội. Ca
âm cần dựng tới A4/B3 dưới bộ reader v2 và quan sát Root chặn trước lần ghi
checkpoint đầu tiên. Audit R32 ghi nhận `fallback_receipts=0` và NOR vẫn
khớp preimage. Audit R36 có bằng chứng receipt B3 và NOR đúng effect của
B3. Hai mốc này xác định các gate cần kiểm lại trong cohort R39.

### Tiền kiểm dung lượng và staging A4

Đã giải nén qua luồng đọc 18 rootfs từ các bundle ký R20, R21 và R26.
Mỗi ảnh khớp kích thước và SHA-256 với bản raw cùng manifest đã ghim.
Giữ bundle và manifest để phục hồi, dọn bản raw dư sau khi lưu báo cáo
về Windows. Ảnh R23 có inode dùng chung nên được giữ nguyên. Snapshot
B1/A2/B3 của R36 và hai bộ ảnh R39 vẫn dùng được theo cách lưu của từng bộ.
[Đối chiếu ảnh và staging A4](../../build/evidence/rl09-vmware-release-proof-20261207/r39-preflight-recovery-audit.tar).

Runner R39 đã chạy `--stage-successor-inputs` trên snapshot B3 của R36
để tạo template policy và ghim bundle A4. Hai nhánh thử chỉ sao đĩa bằng
`cp --reflink=auto --sparse=always` và dựng lại payload với hàm của runner.
Mỗi nhánh khớp SHA-256 của sáu đĩa và khớp 21 tệp payload trước khi dựng
lại. Đo được đỉnh cấp phát thêm 2.798.407.680 byte khi giữ cả hai nhánh.
Đĩa nguồn giữ nguyên SHA-256, gồm state đã kiểm offline của R36. Hai
nhánh thử và staging A4 đã được dọn, còn 6.059.282.432 byte trên VM.
Số đo này áp dụng cho ảnh R36 đã có dữ liệu đến B3. CP2 cần đo lại dung
lượng từ A4 đã xác nhận trước khi tạo các fork B5. Chưa khởi chạy guest.
[Bằng chứng đo dung lượng](../../build/evidence/rl09-vmware-release-proof-20261207/r39-storage-native-preflight.tar).

### R39 lỗi vòng đời khóa khi mở lại suffix B5

CP2 qua B1, A2, B3, A4 và ca quota B5. Nhánh B5 dương dừng khi Root
mở lại kho health sau publish. Offline từ bản sao journal xác nhận head
đã chuyển v2/revision 1/generation 0 sang v3/revision 2/generation 2,
đúng digest đã ghim trong ca quota. Manager vẫn ở v2/revision 17,
chưa có reserve B5, hai slot và NOR ngoài vùng biến môi trường giữ nguyên.
[Serial B5](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-b5-install.tar) ·
[Readback B5 sau publish](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-b5-postpublish-offline.tar).

`rauc_config_retention.hpp` sao map `RetainedHead` nên hai root B3/A4
vẫn giữ flock khi `Retained::open` mở lại cùng root. Sửa vòng đời ngay
trong bước reopen của kế hoạch rollover đã duyệt. Trước reopen, dưới
cùng Root lease, ghim binding và selected head bằng protected file, ghi
digest frontier đã xác minh và bỏ đúng hai handle B3/A4. Giữ handle prefix
B1/A2 tới cuối lần publish. Reopen qua đường kiểm đầy đủ hiện có, đối
chiếu exact binding/head, định danh file, frontier và last-good, rồi
gắn lại hai handle suffix để kiểm guard cuối. Giữ deadline gốc, NOR,
reader floor, thứ tự publish/rollover/reclaim và format. Regression mở
cùng root khi khóa còn sống, mở lại bằng pin sau nhả khóa, đổi head hoặc
file identity và expiry. Bản sửa đi cùng R40; nhóm native **139/139** đạt,
gồm tái hiện xung đột khóa, từ chối khi handle cũ còn tham chiếu, reopen
đúng frontier và từ chối inode khác hoặc yêu cầu dừng. Sau ARM64 cần ký
cohort mới để kiểm B5 dương. Ca reader v2 R39 chạy độc lập.
[CP1 R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-native-cp1.tar) ·
[Đối chiếu ARM64 R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-arm64-parity.tar).

### R39 QEMU xác nhận reader v2 bị từ chối trước khi ghi

Bộ ảnh âm đi qua B1, A2, B3 và A4 với RAUC trên Ubuntu VMware. Ca B5
trên bản sao từ A4/B3 trả đúng `retained_reader_floor`, trước prepare,
publish và reserve. Reader đang chạy là bản v2 đã ký trong A4. Đọc lại
chỉ thấy namespace checkpoint v2 và đúng lineage trước probe. Hai slot
đã ký và vùng NOR được bảo vệ khớp oracle, chỉ boot counter thay theo
lần boot thử. Sau khi lưu evidence, dọn các rootfs khớp archive Windows
và các ảnh raw còn bản sao chính xác ở parent. Giữ state/NOR của probe.
[Reader v2 QEMU R39](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-reader-v2-denied.tar).

### R40 watchdog host dừng B5 sau khi cài

Ca quota B5 R40 đạt. Nhánh dương từ cùng A4/B3 đã publish checkpoint
v3, rollover Manager, thu hồi B1/A2, giữ B3/A4 và kiểm lại quota. Đã
reserve B5 và cài bundle vào B. Serial đến `activate` thì watchdog
900 giây của host runner kết thúc QEMU. Offline đọc đúng digest v3,
Manager v3 revision 22, có reserve B5, slot A và đuôi NOR giữ nguyên.
B5 chưa có báo cáo activate/confirm/cold, nên chưa đạt trọn gate.
[Quota B5 R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b5-quota.tar) ·
[Terminal B5 R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b5-install.tar).

### R42 dành thêm thời gian host cho ca B5 dương

Thêm tham số keyword-only cho watchdog trong
`tools/qemu/run-ota-signed-install-lab.py`. Mặc định giữ 900 giây ở
các caller hiện có. `tools/qemu/run-rl09-cow-lab.py` truyền 1.500 giây
chỉ cho ca `--successor-install-probe` đã xác minh job 5 và chứng cứ quota.
Các ngưỡng giới hạn serial, process cleanup, deadline 1.000 ms trong
guest, Root operations và NOR guards giữ nguyên. Không đổi guest payload,
binary có chữ ký, profile, schema hay trạng thái ảnh.

Regression native trong `tests/unit/update/rl09_cow_runner_test.py` kiểm
đường B5 có override, mọi boot khác còn mặc định, và timeout vẫn đóng
QEMU. CP2 ghim lại host runner, dùng fork mới từ A4 R40 đã dừng cùng
quota report đã xác minh thuộc exact parent. Giữ ảnh watchdog cũ phục vụ
đối chiếu. Nếu B5 cài và activate đạt thì chạy target, source release,
ngoại tuyến và cold reopen theo pipeline. Chạy một QEMU mỗi lúc.

Người dùng đã duyệt. Tham số `job5_install` chỉ có hiệu lực ở cold
generation install, được truyền sau kiểm hồ sơ quota của job 5. CP1
Ubuntu VMware đạt 57/57, gồm thời hạn 900/1.500 giây và cleanup QEMU khi
quá hạn. Khi kiểm provenance lại sau R40, dùng bản `initial-inputs.json`
đã lưu lúc ký cho hash khởi tạo, và đối chiếu snapshot A4 đã xác nhận theo
hash checkpoint riêng. Không dùng manifest khởi tạo để chứng minh ảnh
đã thay đổi trong những phase cài đặt hợp lệ.
[CP1 R42](../../build/evidence/rl09-vmware-release-proof-20261207/r42-native-cp1.tar) ·
[Readback sau watchdog R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b5-postwatchdog-offline.tar).

### R42 đạt cài và xác nhận B5, còn kiểm archive sau cold reopen

R42 từ snapshot A4/B3 đã kiểm lại quota, publish v3, rollover Manager,
thu hồi B1/A2, giữ B3/A4, reserve, cài và activate B5. Target có receipt
và last-good đúng operation, nhả source, đọc lại cấu hình và dữ liệu.
Offline khớp toàn sector NOR, registry v3 và cặp A4/B5. Cold boot chọn
đúng B và qua phép kiểm Root readback, sau đó dừng ở `PRAGMA
integrity_check` của archive IEC104 với `sqlite3.OperationalError` trong
lúc Connector còn chạy. Cần đối chiếu SQLite từ snapshot đã dừng để phân
biệt lỗi đọc đồng thời với lỗi dữ liệu.
[Target B5 R42](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-target.tar) ·
[Ngoại tuyến B5 R42](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-offline.tar) ·
[Serial cold B5 R42](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-cold.tar).

Đọc ngoại tuyến trên bản sao của ảnh B5 đã xác nhận và ảnh cold đã dừng.
Hai bản đều đạt `integrity_check` và khớp đủ bốn hàng IEC104 với witness
trước OTA, gồm lineage và payload. Cursor giữ 1, sequence từ 716 lên 734.
Đã kiểm SHA hai ảnh nguồn sau đọc và dọn bản sao ext4, SQLite, WAL và
witness tạm. Gate cold tích hợp vẫn cần report terminal của harness.
[Đối chiếu IEC104 ngoại tuyến](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-cold-sqlite-witness.tar).

Kiểm ngoại tuyến riêng đã đọc `selection`, install context, registry,
health head và lineage bank trên bản sao có replay ext4. Cả hai ảnh
khớp SHA đã ghi lúc xác nhận B5. Raw A4/B5 khớp ảnh đã ký, toàn vùng
NOR ngoài env giữ nguyên, env chỉ giảm `BOOT_B_LEFT` từ 3 xuống 2.
Đã xác minh ảnh nguồn giữ nguyên và dọn bản sao test sau khi đọc.
[Đối chiếu Root, slot và NOR](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-cold-protected-audit.tar).

Đã chạy lại đúng ca cold với runner R42 từ snapshot B5 đã xác nhận,
trên fork mới có cùng SHA nguồn. Lần hai tái hiện `OperationalError`
ở cùng `archive_state` khi chạy `PRAGMA integrity_check`. Cả hai lượt
cold đều dừng ở bước đọc archive trong guest. Đã xác minh B5 gốc và
fork lỗi đầu vẫn giữ SHA sau lần thử lại.
[Serial lần thử lại](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-cold-retry.tar).

### R44 đọc archive cold B5 sau khi Connector dừng sạch

Mục tiêu là giữ đọc lại dữ liệu thật từ đúng boot B5 và tránh đọc archive
đang được Connector ghi. Trong `inspect_job5_cold` của
`tests/integration/gateway_cow_health.py`, chờ nguyên điều kiện ready và
giữ snapshot applied polling của runtime, sau đó dừng và reap Supervisor
cùng các service qua `stop` hiện có trước khi đọc các store và archive.
Giữ kiểm nguyên identity, witness, exact rows/payload, cursor/sequence,
SQLite integrity, credential, committed Root registry/head và toàn NOR.
Dừng lỗi, dữ liệu hoặc guard sai phải chặn report. Không sửa SQLite,
production ABI/schema, helper ký, rootfs, health timing hoặc thứ tự effect.

Thêm regression trong `tests/unit/update/rl09_cow_runner_test.py` kiểm
ready → snapshot runtime → stop/reap → archive read → state recheck.
Ca dừng lỗi chặn readback và không báo đạt. CP1 native xong mới dùng
overlay guest của harness đã hash và tạo fork mới từ exact ảnh B5 đã
xác nhận. Giữ ảnh cold R42 để điều tra và tái dùng signed bytes khi
đối chiếu manifest cho thấy chỉ payload thử nghiệm thay đổi.

Tiền kiểm đã ghim SHA của snapshot B5, bảy bundle R40, runner host R42
và tám tệp harness. Toàn bộ harness hiện có khớp giữa source mở bởi
runner, thư mục staging và nội dung đọc từ payload ext4. Khi chạy R44,
đối chiếu lại để xác nhận mọi thay đổi trong guest payload thuộc đúng
phạm vi harness đã duyệt.
[Manifest đầu vào cold B5](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-cold-baseline.tar).

Người dùng đã duyệt R44. Harness chờ readiness, lấy trạng thái Runtime
rồi dừng và reap các service trước khi đọc kho cấu hình và archive IEC104.
Sau khi đọc, harness đối chiếu lại Root state và NOR bằng kiểm hiện có.
Native trên Ubuntu VMware đạt 57/57, gồm thứ tự shutdown/readback, ca
dừng lỗi và ca health head đổi.
[CP1 R44](../../build/evidence/rl09-vmware-release-proof-20261207/r44-native-cp1.tar).

CP2 R44 đạt trên fork mới của snapshot B5 đã xác nhận. Boot lạnh vào
slot B, generation 5, giữ witness trước OTA và đọc lại kho cấu hình,
polling, time và archive IEC104. Archive qua kiểm toàn vẹn SQLite, có đủ
4 dòng, cursor 1, sequence 719. Identity và credential được giữ. Root
selection, context, registry, health head và lineage khớp snapshot;
hai raw slot đã ký và vùng NOR ngoài boot environment giữ nguyên.
Cold reopen ghi nhận 0 lần dispatch effect. Ảnh B5 gốc vẫn khớp toàn
bộ SHA đã ghim. Giữa hai payload chỉ đổi `gateway_cow_health.py` trong
8 tệp harness kiểm; index của 7 bundle đã ký giữ nguyên.
[CP2 R44](../../build/evidence/rl09-vmware-release-proof-20261207/r44-cp2-b5-cold.tar),
[đối chiếu nguồn và ảnh](../../build/evidence/rl09-vmware-release-proof-20261207/r44-cp2-b5-cold-provenance.tar).
