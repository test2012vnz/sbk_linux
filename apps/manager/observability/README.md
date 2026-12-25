# Projection sự kiện Manager (OP02)

`ConfirmedObservation::capture` đọc `OwnerResult` đã hoàn tất từ caller nội bộ.
Chỉ `confirm` có kết quả `saved` ở Manager và storage, không lỗi file, store
`ready`, revision dương và có UTC hợp lệ mới sinh observation. `no_change`,
receipt đơn lẻ, `save`, `start_apply` và commit bất định không sinh observation.
DTO giữ hai số là revision và UTC millisecond. Generation số trong event để
trống vì generation ID của Manager là định danh 128 bit.

`ConfirmedEventProjection` chạy tuần tự trên worker của service. `offer` xếp đúng một
event `config_applied`. Khi slot đầy, bỏ event mới và tăng bộ đếm bão hòa. `flush_once`
chỉ thử một lần và giải phóng slot sau receipt một sequence hợp lệ. `busy` và
`capacity` giữ event để caller có thể retry có backoff. `commit_unknown`, lỗi I/O
và các lỗi ghi khác giữ event nhưng khóa mọi lần ghi sau. Receipt báo thành công
thiếu sequence cũng khóa ghi vì kết quả chưa rõ. `stop_accepting` từ chối event
mới và cho phép caller thử flush event còn lại. Projection không sở hữu DB, không
làm I/O trong destructor và không thay kết quả ConfigOwner.

Fixture dùng `EventJournalWriter` với DB riêng và một writer giả lập lỗi. Chạy
trên Linux với archive SQLite đã kiểm theo `dependencies.lock.json`:

```sh
cmake -S apps/manager/observability -B "$op02_build" \
  -DSBK_EDGE_SQLITE_AMALGAMATION_DIR="$op02_sqlite"
cmake --build "$op02_build" --target op02_manager_projection_test -j2
ctest --test-dir "$op02_build" -R '^op02-manager-' --output-on-failure
```

Kết quả và các gate còn lại nằm trong
[kế hoạch tích hợp](../../../docs/development/op02-manager-observability-plan.md).

`ConfirmedObservationMailbox` là handoff một slot giữa completion callback và
worker. `try_offer` trả ngay; khi đầy hoặc đã đóng thì tăng số bị bỏ qua (bão hòa)
và không thay observation đang chờ. `try_take` và `wait_until` chuyển DTO ra
ngoài mutex; chỉ sau đó worker mới được gọi `ConfirmedEventProjection` và SQLite.
`wait_until` nhận deadline monotonic. `close` dừng nhận mới, đánh thức worker và
vẫn cho lấy observation đã xếp. Caller phải đóng rồi chờ mọi producer/consumer
kết thúc trước khi hủy mailbox. Fixture kiểm nhiều producer, timeout và close.

`ConfirmedJournalService` là worker opt-in một thread, một SQLite writer.
Composition phải provision trước một đường dẫn tuyệt đối, canonical, thuộc
service UID và mode `0700`, tách khỏi config/OTA. Service chỉ dùng `events.db`
trong đó; DB đã có phải là file thường thuộc cùng UID, mode `0600`. Không tự tạo
hay xóa thư mục, không sửa DB khác. `start` khởi thread, `wait_ready`/`status`
cho biết open thành công hay lỗi; lỗi open không chặn Manager. `stop` đóng
admission, thử drain trong budget monotonic và join worker; một syscall SQLite
đã bắt đầu có thể vượt budget. Busy/full giữ event và retry sau 25 ms;
`commit_unknown`/I/O khóa ghi, giữ pending để đối soát, không replay mù.
Status chỉ có enum, bộ đếm và pending; không chứa config, ID hoặc credential.

`OwnerOptions::completion_observer` mặc định null. Khi bật, `ConfigOwner` gọi
observer sau `result.store_state` và trước completion, ngoài state lock.
`JournalCompletionObserver` chỉ capture `confirm` đã persisted và `saved`,
lấy UTC millisecond từ nguồn mà composition chọn rồi đưa typed event vào
mailbox. SQLite I/O chạy trên journal worker. `save`, receipt đơn lẻ và confirm
lặp không ghi `config_applied`.
Generation số vẫn null vì generation ID Manager là 128 bit. Event DB chỉ là
projection; file config POSIX vẫn là nguồn quyết định.

