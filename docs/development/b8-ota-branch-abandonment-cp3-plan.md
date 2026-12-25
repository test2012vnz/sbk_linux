# B8 CP3 · Thu hồi job OTA qua hai slot đã ký

Ngày 12/12/2026. Người dùng đã duyệt CP3. CP0–CP2 đã kiểm Root/Manager
native với nguồn boot, effect và archive mô phỏng. CP3 thay các nguồn đó
bằng dữ liệu thật của guest QEMU ARM64 trên Ubuntu VMware, kiểm khởi động
hai slot đã ký và chống replay sau rollback. B2, B10, board và HIL để sau.
[Kết quả CP0–CP2](b8-ota-branch-abandonment-plan.md#kết-quả-ngày-12122026).

## Nguồn bằng chứng dùng trong CP3

| Nguồn | Dùng lại từ code hiện có | Bổ sung cho B8 |
| --- | --- | --- |
| Boot, hai slot và last-good | `capture_linux_nor_boot`, `environment`, `authenticate_installed_archives`, detached slot mount chỉ đọc, `SlotPair` và `Retained::open` trong đường retention RL09. | Root ghim boot ID, block device đang chạy, raw A/B, whole NOR sector, context/selection, trial/fallback, last-good và protected journal. Tìm tham chiếu theo registry/reset/job/operation/branch/store/release. Pin exact nguồn qua các bước thu hồi, đọc lại khi qua reboot. |
| Effect và reservation | `RootConfigPublisher::inspect_jobs`, `RootJobRecordStore::inspect_inventory`, `rauc_install_lab` và guard activation/health dùng cùng Root owner. | Effect owner ghi trạng thái trước thao tác đầu tiên có thể đổi NOR, slot hoặc phát lệnh cài/activation. Chỉ terminal do owner xác nhận trước effect mới được đóng theo B8. Quyết định dựa trên receipt bền vững, đối chiếu toàn NOR và raw slot, writer đã dừng và quyền dispatch đã khóa. Intent dở, mất ACK sau dispatch hoặc writer chưa quiesce giữ job để reconcile. |
| Archive, installed reference và staging | `rauc_config_retained_slots::Inventory`, `authenticate_installed_archives` và staging owner. Inventory đã ghim archive root, owner lock, bundle, record và draft. | Root dùng view từ owner dưới khóa, kèm candidate staging và lease đang giữ. Entry lạ, draft, staging còn bind job hoặc archive còn người đọc đều giữ quota. Đối chiếu exact record/bundle identity; status/report và tên path chỉ dùng để chẩn đoán. B8 chỉ dọn branch, việc nhả archive/staging thuộc owner hiện tại. |

Luồng RL09 hiện reserve metadata và Root record trước khi Manager
hold/prepare. Release source hiện có proof riêng cho confirm hoặc fallback.
Vì vậy ca dương CP3 cần **đường đóng trước effect cho đúng scope đã reserve**.
Thêm bước Root khóa re-entry bền vững, xác minh đầy đủ hai reservation đã
commit, effect chưa bắt đầu, archive/draft/staging đã nhả, rồi đóng chính hai
reservation và đúng source hold qua owner tương ứng. Dùng cùng ID/plan/reset,
manifest, inode và preimage. Chỉ bước đầu tiên này được thực hiện khi còn
reservation sống về mặt metadata. Manager chỉ thu hồi entry sau khi toàn bộ
tham chiếu đã đóng. Pre-manifest thiếu dữ liệu, partial/foreign Root record,
job từng qua ranh giới effect và archive hết quyền chưa được owner xác nhận
đều giữ nguyên. Giữ nguyên cơ chế release sau confirm/fallback và rollover.
[Reservation](../../tests/lab/rauc_config_reservation.hpp) ·
[Install](../../tests/lab/rauc_install_lab.cpp) ·
[Scope release](config-source-maintenance.md#release-source-hold-sau-health-của-slot-đích) ·
[Inventory retention](../../tests/lab/rauc_config_retention.hpp) ·
[Kho archive](../../tests/lab/rauc_config_retained_slots.hpp).

## Thiết kế tích hợp và tương thích

1. **Một owner cho mỗi kho.** Root giữ khóa OTA/global và là writer duy nhất
   của `BranchAbandonmentIndex`. Manager tiếp tục sở hữu registry và thư mục
   branch. Permit CP2 là object trong cùng process. CP3 dùng maintenance
   worker của Manager với UID/GID Manager, theo mẫu rollover. Worker nhận
   lệnh một lần qua kênh riêng từ Root, kiểm peer/PID, lifetime, scope và exact
   intent. Manager tra admission qua cùng Root owner, kể cả `hold/begin`,
   prepare/recover và lúc khởi động lại có dấu hủy đang dở. Root kiểm hiệu lực
   trước các bước detach, unlink và commit. IPC cần bounded, fail closed khi
   mất Root hoặc hết deadline. Giữ lease OTA toàn cục, nhả mutex trạng thái
   nội bộ trước khi đợi IPC. Quy trình handoff tránh mở độc quyền cùng
   `owner.lock` từ hai process.
   Root chỉ ghi hoàn tất sau khi kiểm lại registry đã commit đúng revision
   và đích đã vắng. Kênh lệnh thuộc LAB/supervisor, quyền Web/Cloud giữ nguyên.
2. **Crash và re-entry.** Trình tự là chặn replay bền vững → đóng tham chiếu
   đã xác minh → thu hồi theo exact inode → commit bỏ entry → đọc lại và ghi
   hoàn tất. Khi reboot, giữ cùng cancellation/scope và lấy boot/lease mới
   để xác minh lại. Digest bền vững dùng các định danh không đổi qua reboot;
   boot UUID và thời hạn thuộc chứng cứ hiện tại, không dùng lại permit cũ.
   Nếu selection, reset, owner, inode hoặc trạng thái tham chiếu đã đổi thì
   dừng và giữ fence. Dùng lại CAS/reopen hiện có, không hồi tố grant hay
   chạy lại effect sau crash. Deadline Root 1 giây và toàn bộ kiểm tra trước
   NOR của các đường install/activation/health được giữ.
3. **Reader trước writer.** Đề xuất capability `branch-abandonment:1` riêng
   cho Root và Manager, lấy từ ELF note/metadata của executable trong từng
   raw slot đã xác minh chữ ký, manifest và hash. Capability phải đi cùng
   hành vi đọc index/fence khi hai slot khởi động. Chỉ bật writer sau khi cả
   current và fallback đủ capability. Khi đã bật, OTA từ chối candidate mà
   nếu boot hoặc rollback sẽ đi vòng qua fence. Giữ codec registry v1–v3,
   installed reference v1–v2 và reader cũ cho môi trường chưa bật. Trạng thái
   đóng trước effect thuộc journal riêng có version; nếu cần thêm phase, mới
   kiểm rõ tương thích và crash qua từng phiên bản trong kho riêng. Không
   tự suy trạng thái hủy cho job cũ. Cap bốn job và 32 dấu hủy giữ theo
   CP2. Dấu thứ 33 trả `capacity` rõ ràng; mở rộng vận hành dài hạn cần cutoff
   bền vững chống replay, ngoài CP3 này.

## Phạm vi file dự kiến

- **Root, effect và index** — `apps/update-agent/config_branch_abandonment.cpp`,
  `config_branch_publication.cpp`, `root_job_records.cpp`, header tương ứng,
  `libs/storage/{src,include/sbk_edge/storage}/config_branch_abandonment.*`.
  Adapter QEMU tại `tests/lab/rauc_config_branch_abandonment.hpp` (mới),
  `rauc_config_branch_writer.hpp`, `rauc_config_reservation.hpp` và
  `rauc_install_lab.cpp`. Dùng adapter retention/reader hiện có, sửa hẹp nếu
  cần trả view đã ghim cho B8.
- **Manager, startup và reader gate** — `apps/manager/config_branch_prepare.cpp`,
  `config_branch_foreground.hpp`, `config_ipc_lab.cpp`, phần admission trong
  `libs/storage/src/config_branch_registry.cpp`,
  `platform/linux/include/sbk_edge/platform/linux/config_branch_reader_note.hpp`,
  `platform/linux/src/release_files.cpp`, `tests/lab/rauc_reader_source.hpp`,
  `rauc_root_reader_note.cpp`, `rauc_trial_lab.cpp` và phần điều phối liên quan
  trong `packaging/service/sbk-edge-supervisor.py`. Kênh riêng dùng đường
  parent/worker và quy tắc lease từ rollover/broker. Thay IPC production hoặc
  schema công khai cần kế hoạch riêng nếu phát sinh.
- **Build và nghiệm thu** — `tests/CMakeLists.txt`, unit/contract tương ứng,
  `tools/qemu/ota_root_readers.py`, `tools/qemu/run-rl09-cow-lab.py`,
  `tests/integration/gateway_cow_rl09.py` và các helper kiểm cold/fallback
  hiện có. Cập nhật tài liệu kỹ thuật B8, Root job records, reader gate,
  báo cáo rà soát và `SESSION.md` cùng kết quả.

## Thứ tự chạy trên Ubuntu VMware

| Bước | Ca kiểm và điều kiện đạt |
| --- | --- |
| **CP3a · Native, trước khi ký** | Chạy Debug/Release và ASan/UBSan, TSan theo phạm vi Root, Manager, IPC và lifecycle. Kiểm từ đường reserve/hold/prepare thật để tạo job dở và đóng đúng scope. Fault tại trước/sau commit dấu hủy, đóng từng reservation/hold, detach, unlink, CAS và mất ACK. Kiểm stop/deadline, peer chết, scope/reader/reset/slot/preimage đổi, archive còn lease, effect đã bắt đầu hoặc chưa xác định. Ca âm giữ quota và dữ liệu, ca dương reopen hoàn tất đúng một lần. Nếu đường reserve thật không cung cấp chứng cứ đủ để đóng grant cũ, giữ B8 mở và xử lý blocker trước khi ký. |
| **CP3b · Signed negative và quota/thu hồi** | Ký cặp A/B đủ B8 và dùng ảnh fallback đã ký thiếu capability có provenance xác minh được. Với cặp có fallback cũ, thử B8 và xác minh bị chặn trước dấu hủy hoặc xóa. Với cặp đủ, dùng ba job thật đang được giữ và một job dừng tại prepare, kiểm job mới bị quota Manager chặn trước thu hồi. Kiểm quota Root và archive riêng để xác định đúng blocker. Sau đóng đúng một job đã hết tham chiếu, job thứ năm có identity mới phải reserve/prepare qua luồng thật. Kiểm state trước/sau của hai raw slot, toàn sector NOR và vùng NOR ngoài environment, context/selection, journal/last-good, các archive/branch còn giữ. Ca B8 thuần giữ số dispatch install/activation/health của job bị hủy bằng 0. |
| **CP3c · Crash, rollback và cold reopen** | Từ snapshot đã dừng, fork ca crash sau dấu hủy hoặc sau detach, reboot và tiếp tục đúng entry. Dùng job thứ năm đã reserve/prepare để signed install/activate. Trong trial, chạy Root/Manager từ chính slot đích và thử replay job đã hủy trước health confirm. Giữ trial chưa xác nhận để U-Boot tự trừ attempts rồi về slot nguồn theo runner RL09. Lặp lại replay trên slot nguồn sau rollback và một lượt cold reopen. Xác minh release/helper SHA và boot ID của hai reader, replay bị chặn trước reserve/prepare/dispatch ở cả ba mốc. Đối chiếu toàn sector NOR theo thay đổi hợp lệ của bootloader và job thứ năm, raw slots, receipt job cũ, config/profile, IEC104 archive/cursor và kết quả so sánh identity/credential. |

QEMU full-system ARM64 chạy tuần tự một guest. Ký lại slot chứa binary
đã sửa, pin source closure, toolchain, kernel/profile, slot/bundle/helper và
payload hash trước boot. R42/R44 là bằng chứng đối chứng cho runner và baseline,
cần xác minh artifact trước dùng lại. Nếu cần nguồn mới thì build/sign mới.
Chỉ fork khi guest đã dừng; lưu terminal/serial, manifest, witness trước/sau,
log của owner và đọc lại offline trước khi dọn file tạm/ảnh hết tham chiếu.
[Runner RL09](../../tools/qemu/run-rl09-cow-lab.py) ·
[Bằng chứng RL09](rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware) ·
[Quy trình kiểm CP3](testing-checkpoints.md).

**Điều kiện chốt B8 trong phạm vi Ubuntu VMware.** Native đạt, cặp signed
A/B thực sự khởi động và giữ fence qua rollback/cold reopen, cặp có reader
cũ bị chặn trước khi ghi, crash không hồi sinh job, quota nhả đủ cho job mới
và mọi dữ liệu còn tham chiếu được giữ. Báo cáo riêng giới hạn 32 dấu hủy,
chính sách phát hành và kiểm chứng board khi bàn giao.

## Quan sát nguồn trước effect

`--inspect-b8-sources <policy>` là lệnh nội bộ của trial helper LAB, dùng
policy `sbk.edge.rauc-config-b8-inspect` v1 và cùng các root được bảo vệ của
retention. Root đo metadata ledger đã finalize, reservation record có inode,
envelope và extent chưa dùng, cùng selection/context. Chỉ bỏ đúng reservation
này khỏi view journal của các job trước khi đã kiểm được preimage của nó.
Lệnh đọc actual boot, NOR và raw slot theo last-good đã xác nhận, ghim kho
archive và staging, rồi đo lại các nguồn trước khi trả báo cáo. Pending draft,
gói staging còn hiện diện hoặc archive không xác minh được làm cổng archive
trả false. Lệnh luôn trả `abandonment_authorized=false` khi có báo cáo.

`sbk.config.branch-abandonment:1` là ELF note riêng. Mã đọc đối chiếu note
trên executor đã đo của Root và Manager. Chưa khai báo capability cho binary
nào vì chưa có đường đóng grant và chống replay qua signed startup. Deadline
và các guard ghi NOR của OTA giữ nguyên.

Đường đóng trước effect còn phải thu hồi đúng hai extent chưa dùng của
metadata context/selection và reservation Root dưới cùng dấu hủy bền vững.
Đường `reclaim_retired` hiện dành cho job đã có successor ở cả hai slot;
ledger bị xóa ở đó đã qua publication. Chưa dùng được đường này để dọn
reservation pre-effect. Đây là cổng trước khi ký và chạy rollback B8.

## Checkpoint native ngày 12/12/2026

- Debug trên Ubuntu VMware build được trial helper và các bộ Root/Manager.
  10/10 ca B8 và 27/27 ca ELF reader đạt ở build cuối. Đã kiểm từ hai kho
  reservation thật với đúng plan, khác scope, grant còn mở, stop và bytes đã
  dùng. Ca ELF đọc đúng note, từ chối note thiếu/sai/trùng và helper khác
  SHA mà metadata khai báo.
- Các bộ Config Owner, Root Records và Root Publication có 275 ca đạt ở
  lượt thường, 13 ca IPC còn lại đạt khi chạy riêng trong user namespace
  UID/GID 0. Bộ reader/journal rộng còn 46 ca nền bị chặn ở atomic link
  `O_TMPFILE`/`AT_EMPTY_PATH` và một ca skip cần ext4 loop fixture. Probe
  syscall độc lập trả `ENOENT` trong môi trường VM hiện tại. Ca ELF mới lỗi
  fixture metadata ở lượt rộng đã sửa và đạt trong lượt tập trung cuối.
- CP3 còn mở. Cần hoàn tất việc đóng trước effect và chặn replay trên cả
  hai reader khi khởi động. Chưa ký ảnh mới, chưa boot QEMU hay xác minh
  rollback CP3. Deadline Root 1 giây và các guard ghi NOR giữ nguyên.

[Bằng chứng native](../../build/evidence/review-b8-cp3-20261212/native-evidence.tar.gz)
đã đối chiếu SHA-256 `c9d03989f8b3f21c4ba7df3137925cf7fa0c5d40b41b894173036430a27d55d8`
và hash của 12 file nguồn. Đã dọn 2.248.892.416 byte scratch sau khi xác nhận
không còn process sử dụng. Giữ cache và artifact có sẵn.

## Đóng reservation trước effect trong composition native

`RootBranchAbandonment::run_pre_effect` đo lại hai reservation đã finalize
và yêu cầu nguồn có thẩm quyền xác nhận job chưa phát effect. Metadata phải
có cả hai extent chưa dùng theo manifest. Một stage đã có bytes vẫn có thể
được publisher quan sát là `reserved`. B8 giữ nguyên stage đó và từ chối
đóng. Root job records cũng phải còn nguyên inode, envelope và extent chưa
dùng. Kết quả từ `--inspect-b8-sources` vẫn chỉ dùng để chẩn đoán.

1. Root commit dấu hủy kho riêng format v2 trước khi dọn. Record gắn đúng
   hai reservation ID, installation operation, context/selection SHA-256,
   manifest, inode các root và khóa, cùng quyền xóa đúng source hold. Index
   vẫn đọc v1. Codec registry v1–v3 và format journal OTA giữ nguyên.
2. Root đổi tên ledger metadata sang `.retiring` rồi sync. Manifest giữ
   bằng chứng của hai extent cho đến khi cả hai được kiểm và xóa bền vững.
   Root đóng kho job records theo exact pin. Restart chỉ tiếp tục với cùng
   reservation, không thay inode hay cấp lại grant. Một extent cùng tên đã
   đổi inode khiến transaction dừng và quota còn bị khóa.
3. Manager chỉ bỏ branch và entry sau khi hai kho Root đã đóng. Nếu có
   source hold của đúng job/plan/reset, Manager xóa hold cùng CAS bỏ entry.
   Root ghi dấu hoàn tất sau khi Manager trả trạng thái commit đúng revision.
   Admission chặn cả prepare operation và installation operation qua reopen.

Đường này đã có caller trong composition native và lệnh nội bộ
`--close-b8-job` của trial helper LAB. Lệnh đóng chỉ nhận receipt `cancelled`
bền vững của Supervisor trước dispatch, khớp job, plan và gói, dưới khóa
staging hiện có. Candidate stage và health window phải rỗng, hai raw slot
và NOR phải khớp last-good. Root đo lại journal, archive và hai reader qua
toàn bộ chuỗi thu hồi.

Sau khi đóng hai reservation, Root chuyển bước dọn thư mục branch và commit
registry cho worker chạy với UID/GID Manager. Kênh UNIX riêng giới hạn lệnh
và kiểm PID/UID/GID ở cả hai đầu. Worker đóng descriptor thừa hưởng từ Root,
giữ cùng thời hạn và xin Root cho phép trước từng bước ghi. Root so toàn
sector NOR tại các bước đó, chờ worker kết thúc rồi đọc lại registry mới
ghi hoàn tất. Supervisor yêu cầu policy Manager và các pha Root chỉ cùng
kho fence. Đường startup bình thường mở fence trước khi hạ quyền. Pha có
handoff từ Root dùng quyền được cấp qua broker cùng scope.

Trial, installer và health helper LAB dùng cùng hàm mở Root storage.
Nếu policy được ghim có `records.abandonment_root`, hai store Root cùng mở
kho fence đã provision. Mở kho từ policy không tạo dấu hủy và không quảng
bá capability. Alias với các Root store, health window hoặc lineage được
từ chối. Lượt chạy cấu hình cũ dùng đúng đường cũ.

### Bằng chứng native cho lệnh đóng và startup

- Ubuntu VMware build được Manager, trial, installer và health helper.
  Suite đóng chạy lại **13/13**, gồm bảy điểm crash, source hold, inode và
  chặn replay. Bộ reader và nguồn Root đạt **29/29**, gồm receipt terminal
  thuộc đúng job được phép qua bước staging, receipt sai bị chặn.
- Suite Supervisor COW đạt **32/32**. Lượt rộng có một ca kiểm vocabulary
  của log timing không nhận `await_storage_inspect`. Lưu nguyên log lượt rộng.
- ASan/UBSan của transaction đóng đạt **13/13** trước khi nối worker LAB.
  Lượt này chưa xác minh worker với UID/GID Manager tách biệt trong guest.

[Archive native](../../build/evidence/review-b8-close-20261212/native-evidence.tar.gz)
có SHA-256 `861a07103c637d49576031902dee87d2108b00d2eb271031c03f426e72c1f3d1`
và 26 hash đầu vào đã so với Windows.

### Điều kiện đặt ra trước khi ký

Đường prepare native ghi inode thư mục target vào index ngay khi tạo.
Đường Manager đã hạ quyền trong guest cần truyền chứng cứ này về Root trên
kênh riêng đang giữ lease. Root phải kiểm đúng inode khi Manager vẫn giữ
khóa. Một thư mục có sẵn cùng tên không đủ để Root cho phép thu hồi. Cần
kiểm handshake qua hai process và recovery trước khi khai ELF note B8.
Chưa có ảnh ký hoặc bằng chứng rollback của CP3 trong checkpoint này.

Phần ghi inode dùng kênh riêng của pha `prepare` do Supervisor cấp cho đúng
hai process. `ConfigBranchPrepare` tạo và giữ khóa thư mục theo đường hiện
tại, rồi xin ghi nhận trước khi chép dữ liệu. Root đọc lại đúng registry
entry đã commit, thư mục vừa tạo và hai owner lock dưới các thư mục đã
provision. Plan, job, operation, registry/reset, source hold và branch được
lấy từ lease hiện có. Root ghi pin và trả ACK sau sync, Manager đo lại
inode trước khi chép. Root giữ quyền ghi index, cả hai phía dùng thời hạn
gốc. Các ca cần kiểm gồm process chết ở từng ranh giới, mất ACK, thế inode
và lease hết hạn. Khi mở lại, chỉ chấp nhận pin đã commit hoặc pin đang
settle của đúng operation có preimage còn khớp. Nếu chết trước khi có pin
bền vững, giữ job để phục hồi theo owner, không thu hồi theo tên thư mục.

Pha này thuộc `config_branch_prepare`, startup/broker LAB của Manager,
`rauc_config_branch_writer.hpp` và Supervisor. Payload công khai và format
registry giữ nguyên. Sau khi native xác minh được đường ghi pin, mới khai
ELF note, ký ảnh và chạy các cổng CP3b–CP3c.

### Lịch sử ba job và một reservation chờ đóng

Root chỉ coi ledger lịch sử đã commit nếu nối được tới metadata đang chọn.
Mỗi manifest lịch sử được ghim theo inode và bytes. Root kiểm lại đúng thứ
tự revision, SHA-256 của hai preimage và áp lại bước chuyển context/selection.
Giữ nguyên mọi ledger lịch sử. Chỉ reservation B8 đang được kiểm riêng mới
được tách khỏi lần đọc lịch sử. Ledger dở, chuỗi đứt hoặc manifest sai đều
giữ quota và chặn thu hồi.

Debug trên Ubuntu VMware đạt **57/57** ca publication và **13/13** ca đóng.
ASan/UBSan đạt **15/15** ca trên hai bộ này, gồm chuỗi ba job đã publish,
manifest đổi, thiếu mắt xích và mở lại sau `.retiring`. Lỗi
`await_storage_inspect` của Supervisor tái hiện cùng kết quả trên bản đối
chứng đã bỏ riêng thay đổi B8.

Lượt cuối đạt **30/30** ca reader và nguồn Root. Ca socket mới chạy hai
process thật, kiểm peer sai PID/UID, frame quá dài, peer đã thoát và work
đã stop/hết hạn. Ca này dùng user namespace trên Ubuntu VMware. Đường
handoff thực với UID/GID Manager của guest vẫn là cổng trước khi chốt CP3.

[Bằng chứng cuối](../../build/evidence/review-b8-history-20261212/native-evidence.tar.gz)
có SHA-256 `97bf4f8c20095928ee6ca4b52e615519e53c074745cccf36e273b0282ba8c560`
và 27 hash đã đối chiếu với Windows. Đã dọn 2.633.031.680 byte scratch
trên VM sau khi xác nhận archive. Giữ mirror và cache Debug cho bước nối
prepare.

### Ghi pin từ Manager qua tiến trình Root

Supervisor chỉ cấp cặp descriptor riêng ở pha prepare khi policy Root và
Manager cùng bật B8. Manager giữ khóa registry, container và thư mục đích.
Lệnh ghi pin dùng đúng PID/UID/GID của hai process. Request mang bốn
định danh vật lý để đối chiếu. Root lấy plan từ lease, kiểm thư mục đích
vắng trước prepare và tự đọc lại chuyển trạng thái registry, source hold,
device/inode, lock và toàn sector NOR. Các bước ghi index chạy dưới lease
chuẩn bị hiện có. Manager chỉ bắt đầu chép sau ACK và tự kiểm lại inode.

Nếu pin đã commit và Manager mất ACK, lệnh recover có thể tiếp tục từ đúng
thư mục rỗng chỉ chứa owner lock. Với thư mục đã có dữ liệu, recover đi qua
bộ kiểm exact bytes hiện hành. Thay thư mục, thiếu pin đã commit hoặc
lease hết hạn đều giữ job để phục hồi. Deadline effect 1 giây, điều kiện
ghi NOR và các format registry/IPC công khai giữ nguyên.

Native Ubuntu VMware đạt **36/36** reader/Root, gồm sáu ca riêng cho đường
prepare qua hai process, và **19/19** Manager. Ca mất ACK sau commit mở lại
cùng inode thành công. Ca thư mục thay thế hoặc thiếu pin bền vững đều bị
chặn. Bộ ký LAB dùng note riêng trong Manager và Root rolling, với kiểm
note bắt buộc trước khi đóng gói cặp ảnh bật B8.

### Khởi động cặp reader đã ký

Ubuntu VMware đã cross-build riêng Manager, Root trial, installer và health
owner ARM64 từ cùng snapshot. Đối chiếu ELF sau strip và ký A0, B0, B1,
A2 cho cohort LAB `b8-signed-3`. Trong thư mục đóng gói riêng, manifest
RAUC và bốn file đầu vào NOR guard dùng đúng byte LF đã khóa SHA-256.
Hai lần đóng gói đầu dừng khi so hash CRLF. SHA runtime và vùng NOR
protected của các bộ đã kiểm vẫn do các cổng hiện có xác minh.

Startup QEMU A/B đã đạt **B → A → cold A**. Ở mỗi boot, Manager thực chạy
UID 21001 và Root reader được đo theo metadata của slot đã ký. Hai raw
slot giữ nguyên, index B8 ở trạng thái trống của factory. Đã xác minh
archive và 14 input biên dịch so với Windows. Dọn 1.396.293.632 byte đầu
ra tạm của hai lần ký dở. [Native và startup ký](../../build/evidence/review-b8-prepare-20261212/native-and-signed-bootstrap.tar.gz).

### B1 có pin thật của Manager sau khi hạ quyền

Trên cùng cohort, B1 đã qua reserve, hold, prepare, install và activate.
Root quan sát registry revision 4 ở cuối prepare. Sau khi QEMU dừng, đọc
ảnh ext4 bằng debugfs chỉ đọc xác nhận bốn inode của container, khóa
container, thư mục đích và khóa đích khớp index Root. Bốn đối tượng thuộc
UID/GID 21001. Hai raw slot khớp A0 và B1 ký tương ứng. Lượt rollback dùng
bản sao của B1 đã dừng, tự trừ lượt trial qua U-Boot và quan sát hai reader
trong mỗi boot.

### Rollback reader đã ký B1 → A0

Fork mới từ B1 đã dừng đạt **B → A** khi U-Boot tự dùng hết lượt của B.
Manager và Root reader ở cả hai boot khớp hash của ảnh đã ký. Index B8,
registry và bốn inode của Manager khớp khi đọc lại offline. Hai raw slot,
ảnh cha và phần NOR ngoài vùng environment giữ nguyên. Environment qua
kiểm CRC và chỉ hai boot counter đổi theo từng lượt. Deadline effect 1
giây và các guard NOR giữ nguyên.

Lượt chẩn đoán đầu có thêm một boot A khi chưa xác nhận sức khỏe của A.
A và B cùng về 0, RAUC dừng với `no bootable primary`. Lượt nghiệm thu
chỉ đọc dừng ở A đầu tiên, dùng fork mới của cùng ảnh B1 đã dừng. CP3 còn
cần cold reopen sau xác nhận và kiểm dấu hủy qua rollback, gồm chặn replay
và kiểm quota với cặp reader đã ký.

[Bằng chứng B1 và rollback](../../build/evidence/review-b8-prepare-20261212/signed-B1-reader-rollback.tar.gz)
có SHA-256 `a96eec069617f8e33ffad3e396dca09361d03f9df0b191e49de89529157d2b1d`
và ba hash harness khớp Windows. Đã dọn hai fork QEMU dừng và các bản
chép archive tạm sau khi lưu bằng chứng. Tổng dọn checkpoint
3.703.803.904 byte, giữ ảnh cha B1 đã dừng và cache incremental.

### Xác nhận B1 và cold reopen ngày 13/12/2026

QEMU ARM64 trên Ubuntu VMware xác nhận B1 từ bản sao của snapshot sau
activate. Main nhận receipt, Root đọc lại NOR và quan sát nhả nguồn.
Cold reopen chạy trên một bản sao mới, với boot ID và operation khác.
Đã kiểm lại branch đang chọn, hai ảnh ký A0/B1, trạng thái nhả nguồn
và việc từ chối `rauc status mark-*` ở đường chỉ đọc. Hai raw slot giữ
nguyên SHA-256. U-Boot dùng bộ đếm sẵn có. Cửa sổ effect Root vẫn là
1 giây.

[Archive xác nhận và cold reopen](../../build/evidence/review-b8-cp3-20261213/confirmed-cold-b1.tar.gz)
có SHA-256 `8472832bdfe0fd26b32d759d55d825e24ddcd480718df10d95e9bea45297d4a0`.
Archive gồm báo cáo, trích serial và checksum ảnh. Các fingerprint định
danh và credential được bỏ khỏi bản trích. Snapshot B1 sau xác nhận được
giữ để tiếp tục ca hủy A2 đã ký.

Runner có ca `--b8-cancel-probe` riêng cho A2 từ snapshot B1 đã xác nhận.
Chạy `--stage-successor-inputs` để ghim bundle A2 và policy staging của
cùng cohort. Ca hủy nhận thư mục owner truyền gói LAB qua
`--b8-transfer-package`, gồm hai executable/launcher đã chọn, thư viện và
manifest SHA-256. Transfer owner nhận bundle qua socket cục bộ. Supervisor
dừng sau prepare, lưu receipt `cancelled` rồi nhả tệp staging qua chính
owner. Root đọc bằng chứng từ hai slot đã ký trước khi đóng scope. Runner
kiểm hai reservation, branch chuẩn bị và entry tương ứng đã được thu hồi,
sau đó gửi lại cùng job để kiểm cổng reserve. Checker so toàn sector NOR
trong guest với ảnh khi QEMU đã dừng, so raw slot với manifest đã ký và
chỉ cho phép U-Boot thay bộ đếm tương ứng với lần boot.

Lượt A2 đầu dừng ở transfer vì thiếu thư mục lịch sử do fixture tạo.
Sau khi thêm thư mục này, QEMU qua reserve, hold và prepare, ghi receipt
`cancelled`, rồi dừng tại `discard`. Kiểm lại ELF lấy từ OTA-T11 cho thấy
binary có `listen` và `require-ready` nhưng thiếu lệnh `discard`. Đọc ảnh
offline xác nhận vẫn còn artifact staging và index chưa có dấu hủy hoàn
tất. Nhả quota vẫn chờ lệnh đóng của Root. Đã cross-build đúng target
`sbk-edge-ota-transfer` ARM64 có `discard` bằng toolchain LAB. Hai ảnh slot
đã ký giữ nguyên. [Bằng chứng lượt dừng tại discard](../../build/evidence/review-b8-cp3-20261213/a2-cancel-receipt-20261213.tar.gz).

### Cổng còn mở tại Root close

Owner ARM64 mới đã qua stage, discard và stage lại cùng identity dưới
QEMU user-mode. Lượt full-system kế tiếp qua reserve, hold, prepare, lưu
receipt `cancelled` và discard gói. Root dừng trước transaction với
`B8 observation inputs changed`. Sau khi cho ext4 replay journal trên
một bản sao riêng, readback xác nhận registry revision 8 còn hai job và
source hold của A2 còn hiệu lực. Index có pin đích của prepare và chưa
ghi dấu hủy cho job A2. Hai raw slot khớp snapshot, NOR chỉ đổi boot
counter của B do U-Boot, từ 3 về 2. Gate replay và nhả quota vẫn mở.
[Serial, build và hậu kiểm](../../build/evidence/review-b8-cp3-20261213/a2-discard-root-recheck-20261213.tar.gz).
SHA-256 archive trên Windows `9b17e5d006ff585af2b796beff01ab1f6ac0c92e24c6c73254e451585d836216`.
`offline-storage-readback.json` ghi cách đọc ảnh raw trước replay journal.
`cancel-r3-offline-invariants.json` ghi trạng thái sau khi ext4 chỉ replay
journal trên bản sao. Ảnh gốc khớp SHA-256 trước và sau đọc. Đã dọn
5.653.762.048 byte cho toàn checkpoint, giữ ảnh B1 đã xác nhận và gói
transfer ARM64 có `discard` để tái dùng.

Phạm vi chẩn đoán đề xuất là khối recheck B8 trong
`tests/lab/rauc_config_retention.hpp` và ca regression liên quan. Giữ thứ
tự short-circuit của các guard. Khi dừng, ghi đúng nhóm kiểm tra đầu tiên
trả lỗi và thời gian còn lại của cửa sổ hiện tại. Dùng mã cố định cho
reservation, metadata/selection, journal, health root, signed pair,
boot, policy/plan, NOR và deadline. Giữ fail-closed, deadline effect 1
giây, schema và format lưu trữ. Native kiểm mã lỗi tương ứng tại cut và
xác nhận index, quota, NOR giữ nguyên khi guard từ chối. Sau native,
ký lại ảnh LAB chứa Root helper đã đổi rồi chạy mới ca hủy, replay và
reopen qua hai slot. Chẩn đoán trước khi chọn bản sửa hành vi.

### Chẩn đoán guard đầu tiên đã triển khai

Trial helper LAB ghi một dòng trên stderr khi recheck dừng. Dòng này gồm
tên guard cố định, mã lỗi sẵn có và trạng thái hai đồng hồ của cửa sổ đang
dùng. Runner A2 chỉ chuyển tiếp dòng B8 có tiền tố cố định. Thứ tự và
điều kiện từng guard, vòng đời các pin, deadline effect 1 giây và cổng
NOR giữ nguyên. Recheck đạt thì chẩn đoán kết thúc trước transaction.

Ubuntu VMware đạt 26/26 ca lineage và prepare, thêm 5/5 ca receipt,
fence và reader. Đã cross-build trial helper ARM64 và đối chiếu 113 file
nguồn chung trong depfile native/ARM. [Bằng chứng native và ARM](../../build/evidence/review-b8-cp3-20261213/native-and-arm-guard.tar.gz).

Cohort `b8-guard-1213` đã ký A0, B0, B1 và A2. Đọc trực tiếp bốn raw
image đều thấy trial helper SHA-256
`f1ba3298f5bab7a4a075f59bbe813c2ae077a08257f7dc7280fb00eb26d1095a`.
Startup QEMU đạt B → A → A với hai reader đã ký.
[Manifest và kiểm helper trong ảnh](../../build/evidence/review-b8-cp3-20261213/signed-guard-images.tar.gz).

B1 cài, activate, xác nhận và nhả nguồn đạt trên cohort mới. A2 qua kiểm
chữ ký `codesign`, reserve, hold, prepare và discard. Root ghi
`phase=b8_signed_pair code=5 elapsed_ms=4177 remaining_ms=25822 open=1 steady_open=1 stop=0`.
Mã 5 là `ReleaseFilesError::window_closed`. Cặp đã xác minh có cửa sổ đọc
500 ms theo `Guard::finish`. Đường B8 hiện giữ cặp được chụp từ đầu qua
bước đọc hash hai raw slot và đọc lại journal. Cửa sổ kiểm tra tổng còn
25.822 ms lúc từ chối. Deadline effect 1 giây giữ nguyên.

Đọc trạng thái trên bản sao sau replay journal thấy registry rev 8 còn
hai job, A2 vẫn giữ quota và source hold. Index có pin prepare của A2,
dấu hủy Root chưa được ghi. Hai raw slot khớp với snapshot B1 và toàn NOR
chỉ thay counter B từ 3 xuống 2. CP3 vẫn mở ở replay và nhả quota qua hai
slot. [Log QEMU và đối chiếu offline](../../build/evidence/review-b8-cp3-20261213/qemu-guard-checkpoint.tar.gz).
SHA-256 archive trên Windows `92df0db5cf427503b04ffd33e949852243701e4512b7e710a754267976f72ca9`.
Tổng dọn 1.664.106.496 byte sau khi lưu bằng chứng. Giữ ảnh B1 đã xác nhận
và cohort ký để duy trì preimage cho checkpoint kế tiếp.

### Phạm vi đề xuất cho cổng cặp ảnh B8

Đổi riêng đường B8 trong `tests/lab/rauc_config_retention.hpp` và test
liên quan. Ghim identity của cặp ban đầu, gồm boot device, slot, inode của
reference, digest manifest và archive đã xác thực. Thực hiện khối đọc raw
slot, journal và reservation hiện có trước khi chụp lại cặp đọc. Dùng
pattern đối chiếu cặp đã có trong retention. Trước dấu hủy và các cut đóng
reservation, đối chiếu cặp mới với đúng identity ban đầu trong cùng
operation. Giữ quyền ký, chính sách reader, hạn 500 ms, deadline effect 1
giây, deadline operation gốc, NOR và format lưu trữ. Dấu hủy và quyền ghi
vẫn phụ thuộc guard hiện hành và bằng chứng đúng scope.

Native cần kiểm cặp cũ hết thời hạn trong lúc operation còn hiệu lực,
cặp đọc mới với cùng input, và từ chối khi reference, archive, device,
reader, boot, NOR hoặc deadline đổi. Sau native, ký bộ LAB mới rồi kiểm
hủy A2, replay, quota và đọc lại dấu hủy theo từng slot trên QEMU.

### Chụp lại cặp ảnh sau I/O đã triển khai

B8 giữ identity của hai ảnh ban đầu gồm slot, device, inode và digest
reference, manifest, identity và inode archive. Sau khi đọc raw slot,
reservation và journal, Root chụp lại cặp từ các archive được bảo vệ trong
cùng operation. Cặp mới phải khớp identity ban đầu và device của boot đang
chạy. Root kiểm lại capability hai reader, NOR và thời hạn gốc trước khi
dùng bằng chứng. Callback tại các cut của transaction dùng cùng phép kiểm
sau khi đọc journal, với cửa sổ đọc 500 ms và deadline effect 1 giây giữ
nguyên.

Native trên Ubuntu VMware đạt 31 ca lineage, prepare và B8, thêm 7 ca
installed pair. Ca thay inode của reference trong khi giữ nguyên nội dung
đã tái hiện và bị chặn bởi pin ban đầu. Một ca bind mount được bỏ qua do
sandbox thiếu quyền mount. Đã cross-build trial helper ARM64.
[Archive native và ARM](../../build/evidence/review-b8-cp3-20261213/b8-pair-native-arm.tar.gz).

Cohort `b8-pair-1213` đã ký A0, B0, B1 và A2. RAUC xác minh bốn bundle
với CA LAB của cohort và mục đích `codesign`. Đọc lại bốn raw image cho
trial helper SHA-256 `848e2a710ab63bd308a587d6faca77d77d9404cc605b47a734e3f0129ab2bde3`.
Startup QEMU B → A → A đạt.
[Chữ ký, hash và kiểm tra ảnh](../../build/evidence/review-b8-cp3-20261213/b8-pair-signed-images.tar.gz).

### Kết quả A2 và rollback với cặp ảnh được đo lại

QEMU trên Ubuntu VMware đã xác nhận B1 và nhả nguồn. Root chấp nhận đóng
A2 trước dispatch, ghi dấu hủy hoàn tất, thu hồi hai reservation Root và
nhả source hold của A2. Registry giảm từ hai job xuống một, ở revision 9.
Readback offline đối chiếu đúng digest dấu hủy, registry và xác nhận thư
mục reservation metadata, records và branch A2 đã vắng.

Trên B1, chạy lại cùng job và bundle A2 bị chặn tại bước reserve metadata.
Số lần dispatch effect của A2 bằng 0. Boot theo chuỗi B → B → A trên
fork riêng đọc được cùng byte dấu hủy hoàn tất và registry đã nhả quota
trên cả hai slot. Hai raw slot vẫn khớp SHA-256. NOR chỉ đổi lượt boot do
U-Boot trên các lượt khởi động. Deadline effect 1 giây giữ nguyên.
[Log QEMU và hậu kiểm](../../build/evidence/review-b8-cp3-20261213/b8-pair-qemu-checkpoint.tar.gz)
có SHA-256 `fe980ab68021cd83c6ea0aa2c73e36ef86c47417ca03d8dc581264ecb164fc6b`.

Checkpoint A2 đã đạt. B8 còn mở theo tiêu chí CP3b/CP3c. Cần ca với
fallback reader cũ đã ký, ca quota chạm trần bốn job và job thứ năm đi
qua reserve/prepare sau thu hồi. Ca replay trực tiếp ở đây chạy từ B1.
Ca replay trực tiếp trên slot còn lại, thử crash ở cut đóng và chạy lại
chuỗi signed job thứ năm vẫn thuộc CP3c.

### Ca QEMU bổ sung đã duyệt ngày 13/12/2026

Dùng cohort bảy release đã ký để tạo B1, A2 và B3 qua luồng OTA thật.
Runner LAB sẽ kiểm quota với ba job đã giữ và một job ở prepare, rồi thử
nhận một identity mới trước và sau khi đóng đúng job đã hủy. Ca replay
trên A dùng B3 trên fork của A2 đã xác nhận để yêu cầu reserve đến được
guard replay với đúng slot nguồn và đích. Kết quả phân biệt identity đó
với dấu hủy A2 đã đọc lại trên cả hai slot.

Ca reader cũ dùng một cohort riêng với ảnh fallback A0 được ký sau khi
gỡ khai báo capability B8 khỏi bản ELF staging. Giữ các note reader còn
lại và đo hash ELF trước/sau. Quan sát Root phải thấy thiếu capability
fallback, giữ nguyên registry, index, reservations và NOR khi từ chối.
Ca crash dừng tiến trình Root sau dấu hủy bền vững và trong lúc đóng
reservation, rồi khởi động lại bản sao cùng scope để đọc lại và tiếp tục.
Các mode chỉ dùng trong fixture QEMU. Wire, schema, deadline effect 1
giây và guard NOR giữ nguyên.

Ca replay B3 trên A2 đã đạt, với đúng identity đã hủy bị từ chối tại
reserve metadata. Lần crash A2 trên B1 đã tạo đúng trạng thái dấu hủy
chưa hoàn tất sau khi metadata reservation biến mất. Lần cold reopen đầu
dừng ở startup Manager. Ca recovery LAB giờ gọi Root close với scope
persisted từ bản crash trước khi khởi động Manager theo đường thường.
Host phải thấy cả digest trạng thái gián đoạn và digest hoàn tất dưới
cùng job/operation, bên cạnh kiểm tra NOR và raw slot. Giữ bằng chứng lần
đầu riêng với lần chạy lại.

### Đã kiểm boot thử A4 và tự quay về B3 ngày 13/12/2026

Runner chẩn đoán trên VMware đã cài và kích hoạt A4 có chữ ký từ B3
với identity mới sau khi thu hồi job thứ tư. Root chặn replay job đã
hủy tại reserve trên B3. Phép thử xác nhận nhả quota 4 xuống 3. Ca chặn
job mới tại guard quota của Manager và đường đóng với cặp reader cũ
đã ký vẫn thuộc CP3b.
[Báo cáo kích hoạt đã đối chiếu](../../build/evidence/review-b8-cp3-20261213/b8-a4-activation-report-verified.json).

Ca boot riêng dùng bản sao đã đối chiếu byte từ snapshot sau activate.
A4 boot thử đến startup, dùng lượt A cuối. B3 do U-Boot tự chọn ở lượt
kế tiếp và cũng hoàn tất startup. Hai lượt đọc cùng SHA-256 của index
B8. Ở lượt cold B3 tiếp theo, U-Boot còn boot được kernel B, nhưng RAUC
trả `no bootable primary` khi cả A/B về 0 trước khi Manager khởi động.
Đọc offline xác nhận đúng dấu hủy còn nguyên, hai ảnh slot khớp ảnh đã
ký và các biến NOR chỉ đổi số lượt boot.
[Báo cáo boot và rollback](../../build/evidence/review-b8-cp3-20261213/b8-a4-b3-rollback-smoke-verified.json).

CP3c vẫn cần xác nhận lại B3 bằng đường health được phép sau fallback
để kiểm cold boot, chạy replay tại từng mốc và đối chiếu IEC104,
identity và credential. Ca quan sát chỉ boot ở trên không gửi lại job
tại các mốc đó.

### Xác nhận sức khỏe B3 khi source hold còn hiệu lực

Fixture `successor-fallback-health` kiểm Manager đang đọc đúng branch
nguồn và đối chiếu marker kích hoạt của A4 trước khi gọi luồng health
hiện có. Phạm vi fixture gồm plan, job, bản ghi reserve và health-window
root theo đúng job. Các mode B1/A0 và successor target dùng hợp đồng cũ.
Fixture replay gửi lại đúng job đã hủy từ bundle đã ký. Báo cáo ghi
guard đầu tiên trả lỗi và đối chiếu index, registry, context, selection,
hai vùng reservation và toàn sector NOR trước/sau lệnh.

Trên QEMU ARM64, B3 fallback nhận đúng branch đã giữ và Runtime cùng
Connector lên healthy. Manager `/state/cow-services/services-status.json`
báo `owner_available=false`. Registry vẫn có source hold của A4 và
chưa có release receipt. Supervisor hết hạn chờ ở `wait_for_cow_services`
trước khi chạy Root health owner. Đọc lại trạng thái trên bản sao sau
ext4 journal replay và đối chiếu SHA-256 hai ảnh slot đều đạt.
[Bằng chứng source hold và health](../../build/evidence/review-b8-cp3-20261213/b8-b3-fallback-health-source-hold-verified.json).

Khi source hold đang hiệu lực, ConfigOwner phản ánh readiness là
maintenance. Phép kiểm health tổng quát yêu cầu `owner_available`,
còn release source qua fallback yêu cầu xác nhận health của boot đang
chạy. Do đó cần đặc tả hành vi health cho slot nguồn đã được chứng minh
qua fallback, trong khi vẫn giữ source hold cho tới khi có receipt.
Phạm vi đặc tả đó cần đối chiếu ConfigOwner, supervisor và Root health
owner. Cần kiểm cả ca thiếu hoặc sai boot/job/branch, lệch revision,
reset đang diễn ra, Runtime/Connector suy giảm và deadline hết hạn.
Sau native, ký lại bộ LAB liên quan và kiểm A4 → B3 → cold B3. Chưa thay
quy tắc health chung, schema, dữ liệu hay quyền ghi trong đợt fixture này.

Replay cùng job và bundle bị từ chối trước reserve trên hai lượt boot
có reader thật. A4 từ chối vì slot nguồn đã hết lượt boot. B3 từ chối
vì ảnh ứng viên trùng ảnh đang có trên slot đích. Dấu hủy B8 khớp qua
hai lượt. SHA-256 hai slot và NOR được bảo vệ giữ nguyên. Đọc offline
trên bản sao sau B3 đối chiếu context/selection, identity, credential,
tính toàn vẹn SQLite, bốn bản ghi IEC104 đã ghim và cursor 1. Kết quả
này ghi nhận các guard thực tế, chưa có replay trên B3 sau xác nhận.
[Bằng chứng replay và dữ liệu](../../build/evidence/review-b8-cp3-20261213/b8-a4-b3-replay-verified.json).

Hai điều kiện CP3b vẫn mở. Ở quota 4, lượt QEMU đã lưu dừng ở đọc
retained history vì reservation chưa cài mang lỗi `mapped installed intent
absent`, trước preflight Manager. Cohort fallback reader cũ đã ký dừng
ở pha reserve với `candidate reader infrastructure failed`, trước close.
Để đo quota riêng cần ca đọc trạng thái Manager khi bốn job thật đang
chiếm chỗ, tách kết quả capacity khỏi source hold và lỗi journal. Để
đo close riêng cần cặp đã ký cùng lineage cho phép đúng job đi đến
pre-dispatch với reader cũ trên slot dự phòng.

Đối chiếu thêm serial bản lưu `b8-final-legacy` cho thấy tiến trình
`reader-valid` dừng ở `candidate reply progress`, trước khi runner
nhận verdict reader. Đợt này tái dùng phép kiểm đã lưu cho thấy ảnh cũ
bị từ chối trước ghi. Code reserve yêu cầu cả reader đang chạy và
reader ứng viên có capability B8. Ca đóng trực tiếp với fallback cũ
cần preimage đã chuẩn bị hợp lệ từ lineage có hỗ trợ, thay vì dùng lỗi
infrastructure của reserve làm bằng chứng cho Root close. Với quota,
log xác nhận registry, NOR và hai kho reservation giữ nguyên khi
retained history từ chối. Ca đo capacity cần đi tới đúng preflight
Manager và phân biệt source hold với quota từ bốn job.

### Phạm vi bổ sung đề xuất cho health của slot fallback

- Xác định tín hiệu Manager có thể xác nhận đang đọc đúng branch nguồn
  được source hold bảo vệ, gồm boot, job, operation, branch và revision.
  Cập nhật phần health LAB trong `apps/manager/config_ipc_lab.cpp` và
  contract kỹ thuật liên quan. Giữ ý nghĩa của `owner_available` cho
  đường thông thường và giữ quyền ghi dưới source hold.
- Chỉ dùng bằng chứng đó trong đường fallback đã xác minh ở supervisor
  và Root health owner. Phạm vi đánh giá gồm
  `packaging/service/sbk-edge-supervisor.py`, `libs/update/src/service_health.cpp`
  và `tests/lab/rauc_health_owner_lab.cpp`. Root kiểm lại slot, installed
  reference và source hold đúng job trước effect. Release source vẫn
  dùng receipt health đã xác minh. Giữ cửa sổ effect một giây, schema
  cấu hình, định dạng lưu trữ và hợp đồng health thông thường.
- Kiểm native đúng scope và các ca âm trước khi ký bộ ảnh LAB mới.
  Trên QEMU kiểm xác nhận đúng một lần, source hold chỉ được nhả sau
  receipt, cold boot B3, replay và dữ liệu IEC104. Dùng lại bằng chứng
  trước đó cho các đầu vào còn khớp.

### Triển khai health cho B3 fallback khi source hold còn hiệu lực

Manager LAB công bố `held_source_plan` trong scope health khi view
authoritative đọc đúng phiên bản của branch nguồn đang được giữ, owner
đang chạy, storage đọc được và reset ở trạng thái idle hoặc completed.
`owner_available` vẫn phản ánh readiness cho các thao tác thông thường.
Source hold vẫn chặn ghi và apply trong lúc chờ kết quả fallback.

Supervisor dùng SHA-256 của plan được bảo vệ để chờ dịch vụ ở riêng ca
fallback. Nó yêu cầu Runtime và Connector healthy, cùng generation và
Manager đạt các kiểm tra còn lại. Supervisor chỉ khởi chạy health owner.
Root chỉ cấp scope bổ sung khi đo được boot fallback thật và ràng buộc
plan với bản ghi cài đã commit. Adapter health của Root và updater LAB
so khớp chính plan đó trên mẫu hiện tại. Các kiểm tra còn lại, TTL,
probation, Root effect deadline và receipt dùng quy trình hiện hành.

Đường thông thường tiếp tục yêu cầu `owner_available`. Trường health
bổ sung chỉ do Manager LAB phát hành khi có source hold đã xác minh.
Định dạng dữ liệu bền vững và schema cấu hình giữ nguyên. Trạng thái
build, test và nghiệm thu QEMU ghi riêng trong `SESSION.md`.
[Native, ARM64 và smoke boot ảnh ký](../../build/evidence/review-b8-cp3-20261213/b8-fallback-health-native-and-signed-startup.json).

B3 fallback đã ghi receipt và last-good trong cửa sổ 1.000 ms. Cold boot
từ bản sao của trạng thái đó giữ nguyên ảnh ký và dấu hủy, chặn replay
trước reserve, đọc lại bốn mẫu IEC104 và cursor 1. Ca này còn source
hold vì bước nhả gặp xung đột khi đọc trạng thái trước submit. Trial
helper đã được sửa để đi tiếp qua writer lease khi quan sát hold nguồn
đúng scope và chưa có release receipt.
[Bằng chứng B3 fallback và cold boot](../../build/evidence/review-b8-cp3-20261213/b8-fallback-health-b3-cold-verified.json).

Để kiểm riêng guard quota, installer LAB đọc registry Manager đã pin trước
journal khi policy B8 chỉ định `manager_startup`. Fixture quota dùng ba
job đã cài và một job mới dừng ở prepare, rồi gửi job có identity riêng.
Ca reader cũ dùng một cohort ký riêng. A0 thiếu B8 note, được dùng cho
lần upgrade chuẩn lên B1 trước khi tạo reservation B8 trên B1. A2 đã ký
chuẩn bị trên B1 trong khi A0 cũ thực sự còn trên slot fallback. Ca này
đo khả năng từ chối tại Root close sau bước prepare thật.

Runner LAB có thêm `--b8-case postclose-install` trên snapshot B3 đã xác
nhận, với gói transfer và A4 đã stage như ca quota. Mode này đóng đúng job
cũ, thử replay, rồi cài và kích hoạt A4 bằng identity mới với luồng staged
job. Báo cáo lưu riêng kết quả close, replay và cài đặt. Hai ca `quota`
và `postclose-install` dùng watchdog host 1.500 giây vì cùng boot phải
chạy hai lượt reserve/prepare. Cửa sổ effect trong guest giữ nguyên
1.000 ms.

Ca signed reader cũ đạt trên QEMU ARM64. B1 đã cài, xác nhận và nhả hold
từ A0, sau đó chuẩn bị được A2. Root đo A0 trên slot dự phòng, xác nhận
reader cũ là điều kiện từ chối close và giữ nguyên B8 index, registry,
hai kho reservation, context/selection và hai raw slot. NOR chỉ đổi lượt
boot do U-Boot. Job A2 có 0 effect dispatches.
[Bằng chứng Root close](../../build/evidence/review-b8-cp3-20261213/b8-old-signed-reader-close-verified.json).

Ca quota Manager cũng đạt với B1, A2 và B3 đã cài, cùng job A4 dừng ở
prepare. Installer chặn job thứ năm tại quota Manager trước reservation.
Root đóng đúng một job, registry giảm từ 4 xuống 3. Job đã hủy bị từ chối
khi replay, còn identity mới đi qua reserve/hold/prepare. Toàn ca giữ hai
raw slot, NOR được bảo vệ và số effect dispatch bằng 0.
[Bằng chứng quota Manager](../../build/evidence/review-b8-cp3-20261213/b8-manager-quota-verified.json).

### Chốt B8 CP3 trên Ubuntu VMware ngày 14/12/2026

CP3b đạt hai điều kiện còn lại với các cohort ký riêng. Cặp B1/A0 thiếu
reader B8 từ chối close trước mutation. Cặp đủ B8 chặn job thứ năm tại quota
Manager, nhả đúng một chỗ và nhận identity mới qua reserve/prepare. Kết quả
quota Root và archive dùng bằng chứng có scope riêng của RL09.
[Cặp có reader cũ](../../build/evidence/review-b8-cp3-20261213/b8-old-signed-reader-close-verified.json) ·
[Quota Manager](../../build/evidence/review-b8-cp3-20261213/b8-manager-quota-verified.json) ·
[Quota Root và archive](rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware).

CP3c đạt ca crash/reopen và chuỗi signed A4 trial → B3 fallback → B3 cold.
A4 cài và kích hoạt bằng identity mới. B8 giữ dấu hủy của job cũ. Replay bị
từ chối trước reserve ở cả ba lượt. Lượt A4 dừng ở guard lượt boot nguồn,
hai lượt B3 dừng ở guard ảnh ứng viên trùng ảnh đã cài. U-Boot tự lấy hết
lượt A4 và quay về B3. Root dispatch đúng một effect trong cửa sổ 1.000 ms,
ghi receipt và last-good. Writer nhả source hold tại registry revision 21
sau receipt. Cold B3 giữ nguyên release receipt, hai raw slot, vùng NOR
được bảo vệ, B8 index, context/selection, identity và credential. Đọc
offline giữ bốn mẫu IEC104, cursor 1 và sequence 591.
[Crash/reopen](../../build/evidence/review-b8-cp3-20261213/b8-crash-recovery-report-verified.json) ·
[A4 signed install](../../build/evidence/review-b8-cp3-20261213/b8-release-quota-a4-activation.json) ·
[Ba lượt boot](../../build/evidence/review-b8-cp3-20261213/b8-signed-fallback-cold-verified.json) ·
[Hậu kiểm cold B3](../../build/evidence/review-b8-cp3-20261213/b8-offline-post-fallback-cold-verified.json).

Trạng thái B8 đã chốt trong phạm vi LAB Ubuntu VMware. Index LAB giữ giới
hạn 32 dấu hủy. Chính sách phát hành và xác minh production, board thật và
HIL có phạm vi nghiệm thu riêng. Kết quả native và các giới hạn đã quan sát
được lưu trong các checkpoint phía trên.
