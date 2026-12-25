# Fixed-slot record storage của Root job

Theo [plan](ota-root-record-store-plan.md). CP1 native/UID/ASan của store và
platform strict extent đã đạt ngày04/12/2026. Chưa nối native foreground/reader
capability hoặc activation lease; không dùng CP1 thay whole-job authority.

RootJobRecordStore nhận container DurableFiles đã private/locked; mỗi job mở
child `job-<reservation_id>` với lock riêng. Một session ghi, default4/hard32
retained/partial jobs; không implicit cleanup/GC. Session outlives store được
invalidate/đóng resources khi stop; scope và inventory immutable vẫn có lifetime
theo handle, valid() chỉ atomic, không cấp grant. I/O/stop dùng serial owner.

`open_retained(current_reservation)` mở các reservation còn lại dưới cùng
container lock. Mỗi handle kiểm canonical manifest với ID của thư mục, root,
owner lock và inode gốc. Consumer gọi `capture` để kiểm bytes/extent của
từng hồ sơ theo ngân sách. Handle lịch sử chỉ đọc, bỏ floor dành cho thao
tác ghi và từ chối cả exact retry qua `put`. Phải nhả các handle lịch sử
trước `create`. `stop` thu hồi cả handle ghi và đọc. Manifest và envelope
vẫn dùng version 1.