Build process lab bằng CMake >=3.25 và compiler hỗ trợ C++20 atomic shared_ptr:

```sh
cmake -S . -B "$op02_build" -DCMAKE_BUILD_TYPE=Debug \
  -DSBK_EDGE_ENABLE_MANAGER_OBSERVABILITY=ON \
  -DSBK_EDGE_SQLITE_AMALGAMATION_DIR="$op02_sqlite"
cmake --build "$op02_build" --target sbk-edge-manager-config-lab \
  op02_manager_projection_test op02_manager_utc_test sbk-edge-config-owner-tests -j2
ctest --test-dir "$op02_build" -R '^op02-manager-' --output-on-failure
```

Flag mặc định `OFF`; khi bật, binary lab thêm mode
`serve-observability ENDPOINT KEYS CONFIG_ROOT FIXTURES JOURNAL_DIR` và lệnh
`op02-status`. Mode này dùng network v1 và policy confirm của lab để kiểm
receipt/confirm thật trong process; không phải đường bật production. Test process
kiểm DB reopen, đúng một event, confirm lặp, và journal sai quyền không đổi
kết quả ConfigOwner. Chưa có hard quota cho tổng DB/WAL/SHM hoặc policy factory
reset của journal trên target; không bật production trước khi chốt các gate đó.

### Fixture quota filesystem trên host

`tests/quota_loop_host.sh` chạy riêng, cần root chỉ để tạo/mount một ext4 image
16 MiB trong mount namespace private. Thư mục config/keys/fixtures của
`tests/quota_process_test.py` ở ngoài image; DB, WAL và SHM ở cùng một mount.
Script kiểm backing file thường/canonical và loop mapping trước khi thử, rồi
unmount, kiểm loop đã rời backing file và xóa đúng scratch do nó tạo. Không đưa
ca này vào CTest mặc định vì cần mount privilege. Trong VM lab, với binary đã
build bằng flag OP02:

```sh
sudo unshare --mount --propagation private bash \
  apps/manager/observability/tests/quota_loop_host.sh \
  "$op02_build/tests/sbk-edge-manager-config-lab" \
  tests/fixtures/config/site "$(id -un)" \
  apps/manager/observability/tests/quota_process_test.py
```

Fixture khởi tạo DB khi kho trống, dừng process, điền filler thử bên trong
image, mở lại Manager và chạm giới hạn trước confirm. Receipt site/network thật
vẫn đưa ConfigOwner đến `saved`. Journal có thể trả `commit_unknown`; test dừng
writer, bỏ filler, kiểm `integrity_check` và sequence trước khi mở lại, không
replay event khi commit chưa rõ. Bằng chứng native hiện tại: config confirm
`saved`, journal `commit_unknown`/pending, DB có 0 row sau đối soát và mở lại
thành công. Kết quả này chứng minh lỗi quota trong fixture host, chưa chứng minh
quota/layout, reset hoặc durability khi mất điện trên target.

### Nguồn cảnh báo config apply trong Manager lab

`ConfigApplyAlarmSource::capture` chỉ sao chép `OwnerStatus` và version từ cùng
view immutable. View authoritative, readiness `ready`, lifecycle `running`,
worker còn sống, reset idle/completed và UTC trusted của lab là điều kiện để
`failed` thành `config_apply/active`, `applied` thành `config_apply/clear`.
Pending, applying, unavailable, mất view, maintenance và thiếu UTC thành
`unavailable`; không tự clear alarm cũ. Revision lấy từ version đã sample,
generation 128 bit của ConfigOwner không ép vào trường uint64 của journal.

Mode `serve-observability` lấy mẫu tối đa mỗi 100 ms từ view, đặt vào mailbox
một slot; worker sở hữu `AlarmFilter` và một SQLite writer dùng chung với event
confirm. Đổi full ConfigVersion khởi tạo lại debounce để không mang candidate
của version cũ. Worker chỉ drain transition khi slot event trống, giữ event
qua busy/capacity và fence ở commit bất định. Trạng thái `op02-status` có thêm
`alarms_written` và `alarm_coalesced`; `dropped` cộng bão hòa từ hai mailbox.
Mode `network-failed` chỉ phục vụ process fixture OP02 để gửi receipt thất bại
thật. `serve-observability` tin clock VM tường minh. Mode `serve-observability-time
ENDPOINT KEYS CONFIG_ROOT FIXTURES JOURNAL_DIR TIME_POLICY` cấp UTC cho cả
confirmation và alarm từ snapshot bất biến của TimeOwner cùng process.
Callback đọc snapshot, lấy thời gian monotonic và dùng `time::project_utc` để
kiểm TTL và range. Missing, invalid hoặc stale từ chối confirmation event mới
và khiến alarm sample unavailable. ConfigOwner vẫn trả `saved` nếu đã commit;
event thiếu UTC không được phát lại khi đồng bộ. UTC của event đã capture được
giữ nguyên qua debounce transition, rate limit và retry. Mode dùng TimeOwner
không lấy giờ từ VM khi snapshot hết trust.

