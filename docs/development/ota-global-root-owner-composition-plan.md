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
Người dùng yêu cầu hoàn tất dispatch component rồi tạm dừng; chưa bắt đầu phần
native composition/broker/foreground tiếp theo sau checkpoint đó.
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

## 3. Reader trước writer và nghiệm thu toàn luồng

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

## Checkpoint và tương thích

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
