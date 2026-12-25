# OP02 CP0: Manager và projection journal

Admin duyệt phạm vi fixture theo ủy quyền của người dùng. CP1 fixture đã đạt
5/5 ca trên Ubuntu VMware. Source và test riêng ở
[`apps/manager/observability/`](../../apps/manager/observability/README.md). Nối hook
từ Manager và cấu hình service ở
checkpoint sau khi đã phân quyền lại các file dùng chung.

## Nguồn event đầu tiên

`ConfigOwner` chỉ gọi `mark_confirmed` khi cả required receipt và grant hợp lệ.
Sau khi binding được thay và sync thành công, `OwnerResult` trả action `confirm`,
outcome `saved`, store outcome `saved`, store state `ready` và version của lần
confirm. Nếu binding đã confirmed cho cùng version, store trả `no_change`.
Từ kết quả đã hoàn tất này, projection tạo `config_applied` với source `manager`.
Event ghi nhận lần đã xác nhận trong quá khứ. `save`, `start_apply`, receipt lẻ,
chưa hoàn tất, `no_change` hoặc `indeterminate` không tạo event `config_applied`.
Xem [contract Config owner](../architecture/config-owner-contract.md#63-saved-applied-confirmed)
và [contract file config](../architecture/file-config-contract.md#9-saved-applied-và-confirmed).

Giữ nguyên revision `uint64_t` từ kết quả confirm. `ConfigVersion::generation_id`
là ID 128 bit, khác trường generation dạng `uint64_t` của journal v1. Để trường
generation trống ở projection này. Không cắt, băm hay đổi sang số thứ tự.
Caller đưa UTC millisecond đã quan sát, có thể thiếu. Không tự điền epoch khi
thiếu giờ. Không mang Store ID, actor, session, apply ID, tài liệu config hay secret.
Config journal POSIX và binding vẫn là nguồn commit/confirm. SQLite là projection
chẩn đoán và chấp nhận thiếu event khi gặp lỗi hoặc quá tải.

## Owner, ghi và dừng

- Owner dự kiến là worker observability riêng thuộc Manager. Chỉ worker này mở
  DB và thực hiện SQLite I/O. Hook kết quả confirm sao chép DTO nhỏ qua mailbox
  hữu hạn sau khi có kết quả thật, ngoài state lock và không chặn ConfigOwner.
  Thử CP1 gọi trực tiếp từ harness tuần tự. Mailbox đa luồng và hook chưa thêm.
- CP1 có đúng một slot ghi. Khi bận hoặc đầy, giữ nguyên event đang chờ và ghi
  nhận mất event mới nếu slot đã đầy. Retry theo lịch có backoff của worker khi
  đã biết chưa commit. Với lỗi I/O/corrupt hoặc `commit_unknown`, dừng ghi, giữ
  pending cùng trạng thái để đối soát. Không tự ghi lại event có commit chưa rõ.
  Khi đối soát không đủ bằng chứng, báo hụt projection. Không dùng kết quả SQLite
  để điều chỉnh hoặc kết luận lại ConfigOwner.
- Với AlarmFilter ở bước tích hợp, chỉ drain sau khi còn slot. Chuyển transition
  vào slot trước khi thử ghi. Giữ transition khi bận/đầy, không drain tiếp trong
  lúc pending, và dùng version/UTC từ quan sát có liên quan thay vì view mới nhất
  tại lúc flush. Sau kết quả bất định, thực hiện cùng quy tắc đối soát.
- Stop ngừng nhận event mới, cho lần flush còn lại trong budget của owner và
  đóng DB từ worker. Khi hết budget hoặc đang fenced, báo số event chờ/bị mất.
  Deadline của loop không bảo đảm giới hạn syscall SQLite. Shutdown của ConfigOwner
  không đợi journal sau budget ứng dụng. CP1 chỉ kiểm stop admission và một lần
  flush, chưa có worker hoặc deadline I/O thực.

## Kho và giới hạn

DB, WAL và SHM đặt trong thư mục dữ liệu riêng `0700` do service owner kiểm soát.
Provision theo đường dẫn cố định từ composition. Không nằm trong thư mục config,
OTA hoặc dùng chung quota với kho khác. Dùng page cap của EventJournal và quota
host/target cho cả thư mục, gồm WAL/SHM. Trước khi tích hợp service cần chứng minh
hard quota trên filesystem đã chọn, khoảng trống dành riêng cho config, chính sách
factory reset và behavior khi reopen sau khi bị quota chặn. Fixture dùng thư mục
test riêng và page cap lab. Tình trạng hard quota production vẫn chưa nghiệm thu.

## Phép thử CP1 và gate tích hợp

Fixture build độc lập bằng CMake và bản SQLite đã pin giống CP1 journal. Kiểm
mapping từ `OwnerResult`, một slot dưới tải, phân biệt busy/full/commit_unknown,
stop admission và ghi/reopen bằng SQLite. Kiểm thử giả lập lỗi cung cấp outcome
có kiểu, không đụng DB thật của dịch vụ. Soi evidence rồi dọn toàn bộ staging.

Khi nối ứng dụng, cần serialize:

- `apps/manager/CMakeLists.txt` để nối target và quyết định cách link SQLite dùng
  chung, tránh hai bản amalgamation trong một process.
- `apps/manager/include/sbk_edge/manager/config_owner.hpp` ở `OwnerOptions` để
  inject kênh tùy chọn. Trong `ConfigOwner::Impl::run` ở `config_owner.cpp`, chỉ
  capture sau khi có `result.store_state` và trước `complete(*job, std::move(result))`.
  Kênh nhận DTO confirm qua mailbox. `apps/manager/config_ipc_lab.cpp` hoặc entry
  point được chọn sở hữu worker/thư mục và phối hợp stop.
- `tests/CMakeLists.txt` tại target `sbk-edge-manager-config-lab` để nối fixture
  chạy process vào suite. Ca tích hợp phải nhận
  receipt thật, xác nhận applied không sinh từ enqueue, và chứng minh full/error
  của journal không chặn hoặc thay kết quả ConfigOwner.

## CP1 tiếp theo: mailbox độc lập của Manager

Theo phạm vi tích hợp Manager đã được admin duyệt, bổ sung mailbox một slot có
đồng bộ luồng trong `apps/manager/observability/` (public header, source,
fixture, CMake và README cùng thư mục). Producer chỉ chép
`ConfirmedObservation` đã capture; `try_offer` trả ngay nếu đầy hoặc đã đóng.
Worker lấy observation ra ngoài lock trước khi gọi projection/SQLite. `close`
ngừng nhận mới nhưng cho lấy phần đã xếp; `wait_until` dùng monotonic deadline
để worker có thể đánh thức khi đóng. Không thêm thread, hook hay DB lifecycle vào
Manager tại checkpoint này. Không đổi schema/API persistent, không migration.

Kiểm native Ubuntu bằng target fixture riêng: nhiều producer tranh một slot,
không vượt capacity, không mất observation đã nhận, đánh thức khi close, timeout
và từ chối offer sau close. Dùng lại ca projection cũ để chứng minh cùng build.
Giữ log/hash nghiệm thu, dọn staging của OP02 sau kiểm. Gate còn lại là hook,
service worker và quota DB/WAL/SHM khi file Manager chung được điều phối.

Checkpoint mailbox đã kiểm Debug native Ubuntu VMware x86_64 với GCC 11.4:
6/6 ca `op02-manager-*` đạt. Log và SHA nguồn ở
`build/evidence/op02-manager-mailbox-20261207-r1/`. Đây vẫn là fixture, chưa có
hook completion hay worker sở hữu DB trong process Manager. CMake fixture phải
tìm `Threads::Threads` ở scope riêng; đã cập nhật sau lỗi configure đầu tiên.

## CP1 tiếp theo: worker service opt-in độc lập

Admin duyệt tiếp trong thư mục `apps/manager/observability/`, giữ nguyên file
Manager dùng chung cho đến khi các owner giao vùng sửa. Thêm service có một thread
sở hữu SQLite và projection, nhận `ConfirmedObservation` qua mailbox có sẵn.
Composition truyền thư mục tuyệt đối đã provision riêng `0700`; service kiểm
owner/mode, path canonical và DB thường `0600`, chọn create/reopen, không tự
provision hay xóa DB. `start` trả ngay sau khi tạo thread; trạng thái open
được quan sát riêng. `stop` ngừng admission, drain trong deadline monotonic rồi
join; syscall SQLite đang chạy có thể vượt deadline và phải ghi rõ giới hạn này.
Busy/full retry có backoff cố định, commit bất định và I/O fence, không replay.
Không có thay đổi schema/migration hoặc dây nối OwnerOptions trong checkpoint.

Kiểm native Ubuntu bằng harness thực với temp private dir: create, append,
stop/reopen, từ chối dir/DB không riêng, stop khi chưa khởi động, và lỗi mở DB.
Không chạy test toàn repo. Lưu log/hash, dọn staging riêng. Hard quota tổng
DB/WAL/SHM, process integration và lifecycle alarm vẫn là gate riêng.

## CP2: hook và worker trong Manager lab

Admin đã duyệt hunk `OwnerOptions`, completion, `Harness::make_owner`, entry
point và target CMake/test dùng chung sau khi các owner RL09/PL10 xác nhận không
sửa cùng vùng. Đã nối `OwnerCompletionObserver` opt-in, worker một writer và
mode `serve-observability` của process lab. Mặc định build flag `OFF`, không
đổi schema config, IPC wire hoặc migration. Fixture v1 dùng receipt thật của
site/network, confirm qua Owner; chỉ confirm persisted phát
`config_applied`. Journal mở lỗi không thay kết quả confirm. Process test cũng
kiểm restart/reopen và confirm lặp không ghi trùng.

Ubuntu VMware x86_64 Debug: CMake 3.28.3 từ cmake.org kiểm SHA manifest, GCC
12.3 (VM mặc định GCC 11.4 vẫn giữ). Target Manager, OP02 và ConfigOwner build
đạt. CTest OP02 9/9, ConfigOwner 174 passed/3 skipped, process Manager mặc
định 1/1. GCC 11.4 không compile minimal `atomic<shared_ptr>` kể cả khi có
`<memory>` và `-std=c++20 -pthread`; xem evidence checkpoint. Điều kiện còn mở:
hard quota chung cho DB/WAL/SHM, policy reset, và kiểm target/QEMU hoặc board.
SQLite page cap và WAL size limit hiện chỉ là soft bound, chưa chứng minh hard
quota production.

## CP0 tiếp theo: quota tổng và reset ownership

`PRAGMA max_page_count` chỉ chặn DB chính; `journal_size_limit` là mục tiêu thu
gọn WAL sau checkpoint. Không dùng phép quét kích thước trước append làm quota:
SQLite có thể tăng WAL/SHM trong transaction sau phép quét. Chưa có custom VFS
đặt giới hạn tổng trong source hiện tại.

Đợt host đề xuất dùng **một filesystem ext4 trong backing file thử riêng**
`/var/tmp/sbk-op02-quota.XXXXXXXX/journal.img`, mount loop tại
`/var/tmp/sbk-op02-quota.XXXXXXXX/mount` bằng quyền quản trị chỉ trong VM lab.
Đây là kho thử, không phải phân vùng/thiết bị của host. Đặt thư mục journal
`0700` bên trong mount, config fixture ở ngoài mount. Toàn filesystem có kích
thước hữu hạn nên DB, WAL và SHM cùng chịu một trần thật. Sau process kết thúc,
kiểm không còn handle, unmount đúng mountpoint đã tạo, xác minh hết mount rồi
xóa đúng backing file và scratch. Giữ log, `df`/`stat`/mount info và checksum
evidence trước cleanup. Nếu VM không cho loop mount thì ghi gate môi trường;
không sửa mount table hoặc filesystem của VM để ép chạy.

Chọn ext4 backing file thay cho tmpfs vì cần mở lại DB trên kho persistent
trong cùng phép thử. Tmpfs có `size=` cứng nhưng mất nội dung khi unmount, chỉ
thích hợp dựng lỗi ENOSPC ngắn hạn; nó không kiểm reopen sau remount. Bài lab
vẫn không chứng minh chính sách phân vùng/quota và mất điện của sản phẩm.

Phạm vi source sau khi admin duyệt: thêm ca process có tên riêng dưới
`apps/manager/observability/tests/` để chạy chế độ `serve-observability` với
config root fixture nằm ngoài mount, tạo event confirmed, gây đầy quota bằng
fixture file **trong kho thử**, kiểm status ghi lỗi/pending mà ConfigOwner vẫn
confirm theo config journal, đóng process, bỏ fixture gây đầy rồi mở lại cùng
DB. Khi outcome `commit_unknown`, đọc sequence trước/sau để đối soát; không
replay mù. Không tự cho test này vào CTest mặc định vì cần mount privilege.
Không đổi schema v1, API journal, Manager completion hook hoặc cấu hình mặc
định. Tài liệu kỹ thuật ở README cùng thư mục và checkpoint trong `SESSION.md`.
Kiểm source/fixture bằng build hiện có và test process trực tiếp; dùng lại các
test component không đổi. Điều kiện đạt host: mount cô lập đúng path, quota
thật gây lỗi có kiểu, config vẫn commit/confirm, DB mở lại được và không tăng
vượt dung lượng filesystem; cleanup hoàn tất. Gate target vẫn là layout dữ liệu
riêng, quota/headroom dành cho config/OTA và thử recovery trên filesystem thật.

Factory reset hiện dùng `ConfigOwner::factory_reset` với catalog participant
và namespace `site_reset`. Event/audit của site thuộc diện purge theo
`factory-reset-contract.md`. OP02 không được tự xóa journal khi nhận reset
completion: intent và catalog phải fence trước purge, một owner quiesce/stop
worker, purge đúng journal namespace, verify không còn dữ liệu epoch cũ rồi mới
cho coordinator hoàn tất. Worker không được restart/replay event epoch cũ sau
`finish_attempt(pending)`. Cần thiết kế participant/epoch và recovery contract
riêng cùng owner của composition trước khi nối source; lab quota không thay thế
gate reset này. Factory identity/audit bắt buộc giữ nếu catalog phân loại khác
phải có namespace khác; không suy từ filename.

AlarmFilter mới là baseline có debounce/rate limit trong `libs/observability`;
chưa có nguồn observation runtime được xác nhận, snapshot quality/clock binding,
owner transition tới worker, hay raise/clear từ một service thật. Ack,
escalation, suppression và policy ngưỡng thuộc MX05, không tính là OP02 đã đạt.
Mốc OP02 tiếp theo sau quota host là chốt một source typed có quality và
revision/generation, rồi nối alarm transition vào cùng writer với backpressure
và đối soát, giữ đúng owner Runtime/Manager. Việc đó phải serialize các vùng
source đang thuộc RL09/PL10.

### Kết quả CP0 quota trên Ubuntu VMware

Fixture ext4 backing file 16 MiB chạy trong private mount namespace, dùng
loop mapping đúng image thử. Ba file SQLite DB/WAL/SHM hiện diện trên cùng
filesystem; config fixture ở device khác. Filler làm hết block có thể ghi;
ConfigOwner vẫn confirm `saved`, journal trả `commit_unknown` (enum 7),
`pending=true`, `written=0`. Sau stop, bỏ filler, `integrity_check=ok`, có 0
event đã commit, Manager mở lại journal `running`. Không replay mù, không suy
event được ghi chỉ từ confirm. Log/hash ở
`build/evidence/op02-manager-quota-20261207-r1/`. Test host không chốt quota
production, reset participant, alarm source hoặc QEMU/board gate.

## CP1 nguồn cảnh báo Manager (duyệt 08/12/2026)

Nguồn đầu tiên có contract sẵn là `OwnerStatus` immutable của ConfigOwner.
Trong lab, chỉ map `ApplyPhase::failed` thành `config_apply/active` và
`ApplyPhase::applied` thành `config_apply/clear` khi view authoritative,
readiness `ready`, lifecycle `running`, worker chưa thoát và không ở reset
pending/maintenance. Các phase `unknown/pending/applying/unavailable`, thiếu
view, đổi epoch/binding hoặc lỗi owner thành `unavailable`, không tự clear.
Revision lấy từ đúng view đã sample; generation 128 bit để trống. Dùng mốc
monotonic cùng boot cho debounce. Fixture cấp UTC trusted tường minh; khi
không có UTC trusted thì không ghi event thời gian giả và báo hụt projection.
Chưa dùng system clock lab như chứng cứ giờ production.

Gom một checkpoint source/fixture thay vì dừng sau adapter: thêm typed adapter
ở `apps/manager/observability/include/sbk_edge/manager/config_apply_alarm_source.hpp`
và `.cpp`; dùng `AlarmFilter` trên worker một writer, mailbox hữu hạn cho
sample alarm. Mở rộng `AlarmObservation`/`AlarmTransition` trong
`libs/observability/include/sbk_edge/observability/alarm_filter.hpp`, source
và test cùng component để giữ revision/UTC của **observation xác nhận
transition** qua rate limit/busy. Worker chỉ `drain` khi slot event nội bộ
trống; trong cùng thread chép ngay transition vào slot và giữ tới commit.
Lỗi ghi/busy không drain tiếp, commit_unknown fence để đối soát. Giữ schema
DB v1, mã event và sequence. Nối nhịp sample từ `config_ipc_lab.cpp` ở mode
opt-in và test process tại
`apps/manager/observability/tests/`, cập nhật CMake target/test đúng hunk cần.
Không mở Runtime IPC/Web/PL10 hoặc thay Owner result/ConfigVersion contract.

Kiểm fixture với failed→lặp đủ debounce→raised, unavailable không clear,
applied có receipt thật→clear, đổi epoch bỏ candidate, burst/rate limit giữ
queue hữu hạn, journal full/commit_unknown giữ hoặc báo hụt transition và
ConfigOwner vẫn trả kết quả cũ. Kiểm Debug component +process, sau đó CP2
Release/ASan/TSan chọn đúng boundary và ARM/QEMU theo slot điều phối; dùng lại
quota host nếu inputs C++ của journal không đổi. Luồng nguồn cảnh báo đã nối
trong Manager lab opt-in; CP2 sanitizer/ARM/QEMU và nguồn giờ production còn mở.

Ubuntu VMware x86_64 Debug với GCC 12.3/CMake 3.28.3/SQLite 3.54.1:
component 17/17 (gồm context, source, mailbox, epoch đổi và lỗi ghi), process
OP02 1/1 CTest gồm ba ca Python, process Manager mặc định 1/1. Ca alarm process
dùng network peer gửi receipt `failed` thật để raise, đóng peer và chờ để
chứng minh `unavailable` không clear, rồi peer mới gửi `applied` thật để clear.
DB có đúng `alarm_raised`/`alarm_cleared` với source Manager, condition
`config_apply`, revision của view và generation trống. Thử commit_unknown của
alarm projection giữ pending và fence, không retry mù. Không có schema DB v1
hoặc migration config mới. Evidence/hash ở
`build/evidence/op02-manager-alarm-20261208-r1/`.

CP2 host variants trên Ubuntu VMware dùng cùng manifest 26/26 source:
Release standalone component 17/17; ASan/UBSan chọn boundary 6/6. TSan build
đạt nhưng runtime không chạy được: 0/3 CTest, trong đó hai ca báo
`unexpected memory mapping` và một ca segfault. Hai chương trình tối thiểu
GCC 12 TSan (PIE mặc định và `-no-pie`) cũng báo cùng lỗi mapping. Đây là gate
runtime/toolchain của host; chưa thể kết luận về race trong source. Log, hash
archive và binary ở
`build/evidence/op02-manager-alarm-host-variants-20261208-r1/`. Stage riêng đã
dọn sau khi giữ evidence. ARM64, QEMU, board và HIL còn mở.

Root Release của cùng 26 đầu vào đã cấu hình với SQLite đúng lock. GCC 12.3
nghiêm ngặt dừng ở `-Werror=restrict` tại `hardware_loader.cpp:140`. Build chẩn
đoán cục bộ dùng `-O3 -DNDEBUG -Wno-error=restrict` và ghi thêm warning ở
`root_job_records.cpp:79` và Abseil. Hai CTest `op02-manager-process` và
`manager-config-process` đều đạt trên binary đó. Lần chạy process đầu dùng
TMPDIR có quyền group-write và bị durable-file adapter từ chối. Chạy lại trên
cùng binary sau khi đặt đúng TMPDIR `0700`. Lưu cả log đầu và log đạt. Đây là
kết quả hành vi Release, gate strict GCC 12 vẫn chưa đạt. Evidence ở
`build/evidence/op02-manager-alarm-root-release-20261208-r1/`.

Reset site data là checkpoint riêng sau đó: thiết kế participant OP02 trong
`apps/manager/observability/` theo `ResetParticipant` hiện có, catalog namespace
`site_reset` và composition owner của Manager. `quiesce` phải chặn event mới,
stop/join worker, `purge` xóa chỉ DB/WAL/SHM đã xác minh trong private dir,
`verify` đối chiếu namespace/epoch; pending qua restart không được tự mở DB
cũ. Cần hunk trong `apps/manager/development_reset.*`/`config_ipc_lab.cpp`
và process test reset pending/recovery; chưa cấp quyền sửa các file đó.
Production còn cần layout/quota phân vùng thật và inventory owner đầy đủ, nên
fixture lab không được công bố reset sản phẩm đã đạt.

## UTC từ TimeOwner trong Manager lab

`TimeOwner::view()` đã cung cấp snapshot bất biến cùng miền monotonic với
Manager. Dùng `time::project_utc` tại thời điểm nhận receipt hoặc lấy mẫu
alarm để kiểm TTL, khoảng giá trị UTC và timestamp tương lai. Một snapshot
thiếu, sai hoặc hết hạn làm mất cơ hội ghi event mới. Với alarm, gửi sample
`unavailable` để hủy candidate đang debounce mà không tạo clear. Event đã có
UTC hợp lệ lúc thu thập giữ nguyên timestamp qua retry. Policy RTC và holdover
do TimeOwner quyết định. Không dùng time generation thay ConfigVersion.

Phạm vi source dự kiến: adapter đọc cùng TimeOwner trong
`apps/manager/observability/`, đưa UTC đã kiểm vào capture confirmation và
capture alarm. Tách `observe_at` nhận UTC tường minh để completion của
ConfigOwner chỉ đọc snapshot và đưa typed event vào mailbox, không I/O, chờ
worker hay lưu `OwnerResult` thô. `config_ipc_lab.cpp` nối cả hai nguồn vào
adapter cho mode thử có TimeOwner. Mode `serve-observability` hiện hữu vẫn có
clock VM tường minh để dùng lại fixture cũ. Giữ lựa chọn fixture tại
composition, không thêm fallback clock vào adapter hoặc thay `TimeOwner`,
`ConfigOwner`, IPC wire, schema SQLite. Hunk build chỉ cho adapter/fixture
OP02 trong `apps/manager/observability/CMakeLists.txt` và `tests/CMakeLists.txt`
nếu đăng ký process case mới.

Kiểm unit với snapshot hợp lệ, missing, tương lai, hết TTL và clock jump.
Kiểm process với `TimeOwner` worker thật và nguồn fixture: mất trust chặn row
confirmation mới dù ConfigOwner vẫn `saved`, alarm active không clear khi
UTC unavailable, đồng bộ lại ghi row mới với đúng UTC/revision. Kiểm riêng
hai mode cũ. UTC/NTP/RTC trên target cần bằng chứng riêng.

Admin đã duyệt hunk theo phạm vi trên trong ngày 08/12/2026. Mode lab
`serve-observability-time` nối TimeOwner thật với clock fixture. Ubuntu VMware,
GCC 12.3, CMake 3.28.3 và SQLite 3.54.1, dùng Release chẩn đoán như trên:
`op02-manager-utc`, `op02-manager-process` (4 ca Python) và
`manager-config-process` (2 ca Python) đạt 3/3 CTest. Test giữ alarm active và
config confirm `saved` qua lúc UTC invalid, sau đồng bộ chỉ ghi clear và
confirm mới. Kiểm chính xác thứ tự row, UTC trong mốc fixture, revision và
generation null. Lượt build incremental đầu vướng object cũ vì timestamp
archive. Làm mới mtime của đúng 9 file overlay, đối chiếu manifest 33/33 rồi
build lại các target trực tiếp. Bundle ở `build/evidence/op02-manager-utc-20261208-r1/`.

## Participant journal cho factory reset trong lab

Tách sau UTC vì checkpoint này thay startup/lifecycle và cần cổng điều phối
reset. Dự kiến thêm `journal_reset_participant.*` trong
`apps/manager/observability/` và sửa hẹp `development_reset.hpp`,
`config_ipc_lab.cpp`, cùng CMake/test OP02. Catalog development opt-in gán
`site.observability` cho đúng một participant, class `site_reset`. Catalog đang
chạy với pending reset phải giữ nguyên inventory đã ghi. Thiếu DB sạch không
được thay proof về catalog, epoch hay admission.

`ResetParticipant::step` yêu cầu nonblocking. `quiesce` đóng admission và đưa
lệnh hữu hạn cho lifecycle worker xử lý, rồi trả pending tới khi writer thật
sự đã đóng SQLite. Join và I/O ở worker; không gọi `stop()` đồng bộ trong
ConfigOwner. `purge` chỉ xử lý sau durable epoch fence qua pha do ConfigOwner
gọi. Dùng descriptor của private directory đã kiểm ownership/identity;
whitelist `events.db`, `events.db-wal`, `events.db-shm`, kiểm entry regular
không link và từ chối entry bất ngờ trước purge. Đồng bộ thư mục sau xóa;
`verify` và retry dùng kiểm tra idempotent từ cùng thư mục. Proof bind đầy đủ
operation, store, old/new epoch, Manager instance, attempt, session và
sequence như contract reset hiện có. Không xóa config, factory identity,
credential, reset receipt hoặc journal của component khác.

Hiện worker journal start trước ConfigOwner. Composition mới dựng handle và
participant trước để ConfigOwner recover, chỉ mở DB thông thường sau khi view
authoritative xác nhận đúng epoch và reset idle/completed. Abort trước durable
intent có thể xin admission lại cho epoch cũ. Pending qua restart giữ fence;
sau completed chỉ bắt đầu journal trống trong epoch mới. Reboot sau completed
không purge lại. Không đổi format/reset wire hay dùng journal làm nguồn epoch.

Kiểm fixture với pre-intent abort, pending/restart trước và sau purge, verify
chậm/lỗi, sai attempt và symlink bị chặn, preservation sentinel, rồi ghi event
epoch mới và reboot giữ event. Kiểm process reset thật của Manager và hồi quy
catalog mặc định. Mốc lab cần serialized hunk với owner Manager và môi trường
reset riêng. Production inventory, layout/hard quota và rollout giữ gate riêng.

Sau mốc UTC, reuse `JournalCompletionObserver` cho admission capture;
`ConfirmedJournalService::start` hiện một lần cho mỗi instance. Participant
cần một handle lifecycle ổn định và thay worker đã dừng bằng instance mới
sau fresh admission, tránh start lại một mailbox đã đóng. Hunk ngoài component
gồm truyền participant/cùng catalog trong `GatewayResetEnvironment` và hoãn
ordinary journal start theo kết quả bootstrap của `ConfigOwner` trong
`config_ipc_lab.cpp`. Chỉ cho lab reset composition đã có maintenance proof.
Ghi bằng chứng riêng cho kill/restart, purge idempotent, writer đã đóng và
config/factory data được giữ.

Admin đã duyệt và phase lab đã triển khai. Ubuntu VMware dùng source manifest
44/44, GCC 12.3/CMake 3.28.3/SQLite 3.54.1, Release chẩn đoán có
`-Wno-error=restrict` riêng trong cache. Năm CTest đạt, gồm reset unit stale
admission/sai attempt, reset process 9 ca Python, UTC unit và hai process hồi
quy. Chạy thêm riêng một ca thiếu participant khi restart, đạt với cùng
binary. Process đã kiểm abort trước intent, kill/restart trước purge, trước
sync, sau sync, sau verify, từ chối entry không hợp lệ, bảo toàn factory/key,
catalog mặc định và event epoch mới vẫn còn sau reboot. Ca catalog sai xác
nhận giữ nguyên pending và row cũ cho tới khi dùng lại đúng inventory.

Bằng chứng `build/evidence/op02-manager-reset-20261208-r1/`. Kiểm bằng
SIGKILL process trong lab, chưa đo power-cut storage thật. Strict Release,
TSan, ARM64/QEMU/board, layout/quota production và UTC production còn mở.

## CP0 chuẩn bị ARM64 và QEMU OP02

Admin duyệt cross-build và kiểm userspace với toolchain có sẵn, trong snapshot
OP02 riêng. Snapshot lấy từ source đã kiểm reset và đối chiếu lại 44 input
OP02, rồi pin toàn bộ source closure. Host compiler là GCC 13.3 Noble x86_64;
target `aarch64-linux-gnu`, baseline `-march=armv8-a`, Release. Native protoc
36.2 đã có của OP02 được pin SHA riêng. Root Noble, cross compiler, sysroot,
SQLite và archive dependency chỉ đọc. Cache build ARM và thư mục test thuộc
`/var/tmp/sbk-op02-arm64.fDeXC73h`. Cấu hình tạm ở đó, giữ CMake/toolchain và
flags mặc định repository. Kiểm ELF, loader và versioned runtime dependency
trước khi dùng `qemu-aarch64 -cpu cortex-a53` cho userspace.

QEMU full-system cần Admin cấp slot sau RL09 terminal. Đề xuất source runner
riêng trong `tools/qemu/op02-manager-journal.sh`, init guest và collector trong
`apps/manager/observability/tests/qemu/`, README/plan/SESSION tương ứng. Reuse
ELF Manager, 5 binary component và Python fixture đã build ở snapshot ARM.
Giữ entrypoint journal/confirm, TimeOwner, alarm và reset thật. Không build lại
toàn repo khi chỉ thay runner. File runner và init này đang ở bước kế hoạch.

Artifact package dự kiến `op02-arm64-package.tar.gz` có manifest tương đối,
SHA source/toolchain/dependency và runtime ELF closure. Bao gồm Manager,
projection/UTC/reset/journal/alarm tests, source Python fixture/fixtures và
device profile mà catalog đọc. Runtime target lấy cùng sysroot đã link, kiểm
`readelf` từng shared library và glibc symbol floor. Python 3.12/SQLite module
dùng exact ARM64 package pins trong `dependencies.lock.json`. Lưu hash kernel
Ubuntu `6.8.0-151-generic`, BusyBox và QEMU binary theo input package có sẵn.

Runner tạo riêng root image regular file (ext4 256 MiB), data image 64 MiB và
quota journal image 16 MiB trong scratch OP02 đã kiểm canonical. Root image
được lắp read-only trong guest. Journal volume và config test ở device khác
nhau. Dùng `virt`, TCG Cortex-A53, RAM 256 MiB, swap 0, đúng hai NIC virtio
với MAC từ `tests/qemu/wan-lan-256mib.nics.json`, role WAN/LAN theo hardware
profile QEMU. Hai mạng user mode riêng phục vụ inventory của checkpoint.
Fixture OP02 dùng local IPC. Chạy với serial log, QMP socket và watchdog hữu
hạn trong vùng OP02. Không lấy write handle vào disk/image của session khác.

Các pha thử trong một boot:

1. Kiểm RAM/CPU/NIC, ELF/dependency hash và UID test. Chạy component ARM trong
   guest rồi process journal/confirm/reopen và UTC/alarm với TimeOwner fixture.
2. Chạy process reset lab, gồm abort, catalog mismatch và SIGKILL quanh các cut
   purge/sync/verify. Kiểm factory/key sentinel và event epoch mới sau restart.
3. Mount quota image ở guest, chạy `quota_process_test.py` với user lab không
   phải root. Config và keys ở data filesystem khác. Giữ ENOSPC trong volume
   thử, kiểm actual confirm `saved`, journal pending/error, sequence/integrity
   sau stop, bỏ filler và reopen. Không dùng tmpfs để thay bằng chứng ext4.
4. Sau test process terminal, stop/join mọi writer và unmount volume trước khi
   guest tắt. Thu testcase/result, `MemAvailable`, PSS, mount/filesystem metadata,
   SHA trước/sau và log lỗi. Watchdog timeout hoặc thiếu result giữ gate mở.

Gate QEMU này kiểm runtime OP02 và filesystem của board ảo. A/B thuộc RL09;
storage power-cut, real clock/NTP/RTC và provisioning/quota production giữ
checkpoint target riêng. Sau nghiệm thu giữ package/manifest/log, dọn scratch
mount/image bỏ dở và giữ cache incremental ARM còn dùng.

### Kết quả chuẩn bị ARM64 ngày 08/12/2026

Snapshot OP02 có 990 file, trong đó 44 input chốt ở reset checkpoint khớp.
Toolchain 2724 file và sysroot 3399 file được pin và kiểm lại sau build. Root
Noble/sysroot/dependency được bind chỉ đọc. Sau khi chỉnh mount namespace cho
binutils và layout `/usr/aarch64-linux-gnu` của Debian, GCC 13.3 compile/link
đủ Manager và năm test binary. Lần đầu cache giữ flags Release rỗng; đã giữ
log riêng và build lại với `-O3 -DNDEBUG`, C++20, armv8-a và `-Werror` tường
minh trong compile command. Artifact cuối lấy từ lượt có flags đầy đủ.

ARM userspace Cortex-A53 đạt 25/26 component, process OP02 4/4 và reset 10/10.
Ca `op02-journal-exclusive` gọi `execl("/proc/self/exe", ...)` chưa đạt qua
wrapper loader. Giữ log syscall và ca này trong collector full-system để
kiểm tiếp. ELF Manager yêu cầu interpreter `/lib/ld-linux-aarch64.so.1`,
glibc symbol floor 2.38 và GLIBCXX 3.4.32, tương ứng runtime Noble đã chọn.

Runner/path validation 6/6; package cuối 760 entry, payload 76.452.867 byte,
root 256 MiB/data 64 MiB/quota 16 MiB đã tạo và `e2fsck -fn` đạt. Preflight
QEMU 8.2.2 và Python/SQLite runtime đạt; reuse vì runtime package bytes giữ
nguyên qua rebuild Manager. Package SHA
`7e5046456e24f930cf276998e79ae0834d54cb91229b22806696e4771f2f1200`.
Evidence/hash ở `build/evidence/op02-arm64-prep-20261208-r1/`.

Prepared final ở `/var/tmp/sbk-op02-arm64.fDeXC73h/qemu-prepared-r3`. Root
staging trùng, hai prep cũ, scratch và archive chuyển đã dọn sau đối chiếu.
Giữ 668 MiB gồm cache ARM, source và artifact còn dùng. Lượt full-system đang
chờ Admin cấp slot. Lệnh dự kiến sau khi kiểm không còn worker/ảnh đang dùng:

```sh
cd /var/tmp/sbk-op02-arm64.fDeXC73h/runner-src
bash tools/qemu/op02-manager-journal.sh boot \
  /var/tmp/sbk-op02-arm64.fDeXC73h/qemu-prepared-r3 \
  /var/tmp/sbk-op02-arm64.fDeXC73h/qemu-run-r1
```

Dự kiến 3–8 phút, watchdog 600 giây. `summary.json`, `serial.log` và log từng
pha là đầu ra bắt buộc. Chưa ghi full-system đạt. Native GCC 12 strict Release,
TSan và các gate production/board vẫn theo kết quả đã lưu.

### QEMU r1 và sửa package fixture closure

Admin cấp slot sau RL09 terminal. Full-system Cortex-A53 256 MiB/hai NIC đã
chạy và kết thúc 32,04 giây. Component 26/26 đạt, gồm `journal-exclusive` qua
fork/exec thật. Pha process kế tiếp có 4/4 ca lỗi `hardware fixture failed`
từ peer network; reset/quota chưa được chạy. Runner exit 1, QEMU exit 0 và
guest exit 1. Có report đầy đủ, process QEMU đã hết và slot trả Admin ngay.
MemTotal 208.332 KiB, MemAvailable thấp nhất 138.108 KiB, Manager PSS cao nhất
12.120 KiB. Hai NIC đúng MAC, config/quota khác filesystem.

Nguyên nhân là `network()` dựng Harness bằng fixture root `/src` đã compile
vào ELF, trong khi package chỉ cung cấp `/opt/sbk-op02/src`. Admin duyệt thêm
alias tương đối cố định trong guest. Validator kiểm đủ 5 fixture/profile path,
cùng SHA snapshot và canonical resolution trong root. Regression 11/11 gồm
missing/dangling/foreign alias và fixture bị đổi. ARM Python preflight đọc
hardware/site/network qua `/src` đạt. Manifest r3→r4 chỉ thêm một symlink;
760 entry trước và mọi ELF giữ nguyên. Không rebuild hoặc thay deadline.

Package r4 ở `/var/tmp/sbk-op02-arm64.fDeXC73h/qemu-prepared-r4`, SHA
`accdd445d407750d0dcb5c8005658839ad0fd26a9d90dcc070f3a85921be2986`.
Evidence r1, failed data/quota images nén và package r4 đã lưu tại
`build/evidence/op02-qemu-20261208-r1/`. Raw failed images và archive tạm đã
dọn sau khi so hash. Chờ Admin cấp lượt retry, dùng output mới `qemu-run-r2`.

### QEMU r2 đạt baseline ngày 08/12/2026

Admin cấp slot sau khi RL09 xác nhận không còn guest. Prelaunch đối chiếu
package r4, manifest/alias và runner source; output r2 mới. Chỉ boot một lần,
không rebuild ELF. QEMU, guest và runner đều exit 0 sau 184,32 giây. Report
đủ 29/29 pha: component 26/26 (gồm exclusive fork/exec), process OP02 4/4,
reset 10/10 và quota nonroot đạt. Root read-only, RAM256 MiB, hai NIC đúng
MAC profile, swap0. Collector dùng subprocess UID/GID21001 và service kiểm
owner; chưa có mẫu UID trực tiếp trong report.

MemTotal 208.332 KiB, MemAvailable thấp nhất 139.376 KiB, Manager PSS cao
nhất 13.494 KiB, 217 mẫu. Config và journal ở hai device khác nhau. Quota
thực có 11.513.856 byte filesystem; DB/WAL/SHM đều nằm trong volume đó.
Khi block khả dụng bằng 0, confirm config vẫn saved, journal pending với
error `commit_unknown`. Sau giải phóng filler: đối soát 0 row committed,
integrity `ok`, reopen state running. Không giả định commit thất bại rồi
replay. Guest đã sync/unmount thành công và hết process trước trả slot RL09.

Evidence ở `build/evidence/op02-qemu-20261208-r2/`: summary gốc, archive log
từng pha/command/metadata/hash và checkpoint cleanup. Archive SHA256:
`eb4bb6627385b43547c3f59e8168f60dbce9b3a2ac6c281a9a96475469b9fd82`.
Package r4 SHA256 giữ nguyên:
`accdd445d407750d0dcb5c8005658839ad0fd26a9d90dcc070f3a85921be2986`.
Đã verify bản Windows trước dọn run data/quota, prepared-r3 lỗi thời và các
archive chuyển tạm. Giữ prepared-r4/source/cache ARM 667 MiB, native cache
672 MiB còn tham chiếu. Không khởi động guest mới.

Chốt milestone **OP02 baseline Manager lab native + ARM/QEMU**. Native cũ
dùng Release chẩn đoán; optimized ARM13 strict compile/link và guest thật
đạt. Không chuyển kết quả này thành native strict hoặc TSan pass, không
gạch ID OP02 toàn bộ. Các gate phần mềm còn lại được gom ở CP3 dưới đây.

## CP0 đề xuất CP3 chốt phạm vi phần mềm OP02

Trạng thái: Admin đã duyệt CP3 theo ủy quyền người dùng ngày 08/12/2026.
Người dùng sau đó yêu cầu chỉ báo cáo trực tiếp tại session OP02, không gửi
thêm tin nhắn sang Admin Coordinator. Mục tiêu là chốt warning/sanitizer cho baseline
lab đã nối thật, dùng lại evidence CP2/ARM/QEMU còn cùng input. Không thay
contract, schema, default mode, dependency lock hoặc source nền để che lỗi.

Phạm vi dự kiến là private source/build OP02, evidence mới, README này và
SESSION. Dùng cùng frozen source 990 file/44 core inputs và closure build;
pin manifest trước chạy, phân biệt file đã đổi của worker khác. Target:
`sbk-edge-manager-config-lab`, `sbk-edge-config-owner-tests`,
`op02_journal_test`, `op02_alarm_test`, `op02_manager_projection_test`,
`op02_manager_utc_test`, `op02_manager_reset_test`. Không sửa source ở bước
kiểm này. Nếu gặp lỗi code cần sửa, gửi vị trí/hunk và regression cho Admin
duyệt trước theo owner file hiện tại.

1. **Strict native Release:** dùng GCC/G++13.3 đã có trong Noble host root,
   không cài/đổi compiler mặc định. Compiler ở
   `/home/fancy/work/sbk-native-noble/rootfs/usr/bin/x86_64-linux-gnu-g++-13`;
   namespace/toolchain/runtime pin riêng, dependency nguồn read-only, build
   cache mới tách GCC12 và ARM. Kiểm C++20, `-O3 -DNDEBUG`, warnings-as-errors
   trong verbose compile command; không dùng `-Wno-error=restrict`. Build
   nhóm target một lượt, chạy đủ component OP02, process4/reset10, executable
   ConfigOwner regression và `manager-config-process` mode mặc định. Liệt kê
   CTest trước lọc để không nhận selection rỗng. Nếu warning nền còn tái hiện,
   giữ strict gate FAIL và trình hunk cần sửa; không gọi build chẩn đoán pass.
2. **ASan/UBSan ownership mới:** dùng option sanitizer sẵn có của repo trên
   private build cùng snapshot. Chạy projection/mailbox/service stop/fence,
   UTC, reset participant và process reset/recovery. Đây là boundary có
   lifecycle worker mới; alarm ASan6/6 trước đó chưa bao phủ reset. Dùng lại
   Debug CP2 và evidence memory/parser không đổi; không lặp full repo matrix.
3. **TSan runtime trước test:** Noble hiện có GCC13 `libtsan.so.2.0.0`. Pin
   compiler/runtime rồi thử minimal threaded binary trong namespace riêng.
   GCC12 minimal đã lỗi mapping, không lặp lại lượt đó. Nếu GCC13 runtime
   chạy được, kiểm concurrency mailbox/service/stop/reset bằng targets trên.
   Nếu minimal cũng lỗi `unexpected memory mapping`, lưu command/version/
   maps/stderr và giữ gate môi trường chưa đạt để Admin chốt nơi kiểm tiếp.
   Không đổi ASLR/sysctl/OS, cài toolchain hay nới runtime policy để ép pass.
4. **Chốt bằng chứng:** map source/flags/toolchain từng variant, gắn kết quả
   native Debug đã có và QEMU r2 với đúng inputs. Không rerun QEMU/ARM khi
   ELF/fixture/runner/package không đổi. Lưu summary/hash, đợi mọi process
   terminal rồi dọn scratch/DB/WAL/tmp, giữ cache incremental còn dùng.

Điều kiện chốt phần mềm: strict native thành công, regression phạm vi OP02
và default mode đạt, ASan/UBSan boundary mới đạt, TSan có kết quả thực hoặc
một gate môi trường được Admin ghi nhận rõ, không bị ghi thành race-free.
Việc chấp nhận giới hạn sanitizer/đóng ID thuộc nghiệm thu Admin sau evidence.

Production composition/provisioning (private directory, volume quota tổng,
trusted NTP/RTC), target power-cut/storage và SDK/BSP không nằm trong đợt
kiểm phần mềm này. MX05 giữ alarm lifecycle nâng cao. Các phần đó được ghi
đúng giới hạn của baseline, không tự sinh thêm việc board/HIL khi chưa có
đầu vào. RL09 tiếp tục ưu tiên CPU/QEMU trong lúc OP02 archive/chuẩn bị CP3.

### CP3 đang kiểm trên snapshot giữ nguyên

Private stage `/var/tmp/sbk-op02-cp3.uf2AMomo` dùng source 990/990 và core
44/44 khớp ARM/QEMU. Native GCC13 strict Release đã build đủ 7 target và
đạt 29/29 CTest OP02/default process; ConfigOwner 174 pass/3 skip. Các ca
skip phụ thuộc quyền/fixture, được giữ trong log. Không dùng
`-Wno-error=restrict`. Chưa coi đây là hoàn tất toàn CP3.

ASan/UBSan minimal chạy đạt; TSan13 minimal exit66 vì `unexpected memory
mapping` trước main. Đã ghi compiler/runtime hash, C++20/thread/sanitizer
flags, ELF và environment; không thay ASLR/sysctl hay cài package.

Review instrumentation cho thấy target standalone OP02 chưa kế thừa option
sanitizer của root build. Trong phạm vi private build đã duyệt, dùng
`CMAKE_PROJECT_INCLUDE` + deferred target options trong file evidence
`asan-instrumentation.cmake` để instrument SQLite, journal, projection,
mailbox/service và test executable tương ứng bằng ASan/UBSan. Option repo
vẫn instrument Manager/UTC/reset và codec ABI theo convention hiện có.
Không sửa shared CMake/source. Compile commands phải chứng minh đủ 13 TU
liên quan có cờ sanitizer trước khi nhận test pass. Đây là override kiểm
thử được lưu cùng evidence, chưa phải bản sửa propagation của build repo.

### CP3 phát hiện lỗi và kế hoạch bổ sung cần duyệt

ASan/UBSan đạt 14/15 CTest; process OP02 4/4 và reset/recovery 10/10 đạt,
unit `op02-manager-reset` thất bại. Chạy lại riêng theo `until-fail:5` đã
fail ngay lần đầu, không thay bằng lượt xanh. GDB trên đúng ELF ASan đã ghi
chuỗi enqueue: attempt `41` quiesce/purge, finish pending, admission mới,
attempt `41` purge lại, rồi attempt `42` quiesce. DB test đã bị xóa trước
purge hợp lệ của attempt mới. Đây là lỗi nhận lại request cũ khi `bind()`
thay lease/attempt_live, trong khi `active` vẫn giữ attempt đã kết thúc.
Không có báo cáo ASan/UBSan memory violation; gate vẫn FAIL do sai hành vi.
Debug bằng GDB tắt LeakSanitizer riêng vì ptrace, không dùng kết quả debug
thay gate sanitizer chạy `detect_leaks=1`.

Lượt Release trước có project warnings/Werror trên Manager/ConfigOwner,
29/29 CTest và 174 pass/3 skip là kết quả thật. Khi override riêng truyền
đủ warnings vào module standalone OP02, strict build phát hiện initializer
thiếu ba optional field ở `config_apply_alarm_source.cpp:13` và bản sao
range-loop không cần thiết ở `confirmed_event_projection_test.cpp:329`.
Vì vậy chưa công bố toàn bộ module strict pass. TSan13 vẫn gate môi trường.

**Mục tiêu bổ sung:** chặn request của attempt đã finish ngay cả sau bind
admission mới; đưa policy warning/sanitizer root vào đúng target OP02 trong
build repo và sửa hai warning thực, giữ default opt-in và schema/API.

**Phạm vi source chính xác (chưa sửa):**

1. `apps/manager/observability/journal_reset_participant.cpp`: sau kiểm
   admission ở `Impl::step`, từ chối request cùng `active` attempt khi
   `reset_disposition` đã có. Chỉ quiesce bằng attempt mới được thay active
   sau worker/queue cũ terminal. Không revive job cũ bằng lease mới, không
   thêm I/O/callback trong mutex, không đổi reset wire hoặc admission API.
2. `apps/manager/observability/tests/journal_reset_test.cpp`: giữ ca revoke
   đang chạy; thêm regression xác định bằng quiesce receipt rồi finish
   pending khi worker idle, bind lại, gửi old purge, đợi fresh quiesce.
   Barrier ghi nhận mọi purge bị thực thi trong khoảng cấm và từ chối I/O
   đó; fresh receipt tạo điểm đồng bộ để kiểm zero old purge và DB còn.
   Sau đó kiểm purge/verify hợp lệ bằng attempt mới. Không dựa sleep để
   biến race thành pass, không bỏ assertion cũ hoặc tăng deadline runtime.
3. `apps/manager/observability/config_apply_alarm_source.cpp`: khởi tạo
   tường minh ba optional context trống của observation unavailable.
4. `apps/manager/observability/tests/confirmed_event_projection_test.cpp`:
   range-loop dùng `const auto&`, giữ cùng dữ liệu/assertion.
5. `libs/observability/CMakeLists.txt`: khi target root build options có,
   nối PRIVATE vào project library/test target; SQLite upstream chỉ nhận
   sanitizer compile/link options tương ứng, không nhận warnings cho code
   handwritten. Standalone vẫn dùng convention flags đã tài liệu hóa.
6. `apps/manager/observability/CMakeLists.txt`: nối build options PRIVATE
   cho projection/mailbox/service library và projection test. Không sửa
   CMake root, dependency lock hoặc target của worker khác.

**Tương thích:** không đổi public API, DB/config/reset schema, UTC policy,
catalog hay mode mặc định. Thay đổi hành vi duy nhất là từ chối request của
attempt đã kết thúc; đúng contract fresh attempt của recovery. CMake sửa
instrumentation/warnings, không thêm dependency hoặc đổi compiler mặc định.
README kỹ thuật của hai component, plan và SESSION đi cùng checkpoint.

**Kiểm thử sau duyệt:** private mirror/cache OP02, pin delta từ core44;
regression reset mới phải đỏ trên logic cũ rồi xanh sau guard. Incremental
build nhóm target bị ảnh hưởng; kiểm reset/projection/UTC/process/default
và ConfigOwner liên quan bằng strict Release và ASan/UBSan đúng option repo,
không còn override để che propagation. Kiểm compile commands từng TU và
link runtime sanitizer. Reuse phần evidence nguồn/ABI không đổi; không
rerun TSan mapping hoặc full matrix. Với reset logic mới, chuẩn bị artifact
ARM và lên lịch kiểm QEMU ảnh hưởng sau khi tài nguyên được xác minh trống;
không tự dùng guest/image/cache RL09. Lưu evidence FAIL trước/sau, hash và
dọn scratch khi process terminal. OP02 chưa đóng cho tới các gate này đạt.

Bổ sung khảo sát trước khi sửa: khi build tiếp hai target journal/alarm với
warnings đầy đủ, chỉ `libs/observability/tests/alarm_filter_test.cpp` còn
warning missing optional initializer cùng loại. Đề nghị thêm đúng file test
này vào phạm vi: điền `{}` cho UTC/revision/generation trong các aggregate
fixture cũ, giữ nguyên dữ liệu/assertion và public header. Không tắt warning.
Journal test đã compile strict. Các sửa còn lại trong sáu file đã được người
dùng trả lời **“Duyệt sửa và kiểm tiếp”** ngay tại session OP02.

Người dùng đã trả lời **“Duyệt thêm fixture này”** cho file test alarm bổ
sung. Đã triển khai guard từ chối finished attempt, regression idle rebind
và các hunk warning/CMake đúng phạm vi bảy file. Regression mới build với
logic cũ đã FAIL `Finished reset attempt admitted after rebind`; kết quả
sau sửa ở phần dưới. Archive trước sửa giữ đủ FAIL/trace/runtime/hash ở
`build/evidence/op02-software-cp3-20261208-r1/cp3-before-fix-evidence.tar.gz`,
SHA `9f5e67d9700ef6c98ed0edf80ef2140d644be9a0b04d9a1b0e0256028f22271e`.

### Kết quả sau sửa trên native và ARM

Snapshot mới giữ 990 file, đúng 7 delta trong core44. Release GCC13 đạt
29/29 CTest trong 26,34s; ConfigOwner ELF giữ SHA nên reuse 174 pass/3 skip
isolated-root đã có. ASan/UBSan đạt 29/29 trong 44,47s, gồm regression reset
mới, process journal/UTC/alarm, reset/recovery và default serve mode. Đã bỏ
private override bằng unset `CMAKE_PROJECT_INCLUDE`; flags proof xác nhận
16 TU C++ dùng C++20/Werror và 17 TU có ASan/UBSan (kể cả SQLite) bằng CMake
repo. Không dùng `-Wno-error`; public header/API/schema giữ nguyên.

ARM GCC13 compile/link sáu ELF đạt strict `-O3 -DNDEBUG`, C++20/armv8-a;
unit reset cập nhật chạy ARM userspace đạt. Chuẩn bị package r5 mới có SHA
`7ce2d087b12a9df24099e7d2bf0270238863e1af677e4b54a1e8b8231d71100e`.
Đã xác minh actual zero full-system guest trước launch bản sửa trong vùng
OP02 riêng. Lượt r3 đạt 29/29 pha trong 191,48s: component26/26, process4/4,
reset10/10 và quota nonroot. Guest/runner/QEMU đều exit0, không còn process
QEMU trước cleanup. Profile RAM256/2NIC/swap0/root read-only giữ nguyên.
MemAvailable thấp nhất139.164/208.332 KiB, Manager PSS cao nhất13.472 KiB,
218 mẫu. UID21001 theo collector/owner checks, chưa có mẫu UID trực tiếp.
Quota hết block vẫn confirm saved, journal pending/commit_unknown; sau
giải phóng filler đối soát0 row, integrityok/reopen running. Không replay.

Source/package r4 được giữ trong evidence lịch sử. Toolchain2724/sysroot3399
và native root12379 file được kiểm SHA không đổi. Current Windows core44
khớp snapshot đã kiểm sau đúng bảy delta. TSan13 vẫn unresolved environment,
không lặp chương trình tối thiểu nguồn/môi trường không đổi.

Evidence cuối ở `build/evidence/op02-software-cp3-20261208-r1/summary.json`;
archive sau sửa SHA
`1ab4d2fbbe424e5114c84409ebcc740b06b4b1706ff5c7bad4735184d4a89089`,
native binary archive SHA
`a39d08f84e28fbaf1386bcec87184c4e60fb39b4dba977348cbde78252ce10d5`.
Đã đối chiếu SHA bản Windows và kiểm13 ELF trong archive trước xóa raw
ASan cache đã hoàn tất, GCC12 Release cache lỗi thời, prepared-r4 cũ và
archive chuyển tạm. Receipt ước tính thu hồi4.081.627.136 byte allocated;
giữ GCC13 Release/ARM cache incremental và prepared-r5 còn dùng. Dữ liệu
scratch/DB/WAL của test đã dừng và dọn; không đụng RL09.

Kiểm SHA phụ trước boot bị lỗi gõ65 ký tự; shell ngoài vẫn launch. Đã kiểm
ngay actual hash khớp prepared manifest, runner đã xác minh artifact trước
boot, chỉ có một guest. Ghi đúng lỗi kiểm phụ và đối soát trong
`prelaunch-r3-correction.json` của archive, không nhận kiểm phụ đó đã pass.

Chốt các gate thực thi được của CP3: strict Release, ASan/UBSan và actual
ARM/QEMU đạt sau sửa. Chỉ còn gate TSan môi trường chưa được nghiệm thu;
không tự gạch toàn OP02 hoặc suy ra production/HIL. Không gửi báo cáo sang
Admin Coordinator theo yêu cầu mới của người dùng. Base commit giữ nguyên,
chưa commit/CI.

## CP0 xử lý gate TSan theo yêu cầu tiếp tục ngày 08/12/2026

Người dùng yêu cầu tự động xử lý TSan để đóng OP02 và cleanup mỗi checkpoint.
Khảo sát xác nhận VM chưa có Clang19, GCC12/13 minimal đã lỗi trước main,
Windows chưa cài WSL. Repo `linux-tsan`/Native CI đã chọn Clang19; không đổi
compiler nghiệp vụ, preset hoặc dependency lock để xử lý môi trường test.

Phương án chuẩn bị môi trường trong phạm vi private build: tạo riêng
`/var/tmp/sbk-op02-tsan.XXXXXXXX`, đọc metadata Ubuntu Noble đã ký từ lab
root có sẵn, pin version/SHA các gói Clang19/runtime cần cho amd64. Download
và giải nén vào tool root riêng, không chạy postinst/apt install hay thay
Native Noble root đang dùng chung. Compiler/root sysroot được bind read-only
vào namespace OP02; giữ ASLR/kernel/sysctl hiện tại, không suppression hoặc
runtime option bỏ qua module chưa instrument.

CP0 đầu ra là compiler/runtime pin, clean-threaded minimal chạy ổn định
3/3 và intentional-race positive control phải báo đúng data race. Khi đạt,
build riêng C/C++ Clang19 với C++20 và repo option TSan, ASan OFF, cùng
snapshot990/core44 sau fix7. Kiểm compile/link instrumentation xuyên
mailbox/service/journal/SQLite/UTC/reset và ABI dependency; chỉ chạy nhóm
OP02 đã có cho stop/fence/queue/reset, process integration liên quan nếu
runtime đủ. Dùng lại Release/ASan/QEMU còn cùng input; không boot QEMU lại.

Không sửa source/test/schema/build config trong repo ở đợt môi trường này.
Nếu TSan phát hiện lỗi thật cần sửa source, trình hunk và regression theo
AGENTS trước khi sửa. Technical README/plan/SESSION và evidence được cập
nhật; giữ artifact có hash, dọn download/build bỏ dở khi kết thúc checkpoint,
giữ cache còn dùng đến khi các test TSan terminal. Chỉ đóng OP02 baseline
khi gate thật đạt và các giới hạn rollout đã được phân biệt rõ.

### Runtime Clang19 đã đạt; bổ sung tương thích FIEMAP cần duyệt

Đã xác minh chữ ký InRelease và SHA index/package Ubuntu Noble, giải nén
11 gói vào tool root riêng. Clang19.1.1 clean-threaded smoke đạt3/3; control
cố tình data race bị TSan bắt đúng exit66, có stack file/line qua addr2line.
Không đổi ASLR/sysctl, không suppression. Snapshot990/core44 và ba input
diagnostic export giữ hash: reuse 10/10 diagnostic/redaction đã có.

Strict build Clang19 dừng ở `platform/linux/src/durable_files.cpp:30`:
`fiemap header{}` kích hoạt `-Wzero-length-array` từ Linux UAPI. Đây là
compatibility compile, chưa phải finding race. File Windows và snapshot cùng
SHA `74dc35d4254f11426124aec0c36cbb01ce9e4de9316643279129cf11ae583b3f`;
mọi hunk khác của worker trước phải được giữ.

Kế hoạch bổ sung đúng một file source: đổi khai báo header sang default
declaration rồi `std::memset(&header, 0, sizeof(header))`, sau đó gán cùng
length/count. File đã include `<cstring>`. Không đổi size/alignment UAPI,
giới hạn extent, ioctl, logic xử lý lỗi, public API hoặc schema. Không tắt
warning/Werror. Probe tương ứng đã compile/run strict Clang19+TSan đạt và
xác minh các field zero/length/count.

Sau duyệt: chỉ sửa hunk này trên Windows; đưa vào source mirror OP02 riêng,
không sync source/cache RL09. Incremental build/test
`sbk-edge-durable-files-tests` và nhóm OP02 còn thiếu; kiểm Clang TSan và
GCC13 Release trực tiếp cho durable-files. Giữ gate Release/ASan/QEMU của
runtime OP02 khi code module không đổi, ghi riêng delta initializer platform
và evidence tương thích. Cập nhật linux-build technical note, plan/SESSION,
lưu hash trước/sau và dọn scratch/download khi checkpoint terminal.

Người dùng đã trả lời **“Duyệt hunk FIEMAP”** tại session OP02. Chỉ hunk
khởi tạo header được sửa; mọi thay đổi khác trong file platform giữ nguyên.
Runtime bootstrap archive đã verify SHA Windows:
`37e04afdf259355af5ccb0079613f65fec87136e5895238d6d0cec51e1a24934`.
Projection/mailbox/service/stop/fence đạt11/11 TSan trong0,65s trước hunk
platform; hash ELF được pin để reuse nếu không đổi. Đã dọn58.038.840 byte
gói download sau khi giữ package pins/chữ ký, giữ extracted tool root và
cache cho các bước còn lại. Chưa đóng OP02 khi Manager/reset/UTC chưa kiểm.

## CP3 TSan đạt và nghiệm thu OP02 backend baseline (08/12/2026)

Phạm vi môi trường đã hoàn tất bằng Clang19.1.1 cùng runtime riêng. Hunk
FIEMAP do người dùng trực tiếp duyệt đã được kiểm; source platform SHA sau
sửa là `54c0c95bf23c2e2b36458b8f8467633602af1bc2332220e6123045eaa5d3d54c`.
Core44 OP02 không đổi. Snapshot990, tool root414 file và Noble root12379
file đã được kiểm hash; không đổi compiler/preset/dependency lock của repo,
không cài vào host, không đổi kernel/ASLR/sysctl và không dùng suppression.

| Gate | Kết quả và cách nghiệm thu |
| --- | --- |
| Runtime TSan | Clean threaded3/3; intentional race exit66 có report/stack |
| Manager TSan | 15/15 theo nhóm11 projection/mailbox/service/stop/fence +4 UTC/reset/process; reuse11 bằng exact ELF SHA |
| Child report capture | Hai process fixture/14 ca Python đạt;0 report; positive control xác minh capture hoạt động |
| Instrumentation | C/C++ cùng Clang19; Debug `-O1 -g`, C++20, Werror, TSan ON/ASan OFF;17 TU liên quan,228 TU codec và transport/SQLite được kiểm flags |
| FIEMAP compatibility | Durable-files58/58 Clang TSan và58/58 GCC13 Release; không đổi ABI/ioctl/schema |
| Strict native và memory | Dùng lại Release29/29 và ASan/UBSan29/29 theo core44 của CP3 sau sửa reset |
| ARM/QEMU | Dùng lại actual29/29 pha package r5 sau sửa reset, không boot lại cho thay initializer platform |
| Diagnostic export | Dùng lại10/10 sau kiểm exact SHA ba input code/test/fixture; allowlist và redaction không đổi |

Lệnh configure/build/test và môi trường mount được lưu trong archive:
`build-application.sh`, `finish-application.sh`, `namespace.sh` và
`verify-process-reports.py`. Nhóm trực tiếp còn thiếu chạy bằng:

```sh
export TSAN_OPTIONS=halt_on_error=1:exitcode=66:external_symbolizer_path=/usr/bin/addr2line:allow_addr2line=1
ctest --test-dir tsan-build -R '^op02-manager-(utc|reset|process|reset-process)$' --no-tests=error --output-on-failure
./tsan-build/tests/sbk-edge-durable-files-tests --gtest_color=no
```

Lệnh trên dùng bên trong namespace riêng đã pin compiler/root/input, không
phải chỉ đặt flags trong một môi trường host bất kỳ. Child capture thêm
`log_path` trỏ tới thư mục evidence bên ngoài TMPDIR; không có report bị mất
do fixture tự cleanup. Không coi sanitizer chứng minh race-free tuyệt đối.

[Summary nghiệm thu](../../build/evidence/op02-tsan-20261208-r1/summary.json),
[raw gate result](../../build/evidence/op02-tsan-20261208-r1/test-summary.json),
[kiểm sáu ELF và core44 trên Windows](../../build/evidence/op02-tsan-20261208-r1/windows-verification.json)
và [receipt cleanup](../../build/evidence/op02-tsan-20261208-r1/cleanup-final.json)
đã lưu. Archive evidence SHA
`343d5e1c04332e584d5400ceffd6536a6631cc08e2cdbcd5245f64a79fb83fda`;
binary archive SHA
`9fa0fc7d76e03d3e1cf79b216498bdecb35d47a27738f8afed0978ed78b55a72`.
Giữ nguyên raw gate result ở thời điểm trước cleanup; summary ngoài archive
là trạng thái nghiệm thu cuối cùng sau kiểm bản sao và cleanup.

Test/process đã terminal, TMPDIR rỗng, không mount hoặc handle dùng các file
đã xóa. Sau hash verify Windows, đã dọn archive/handoff trùng và probe/upload
tạm; thu hồi ước tính65.556.480 byte allocated, ngoài58.038.840 byte download
đã dọn CP0. Giữ extracted Clang19 và TSan incremental cache còn dùng, cùng
source/manifest và các cache OP02 có tham chiếu; không đụng RL09.

Đóng **OP02 backend baseline** theo tiêu chí roadmap: event storm có giới hạn,
trace revision và diagnostic không lộ secret. Manager lab opt-in đã kiểm
native/ARM-QEMU cả UTC/reset/quota; default không bật observability. MX05
giữ lifecycle/rule/ack nâng cao; live API, production provisioning/NTP/RTC/
quota layout và board/HIL là phạm vi riêng, không công bố đã nghiệm thu.
Gạch riêng ID OP02 và ghi scope này tại SESSION. Base commit giữ nguyên
`3a1c9883efe793295b02ecaf19fe3f959c66543f`, chưa commit/CI. Không gửi báo cáo
Admin Coordinator theo yêu cầu người dùng.