Process fixture đặt `backend=fixture` trong policy của mode TimeOwner rồi kiểm
clock jump/mất trust, confirmation `saved` không sinh event, và UTC của các
row mới sau khi đồng bộ. Fixture chỉ kiểm composition lab. Production startup,
NTP/RTC trên target, hard quota và lifecycle MX05 còn ở các phạm vi riêng.

### Journal trong factory reset của lab

Mode `serve-observability-reset ENDPOINT KEYS CONFIG_ROOT FIXTURES JOURNAL_DIR
POLLING_ROOT CATALOG FACTORY MAINTENANCE_PROOF [CUT_DIR]` dùng catalog reset lab
hiện có và thêm `observability_store`, owner duy nhất của `site.observability`.
`MAINTENANCE_PROOF` dùng cùng contract supervisor của Manager. `CUT_DIR` là
private scratch tùy chọn của process fixture để dừng tại các điểm trước và
sau purge. Các mode Manager khác dùng catalog cũ.

Participant giữ descriptor và flock riêng cho thư mục journal. ConfigOwner
gửi tối đa một bước đang xử lý. Bước `quiesce` thu hồi handle nhận event trước
khi lifecycle worker dừng và join SQLite writer. Bước `purge` chỉ đến sau
durable epoch fence. Worker kiểm cả danh sách entry và inode rồi dùng
`unlinkat` trên descriptor đã ghim. Danh sách chỉ gồm `events.db`,
`events.db-wal` và `events.db-shm`; file lạ, symlink, hardlink và owner/mode
sai chặn purge. Worker fsync thư mục trước khi trả receipt. Lease bị thu hồi
chặn bước mới; dừng giữa thao tác đã bắt đầu đi qua recovery của cùng reset.
Request của attempt đã `finish_attempt` bị từ chối cả khi admission mới đã
bind cho cùng operation. Fresh quiesce bằng attempt mới phải chờ worker/queue
cũ terminal; admission mới không cấp lại quyền cho purge của attempt cũ.

Receipt mang operation, store, old/new epoch, Manager instance, attempt,
participant session và sequence. Nếu đã có receipt purge bền, recovery kiểm
thư mục rỗng qua verify. Nếu chưa có, recovery được lặp purge idempotent.
Catalog hoặc admission sai giữ pending. Journal chỉ mở lại bằng instance mới
sau view ConfigOwner authoritative cho đúng epoch. Lúc restart đã completed,
event mới của epoch hiện tại được giữ. Config, polling, factory identity,
credential và reset proof nằm ở các kho khác.

Kiểm native trên Ubuntu VMware bằng `op02-manager-reset` và
`op02-manager-reset-process`. Bằng chứng và phạm vi Release ghi tại
`build/evidence/op02-manager-reset-20261208-r1/`. Đây là hội nhập reset lab.
Deployment production còn cần ràng buộc provision cho private directory, quota
trên target và inventory đầy đủ.

### Chuẩn bị QEMU ARM64

Runner `tools/qemu/op02-manager-journal.sh` có hai lệnh độc lập. `prepare`
nhận JSON input gồm canonical source/build/sysroot, thư mục Python ARM64,
root host Noble, các pin SHA kernel/BusyBox/QEMU và manifest source. Python
runtime được kiểm từng file theo lock repository. Lệnh này tạo output mới,
package có manifest tương đối, root ext4 256 MiB, data 64 MiB và quota 16 MiB
bằng regular file. Nó kiểm ELF AArch64, runtime dependency, link nằm trong
root package, payload dưới 192 MiB và filesystem qua `e2fsck -fn`.