`inspect_inventory` kiểm kê container khi các session đã nhả. Mỗi thư mục
chiếm một chỗ quota. Nếu manifest, scope, inode, envelope và extent chưa ghi
đều kiểm được, báo cáo có scope và tổng dung lượng đã khai báo khi reserve.
Khi kiểm không đủ, chỉ giữ reservation ID và vẫn tính quota. Kết quả đọc
có giới hạn, dùng từng record một và dựa trên cùng owner lock. `open_retained`
với ID rỗng mở toàn bộ lịch sử khi vắng writer. Lệnh
[kiểm kê COW](native-journal-fixed-slots.md#kiểm-kê-reservation-trước-rollover)
dùng hai API để ghép dung lượng và lineage.

`check` và strict `capture(..., verify_unused_extents)` gom các record còn zero vào một
batch kiểm chứng read-only dưới owner lease. Chỉ trả snapshot sau khi mọi
inode/parent/lock, byte zero và extent trong batch được kiểm đủ; lỗi ở một
record trả lỗi và không có partial view. Không cần đọc lại cùng byte zero
qua cả verifier nội dung và verifier unused. Capture thường và `read` vẫn
kiểm inode/byte, không tuyên bố đã kiểm extent. Không cấp thêm dung lượng hoặc sync,
không đổi manifest/envelope v1 hoặc quyền ghi/recovery.

`RootJobRecordSession::inspect_retention_binding` đo trực tiếp trên session
dưới khóa kho và reservation. Kết quả gồm identity của kho, khóa, thư mục
reservation, manifest, SHA manifest và SHA của chuỗi record theo thứ tự
manifest. Phép đo dùng cùng verifier với inventory, kiểm namespace trước
và sau khi đọc. Mapped journal dùng binding này để đối chiếu reservation
còn hiện diện trong tập thu hồi đã commit của checkpoint v2.

#### Vòng đời thu hồi record reservation

`reclaim_retired` là API dành cho Root maintenance đã có checkpoint v2
commit. Nó đối chiếu đầy đủ identity và SHA record khi reservation còn ở
tên gốc, sau đó chuyển nguyên thư mục sang `job-<id>.retiring` bằng rename
không ghi đè. Parent được sync trước khi xóa bất kỳ tệp con nào.

Khi mở lại, Root đối chiếu inode của kho, khóa và reservation, xác minh
manifest rồi kiểm mọi tệp còn lại theo identity trong manifest. Nó xóa
record trước, sync thư mục, rồi xóa manifest và khóa theo thứ tự. Root
sync lại parent sau khi bỏ tên thư mục. Lần chạy lại sau khi tên đã vắng
mặt vẫn sync parent. Thư mục còn ở tên `.retiring` tiếp tục tính quota và
chặn cấp reservation mới. Journal dùng danh sách từ bank v2 để đối chiếu
chính xác tên và inode trước khi bỏ qua thư mục đang thu hồi.

Policy và lệnh maintenance thu hồi cả ledger, record, reference và archive
thuộc phần tích hợp Root. Manifest, envelope và tên reservation thông
thường vẫn dùng định dạng hiện hành.

`probe_reservation` chỉ đọc các tên trong container để kiểm số chỗ trước
khi một kho khác cấp tài nguyên. `conflict` nghĩa là ID đã tồn tại. Luồng
reserve mở lại ID đó bằng toàn bộ request và kiểm record/extent ở trạng
thái chưa sử dụng trước khi cấp metadata. Kết quả probe đo quota thư mục
tại chỗ, còn việc ghi mới vẫn phải kiểm floor và allocation thật.

Manifest JSON format `sbk.edge.root-job-records` v1<=64KiB bind full resource
scope/specs/container/root/lock/parent/file IDs. Scope chỉ DTO, Root native owner
phải đối chiếu actual boot/install/source/reset/readers sau. Parser closed keys,
positive unsigned numbers, depth12, object keys32, canonical bytes; duplicate/
unknown/type/identity/alias sai không mở job. Keys logical<=64 ASCII, sorted và
unique, không là filesystem path. Tối đa127slots+manifest, physical names
r000.bin..r126.bin. Prepare allocate/sync nhóm<=16, không giữ toàn bộ fileFD
suốt session; child/root locks giữ tới release. Partial manifest/job giữ nguyên.

Envelope data80byte: SBKJR001(8), slot index uint32BE, payload length uint32BE,
manifestSHA256(32), payloadSHA256(32), rồi payload nonempty/binary. Payload max
65536-80 byte, capacity thực=80+limit. EOF phải exact encoded length, header/
scope/index/hash phải đúng; zero payload vẫn phân biệt untouched capacity.
Unused capacity cần đúng zero/capacity/identity/extent bằng native strict APIs. Complete bytes
không chứng minh grant hoặc fsync đã ACK; put exact retry confirm/sync existing
same inode, không ghi payload lần hai. Different bytes conflict và latch session.

Read/check revalidate named roots/locks, manifest original inode, closed parent/
child layout, floor và record identities. Read chỉ trả unused_bytes hoặc
complete_bytes, không sync/allocate hay chứng minh unused extent. Check/open
kiểm actual unused capacity bằng verify_unused_records (read-only); put dùng strict
open_unused_records trước write. Linux FIEMAP chứng minh toàn range đã allocate,
reject holes/unknown/shared/delalloc mappings mà không repair. Không chỉ kiểm
st_blocks vì allocation ngoài EOF có thể che mất extent trong range. Ordinary
resume_unused_records cũ vẫn được phép re-establish allocation, không dùng nó
làm proof capacity đã giữ. New virtual methods default unsupported; static
consumers rebuild, không đổi wire hoặc metadata format của component cũ.
Slot IDs giữ dải alphanumeric/underscore/dash/dot của install-context, không
lowercase/renumber ID khi đổi board. In-memory digests phát hiện consumed
record bị đổi trong lifetime; expected role/payload binding vẫn thuộc native
job controller. Read một record<=64KiB/lần, không cache mọi payload. Native
capacity verification không sync; strict open có sync existing files/parents,
không allocate/truncate/payload write trước put. Không chạy poll nền. Put chỉ
mở original unused inode, write/truncate/fsync/close/sync parent.
Lỗi I/O/partial/hash/alias/cancel invalidates; reopen phải kiểm lại toàn job,
không overwrite partial hoặc derive no-effect từ zero bytes/missing ACK.

Store không giải quyết install/NOR grant, shared-volume budget toàn hệ thống,
source maintenance/reset, reader-first, COW boot, GC/rollover hoặc pre-manifest
cancellation. Bốn retained jobs không phải lifetime limit sản phẩm; global owner
phải nối reference-aware retention trước production. Không đổi mode5/R2 evidence.

Ngày04/12 thêm bounded readonly `capture(maximum_payload_bytes)` cho native
journal adapter: tổng declared payload phải nằm trong budget≤1MiB; vector
theo sorted immutable request keys, bytes tự sở hữu, header kiểm trước/sau.
Không sync/fallocate hoặc kiểm extent unused; capacity/admission vẫn dùng
check(). Budget sai không revoke; I/O/envelope/namespace lỗi revoke và không
trả partial snapshot. [Native adapter](native-journal-fixed-slots.md) tiêu thụ
API này; checkpoint mới riêng, không thay provenance native3/asan2 bên dưới.
Checkpoint adapter `root-journal-slots/native4`:34store/no skip, UID34 cùng
ELF; `asan1`:34store/no skip/no diagnostic. Cùng source capture/budget/revocation
regressions,831observed inputs unchanged, artifact/flags/runner hashes và
thời gian trong technical adapter. Không lặp platform54 vì phần strict
extent/platform source không thay đổi ở đợt adapter.

Build focused target sbk-edge-root-job-record-tests; native inode/quota/reopen/
envelope/fault/real process death, UID65534 và ASan/UBSan sau native ổn định.
Kết quả thực tế bổ sung ở checkpoint; không nhận planned tests là đã pass.

## CP1 và artifact

`build/evidence/root-job-records/native3/`:store31/31 +platform54/54, cùng85case
rerunUID/GID65534/groups rỗng cũng đạt/no skip; không cộng thành170 distinct.
Incremental16steps70,821s, XMLstore0,889s/platform0,284s, UID0,909s/0,299s.
830observed source inputs giữ nguyên; previous2ELFs lưu trên D trước overwrite.
Native cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
Store ELFfb3efd496ad9556ab7b3779f9f984e55dbc30a61bc1c279be889763811d962c8;
platform71614b027a8188fe3ff0b4dcaca06422642a28b1abef6efdb37104638518e3a2.

`asan2/`:cùng31+54 đạt/no skip/no diagnostic,16steps109,224s,
XML1,254s/0,379s. Four actual TUs có -fsanitize=address,undefined, leak detection
và halt-on-error bật; observed inputs giữ nguyên. Store ELF
950b13dafa9ee2423b35080906c7096136c9d6dd75402ec859a810cc1a64baa5;
platform7f26c9e0c0ae934d7576512a2f8c87e02673a447689d062411cfe9d19523c055.
ASan cache9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9.
Guard C6GiB/growth1GiB không dừng; native9.080.426.496→9.046.544.384B,
ASan9.036.955.648→8.938.045.440B. Không full matrix/TSan/ARM/guest/newCI/Git.

Attempts1/native28+UID28/ASan28 là source cũ. Native2 added compatibility/read
test:29/30đạt, hole-punch case đỏ vì old resume allocate lại. Giữ XML/log và
baseline ELF ở native3; không sửa assertion để lấy pass. Strict API và FIEMAP
đã làm case đó xanh, thêm hole bị che bởi allocation ngoài EOF và3primitive
tests. Process death chỉ là fork/exit sau full write hoặc prefix, không power-cut.
QEMU R2 vẫn là frozen source trước component này, không là test code mới.