`boot` nhận thư mục đã prepare và thư mục evidence mới. Cần lượt QEMU do
Admin cấp. Guest dùng Cortex-A53, 2 CPU, 256 MiB RAM, hai NIC theo profile
MAC trong repo và root read-only. Collector chạy fixture với UID/GID 21001,
lấy số đo memory/PSS, kiểm 26 component case, process journal/UTC/alarm,
process reset và quota ext4. Watchdog host 600 giây giữ failure khi thiếu
report, thiếu pha hoặc lỗi unmount. Khi đạt, giữ log/result và dọn data/quota
copy riêng của lượt chạy. Lượt lỗi giữ image để đối soát rồi cleanup theo
checkpoint. Nguồn giờ vẫn là TimeOwner fixture của lab.

Ví dụ sau khi input/package đã được kiểm:

```sh
bash tools/qemu/op02-manager-journal.sh prepare /absolute/inputs.json /absolute/new-prepared
# Chạy dòng này sau khi Admin cấp slot QEMU.
bash tools/qemu/op02-manager-journal.sh boot /absolute/new-prepared /absolute/new-evidence
```

Host test `python3 -B apps/manager/observability/tests/qemu/runner_test.py`
kiểm pin bị đổi, manifest traversal và symlink ra ngoài root/cycle. Kết quả
userspace ARM, chuẩn bị image và full-system được ghi riêng trong evidence.

Peer lab dùng `Harness` với compile-time fixture root `/src`. Package tạo
alias tương đối cố định `src -> opt/sbk-op02/src`, kiểm đủ hardware/site/network,
network-v2 và device profile cùng SHA snapshot trước khi tạo image. Alias đã
có, dangling hoặc trỏ sang thư mục khác bị chặn. Quy tắc package vẫn từ chối
link tuyệt đối hoặc link ra ngoài staging root. Đây là đường fixture dành
riêng cho binary lab.

### Nghiệm thu baseline native và ARM/QEMU

Ngày 08/12/2026, full-system r2 đạt 29/29 pha trong 184,32 giây: 26 ca
component, 4 ca process journal/UTC/alarm, 10 ca reset/recovery và quota ext4.
Binary ARM64 dùng GCC 13.3, C++20, `-O3 -DNDEBUG`, `-march=armv8-a` và
strict warnings. Ca journal exclusive fork/exec đã đạt trong guest thật.
Profile giữ RAM 256 MiB, hai NIC, swap 0 và root read-only. Collector tạo
process con với UID/GID 21001; report chưa lấy mẫu UID riêng. Manager PSS cao
nhất 13.494 KiB; MemAvailable thấp nhất 139.376/208.332 KiB.

Quota dùng filesystem khác config. Khi hết block khả dụng, config confirm
vẫn `saved`; journal báo pending/`commit_unknown`. Sau giải phóng filler,
đối soát không có row đã commit, integrity `ok` và journal mở lại `running`.
Không replay event có kết quả commit chưa xác định. Writer/process đã dừng,
guest unmount rồi tắt thành công; lượt QEMU đã trả cho RL09.

[Report](../../../build/evidence/op02-qemu-20261208-r2/summary.json) và
[checkpoint/hash/cleanup](../../../build/evidence/op02-qemu-20261208-r2/checkpoint.json)
ghi kết quả lab. Package r4 chỉ thêm alias fixture so với r3; mọi ELF giữ
nguyên. Đây là checkpoint r2 trước đợt CP3. Kết quả bản sửa CP3 được ghi
riêng bên dưới và trong
[kế hoạch CP3](../../../docs/development/op02-manager-observability-plan.md).
Tại checkpoint r2, milestone là **OP02 baseline Manager lab native + ARM/QEMU**;
toàn ID OP02 khi đó chưa đóng. Provisioning/UTC/quota production và power-cut target có phạm
vi nghiệm thu riêng; QEMU không thay bằng chứng trên board.

### Policy build của OP02

Trong root build, library/test OP02 nhận `sbk_edge_build_options` để cùng
warnings-as-errors và sanitizer với Manager. SQLite chỉ nhận instrumentation
sanitizer, không nhận warning policy của mã handwritten. ASan/UBSan hoặc
TSan dùng option tương ứng của repo trong cache riêng; không bật đồng thời.
Standalone không có root build-options target tiếp tục dùng compiler/linker
flags do người chạy chỉ định. Không đổi dependency, schema hoặc default
observability OFF. Gate CP3 trước sửa có lỗi reset và propagation; xem
evidence trước/sau, không dùng kết quả QEMU r2 của code cũ thay regression mới.

### Kết quả CP3 sau sửa admission reset

Snapshot 990 file với 7 delta đã được người dùng duyệt: guard finished
attempt, regression idle-rebind, propagation CMake và warning fixture.
Regression mới đỏ trên code cũ; sau guard, Release strict GCC13 đạt 29/29
CTest, ASan/UBSan đạt 29/29 bằng option repo. Flags proof bao phủ 16 TU C++
strict và 17 TU sanitizer gồm SQLite. ConfigOwner reuse 174 pass/3 skip
isolated-root bằng SHA ELF không đổi.

ARM64 strict build sáu ELF và unit reset userspace đạt. QEMU r3 chạy package
r5 đạt 29/29 pha trong 191,48s: component26/process4/reset10/quota nonroot.
RAM256 MiB/hai NIC/swap0/root read-only; MemAvailable thấp nhất
139.164/208.332 KiB, Manager PSS cao nhất13.472 KiB. Quota đầy vẫn confirm
saved, journal pending/commit_unknown; đối soát0 row, integrityok và reopen
running. Guest unmount/tắt sạch. UID21001 được cấu hình, chưa có mẫu UID
trực tiếp. [Báo cáo CP3](../../../build/evidence/op02-software-cp3-20261208-r1/summary.json)
và [receipt cleanup](../../../build/evidence/op02-software-cp3-20261208-r1/cleanup-after-fix.json)
giữ hash/artifact/bằng chứng trước và sau sửa.

Tại checkpoint CP3 này, TSan13 tối thiểu vẫn lỗi mapping trước main; chưa có
kết quả TSan của module. Gate đó đã được xử lý bằng toolchain riêng bên dưới.

### Nghiệm thu TSan và đóng OP02 backend baseline

Ngày 08/12/2026, Clang19.1.1 và compiler-rt cùng version chạy trong tool root
riêng với Noble userspace trên Ubuntu VMware. Không cài gói vào host, không
đổi ASLR/sysctl, không suppression. Clean-threaded minimal đạt 3/3; control
cố tình data race bị bắt đúng exit66. Build C/C++ cùng Clang, C++20, Debug
`-O1 -g`, warnings-as-errors, TSan ON và ASan OFF theo option repo. Kiểm
instrumentation gồm 17 TU liên quan, SQLite và transport/codec dependencies.

15/15 ca OP02 đạt theo hai nhóm: 11 projection/mailbox/service/stop/fence và
4 UTC/reset/process. Nhóm 11 được dùng lại sau kiểm exact ELF SHA không đổi.
Hai process fixture gồm 4 ca Manager và 10 ca reset/recovery; chạy thêm với
`TSAN_OPTIONS` có `log_path` ở ngoài scratch của fixture để không mất báo cáo
khi child bị kill hoặc teardown. Positive control xác minh đường capture
hoạt động; không có report TSan trong các process case thực.

Clang strict cần đổi riêng initializer FIEMAP của platform từ aggregate `{}`
sang khai báo rồi zero bằng `std::memset`, giữ nguyên ABI/ioctl/logic. Hunk đã
được người dùng duyệt; durable-files đạt 58/58 dưới Clang TSan và 58/58 GCC13
Release. Core44 OP02 giữ hash; kết quả strict Release29/29, ASan/UBSan29/29,
ARM/QEMU29/29 pha và diagnostic10/10 được dùng lại theo provenance, không
nhận đó là một lượt full matrix mới.

[Nghiệm thu cuối](../../../build/evidence/op02-tsan-20261208-r1/summary.json),
[kiểm bản lưu Windows](../../../build/evidence/op02-tsan-20261208-r1/windows-verification.json)
và [cleanup](../../../build/evidence/op02-tsan-20261208-r1/cleanup-final.json)
chốt OP02 **backend baseline**: journal có giới hạn, truy vết revision,
cảnh báo debounce/rate-limit và diagnostic export không lộ secret. Lifecycle
cảnh báo nâng cao thuộc MX05; live API, provisioning/UTC/quota production và
board/HIL có phạm vi riêng. Nghiệm thu này không công bố production/HIL.

