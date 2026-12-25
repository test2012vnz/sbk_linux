# RL09 — phân tích deadline của source release sau khi xác nhận health

Admin Coordinator đã duyệt phạm vi ngày 07/12/2026 theo ủy quyền người dùng.
Đã triển khai pin rolling và diagnostic bounded. CP1 native đạt 60/60
(21 Root, 1 user namespace, 38 confirmation/clock), ARM64 build ba helper
đạt. Closure snapshot gồm 246 source/header duy nhất, với 234 trial,
210 health owner và 208 installer. Hai tệp `config_owner` giữ bản Manager
đã kiểm của r19 để tránh kéo thay đổi OP02 vào cohort. Header retention giữ
bản đã ký cho job 1. Ba tệp này là sai khác đã được Admin duyệt với Windows.
Snapshot native và ARM64 khớp exact từng tệp.

R21 đã ký bốn bundle. Startup B→A→A, signed install/activation, Main receipt,
đọc lại health window và source release đã đạt. Manager báo `observed`,
registry revision 5, error và broker error bằng 0. Log release r21 ghi
recheck trước dispatch 56,7 ms, khi trả kết quả boot proof còn 204 ms và
paired proof còn 197 ms. R19 không có log đủ chi tiết để đo mức giảm cùng
phép đo.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-release-proof-20261207/cp1-evidence.tar),
[bằng chứng source release](../../build/evidence/rl09-vmware-release-proof-20261207/r21-target-health-evidence.tar).

Đọc offline trên bản sao state sau khi guest tắt xác nhận source release đã
ghi bền vững trong registry revision 5. State, NOR và hai ảnh slot gốc giữ
nguyên SHA-256 trước và sau kiểm tra.
[Bằng chứng offline](../../build/evidence/rl09-vmware-release-proof-20261207/r21-target-offline-evidence.tar).

Cold reopen r21 boot đúng B và giữ nguyên ảnh slot. Supervisor dừng khi chờ
terminal Root. Main về `needs_reconcile/backend_unavailable`, không gọi confirm
hay rollback. Kiểm offline xác minh hash head và bank đã chọn ở revision 8,
có checkpoint cũ và một admission mới. Registry rev5 còn release. CRC env
hợp lệ, chỉ counter B giảm từ 3 xuống 2 khi boot. Bằng chứng thu hẹp lỗi về
đường quan sát backend và xác nhận của boot mới, chưa chỉ ra điều kiện cụ thể
khiến backend unavailable. Rollback chưa chạy. Đã dọn 725.549.056 byte ảnh
sao trùng và bản sao kiểm offline, giữ state/NOR lỗi và parent đã xác nhận.
[Terminal cold](../../build/evidence/rl09-vmware-release-proof-20261207/r21-cold-terminal-evidence.tar),
[journal và NOR offline](../../build/evidence/rl09-vmware-release-proof-20261207/r21-cold-offline-evidence.tar).

Đạt riêng 9 ca Manager IPC và 10 ca Root broker trên máy ảo. Chúng kiểm lại
quan sát release đã durable, peer exit/revoke, timeout, và registry không
thay khi `not_sent`. [Bằng chứng IPC/broker](../../build/evidence/rl09-vmware-release-proof-20261207/manager-broker-evidence.tar).

## Bằng chứng r19

QEMU slot B xác nhận Main receipt và bước đọc lại health window trên các
service còn sống. Root release trả `not_sent`, `BranchActivationError::expired`
(5), broker error 0. Mã broker cho thấy lease ban đầu đã được cấp. Mã cấp
dispatch hiện gộp expiry ở request/probe với `check_branch_write()` trả false
do lease, proof hoặc dữ liệu thay đổi. Chưa đủ phase/timing để kết luận expiry
thật hay guard nào thất bại. R19 có snapshot cài đặt đã xác minh trước target.

## Thay đổi đề xuất

1. Diagnostic hữu hạn trong `tests/lab/rauc_config_branch_writer.hpp` và
   `tests/lab/rauc_config_release_proof.hpp` ghi các mốc prepare journal,
   verify signed pair, reobserve boot, issue, kiểm live proof trước dispatch,
   cũng như Root operation và deadline nhỏ nhất của boot/pair. Lấy steady
   elapsed, guest remaining, live, stop, reader/session result. `apps/update-agent/config_branch_activation.cpp`
   bổ sung nhãn failure-only cho `command_deadline`, exact existing-release
   query, lease/authorization check và transport. Chỉ log mã, thời gian và
   nhãn cố định. Không in request, payload, credential hoặc raw exception.
2. Với rolling health release, thử dùng kết quả phân loại thuần đã xác minh
   dưới global owner lock nếu các nguồn đầy đủ vẫn khớp exact bytes. Phần
   chuẩn bị được phép đọc lại inventory, journal replay, health checkpoint,
   install/activation và fallback proof trước khi tạo boot/pair proof ngắn
   hạn. Pin selected head/bank, toàn bộ selected record set và logical
   checkpoint boundary, physical journal/root/lock, activation record scope,
   reader floor và exact whole NOR. Cân nhắc dùng API do `Publisher` tạo pin
   từ các file objects hiện hành trong `tests/lab/rauc_health_window.hpp`.
   Nếu chưa chứng minh pin bao phủ toàn bộ verified input thì giữ đường đọc
   cũ và chỉ ghi timing. Profile3/fixed/legacy và durable format giữ nguyên.
3. Trước broker reply và ngay trước gửi lệnh, xác minh live Root/Manager
   session, operation/deadline, metadata/reset, signed pair/readers và boot
   identity; kiểm lại full physical checks và exact head/frame/bank,
   checkpoint, activation bytes và NOR qua pin. Không dùng hash caller, không
   bỏ qua reader/source guard và không dùng proof chuẩn bị làm thẩm quyền.
   Sai bytes, lease revoke, stop hoặc hết hạn trả `not_sent` và giữ hold.
   Không kéo dài deadline, refresh proof gốc hoặc replay release đã gửi.
4. Prior release query vẫn kiểm exact operation/trace/scope. Chỉ chuyển bước
   đọc hoặc kết nối chuẩn bị ra ngoài short lease nếu vẫn có kiểm cuối cùng
   dưới cùng lease và chứng minh maintenance state không thể đổi giữa hai
   bước. Nếu chưa xác nhận điều này, giữ thứ tự của `SourceMaintenanceClient`.
   CAS và scope Manager, protocol, API, schema, migration và rollback giữ
   nguyên.

## Kiểm chứng

- Native CP1 gồm legacy release và rolling release, exact predecessor và
  no-replay existing receipt, mutation chỉ một byte ở bank/head/activation,
  reader/metadata/NOR/operation scope, expiry/stop/revoke trước `call()` và
  positive dispatch đúng hạn. Thêm kiểm chứng `not_sent` không ghi registry.
- Đối chiếu source closure và helper ARM64. Nếu thay helper nằm trong signed
  slot, dùng fresh cohort ký lại cùng toolchain; chỉ tái sử dụng closed
  install fork r19 khi tất cả input và helper áp dụng tương đương. Sau
  release verify registry và NOR, tiến cold reopen/fallback rồi job 2–5.

[Bằng chứng r19 và readback](../../build/evidence/rl09-vmware-r19-20261207/summary.md).

## R30 dùng pin activation cho source release rolling

R29 A2 đã có receipt và readback NOR đúng nhưng release dừng ở
`authorize` trước khi gửi Manager. Đọc registry rev8 ngoại tuyến thấy
hold còn và chưa có release record. Phép kiểm activation và rolling
source đã qua các mốc log tương ứng. Mã lỗi tổng `expired` lúc đó chưa
phân biệt được lỗi guard sau journal, lease hoặc kết nối.

R30 dùng pin activation của publisher trong đường rolling source release.
Pin được tạo dưới owner lock từ capture đã phân loại đầy đủ. Trước broker
reply và trước submit, Root vẫn đọc lại reserved bytes và extents, physical
journal và retained lineage/frontier. Chỉ tái sử dụng kết quả phân loại
khi các đầu vào khớp exact. Kiểm tra rolling head, readers, metadata,
boot, signed pair, trust, policy và toàn sector NOR giữ nguyên.
Diagnostic LAB ghi nhãn cho boot/NOR, journal, từng đầu vào metadata và
pair cùng dấu mốc proof hoàn tất. Nhãn cố định và mã lỗi không chứa dữ
liệu cấu hình. Thứ tự exact prior-release query, lease và đường legacy
giữ nguyên. Wire, schema, scope Manager và deadline không đổi.

Native Ubuntu VMware đạt 163/163 C++ và 5/5 ca gọi helper sau khi đặt
đúng quyền sandbox /tmp và /var/tmp cho UID thường. Log lần đầu được
lưu cùng checkpoint. Fixture target và fallback đều xác minh kết quả
activation pin trùng đường đầy đủ. Kết quả native kiểm tương đương,
mất binding và đọc lại, chưa chứng minh release R30 đã chạy trên guest.
ARM64 đối chiếu source closure, depfile, link inputs và reader notes.
Build lại ba helper có phụ thuộc. Chỉ ELF trial-dispatch đổi byte so
với R29. Đã đối chiếu SHA của evidence giữa VM và Windows, sau đó dọn
scratch build/test ở hai bên.
[Bằng chứng native và ARM64 R30](../../build/evidence/rl09-vmware-release-proof-20261207/r30-cp1-evidence.tar).

## R31 chẩn đoán Manager từ chối release A2

R31 ghi `proof_complete` cả trước broker reply và trước dispatch của
A2. `SourceMaintenanceClient::dispatch` chỉ trả
`rejected/denied` khi nhận phản hồi IPC từ chối. Đối chiếu ngoại tuyến
thấy registry rev8 còn hold và chưa có release record. Proof Root vẫn báo boot còn 190 ms ở
mốc kiểm sau. Lease phía Manager có thể hết sớm hơn, vì requester tính
hạn theo thời điểm gửi challenge cộng thời lượng do Root trả. Đây là
giả thuyết. Log hiện tại chưa phân biệt expiry, lease revoke hoặc sai
tuple tại Manager.

Đối chiếu B1 và A2 cùng R31 cho thấy B1 còn 209 ms và A2 còn 190 ms
theo boot proof Root tại lúc kết thúc kiểm cuối. Riêng A2 trả
`forbidden` trong khoảng 1 ms sau mốc đó, trước khi Root gọi observe.
Query maintenance trước đó đi tới bước kiểm receipt. Tầng transport dùng
cùng role và feature cho query maintenance và release, nên ưu tiên
đo các nhánh từ chối ở Manager adapter và admission của owner. Hai tác
vụ có quyền ghi khác nhau ở Manager. Mẫu này chưa chứng minh lease hết
hạn và không đủ để thay cách tính deadline.

Phạm vi chẩn đoán đề xuất gồm `apps/manager/config_branch_broker.cpp`,
`apps/manager/config_branch_ipc.cpp` và
`apps/update-agent/config_branch_activation.cpp` với regression ở
`tests/unit/manager/config_branch_prepare_test.cpp`. Chỉ cho lệnh
release LAB, log hữu hạn các mã từ chối cho principal/attach/live,
deadline phía Manager, action/operation/trace/version/plan và kết quả
submit. Mọi giá trị định danh hoặc payload chỉ được đối chiếu trong bộ
nhớ. Log chỉ ghi kết quả so khớp và thời gian còn lại. Giữ nguyên quyền
ghi, cửa sổ hai phía, quy tắc fail-closed và query receipt. Không dùng
chẩn đoán để renew lease hoặc phát lại release.

Native cần tách ca lease hết ở Manager khi Root còn thời gian, lease bị
thu hồi và tuple sai. Mỗi ca bị từ chối giữ registry và hold nguyên.
Ca dương xác nhận một release durable qua IPC. Sau parity và ký mới,
A2 cần có receipt, source release và data readback trước khi mở B3.
Người dùng đã duyệt phạm vi chẩn đoán này cùng tối ưu replay rollback.
[Trace và registry R31](../../build/evidence/rl09-vmware-release-proof-20261207/r31-cp2-a2-b3-evidence.tar).

## R32 chẩn đoán Manager ở native

Manager ghi mã pha cố định kèm thời gian còn lại cho lệnh nhả source bị
từ chối ở IPC hoặc ở broker. Root ghi pha `manager_rejected` khi nhận từ
chối từ Manager. Mỗi điểm ghi có giới hạn theo tiến trình. Hai bên chỉ
ghi mã pha, mã kết quả và thời gian. Tuple, định danh và nội dung request
được giữ trong bộ nhớ. Quyền ghi, hợp đồng IPC, deadline và xử lý receipt
giữ nguyên.

Native trên Ubuntu VMware đạt 10 kiểm thử IPC/ownership. Ca sai trace,
lease mất kết nối và lease hết ở Manager khi request Root còn hiệu lực
đều bị từ chối và giữ nguyên byte registry cùng source hold. Ca dương
tiếp theo ghi nhận release durable. Nguyên nhân lần A2 R31 vẫn cần được
đối chiếu bằng QEMU với bộ ảnh R32 đã ký.

ARM64 relink tái tạo byte của executable Manager R31 cả trước và sau
strip. File broker và IPC cùng toàn bộ repo dependency trong depfile khớp
giữa hai build. Trong gói gateway chỉ executable Manager thay đổi. Root
helpers được đo và kiểm reader note riêng trước khi ký.
[Bằng chứng CP1 native và ARM64](../../build/evidence/rl09-vmware-release-proof-20261207/r32-cp1-evidence.tar).

## R32 CP2 A2 dừng trước Manager IPC

B1 đi qua `submit_handle` ở Manager và source release được quan sát.
A2 cài và kích hoạt slot A. Kiểm tra ngoại tuyến A2 ghi nhận receipt
khớp toàn sector NOR, một last-good tương ứng và NOR ở ảnh sau effect.
Registry vẫn ở revision 8 với source hold và chưa có release record.

Ở A2, query receipt đã chạy. Sau đó `dispatch` trả `not_sent`,
`stage=authorize`, `probe=receipt`, `error=5`, `broker_error=0`,
`submitted=0`. Root ghi lease còn khoảng 178 ms, cửa sổ operation
còn hiệu lực và không có stop sau lần kiểm. Log `proof_complete`
xuất hiện ở cả hai lần recheck. Điều này khoanh lỗi vào cổng
`RootJobBrokerLease::check_branch_write()` trước khi gửi lệnh. Mã
`expired` của `dispatch` dùng chung cho các lý do hàm này trả false.
R32 chưa phân biệt được validity của metadata/record session, kết nối
broker phía Root/Manager hoặc mẫu clock cuối. Lượt này không tái hiện
phản hồi `forbidden` của Manager ở R31. Điều kiện A2 chưa đủ để mở B3.
[Bằng chứng terminal R32](../../build/evidence/rl09-vmware-release-proof-20261207/r32-cp2-terminal-evidence.tar).

### Phạm vi chẩn đoán Root broker đã duyệt

Thêm mã lý do hữu hạn tại các điểm trả false trong
`apps/update-agent/root_job_broker.cpp`. Ghi riêng kết quả kiểm lease,
metadata/record session, probe socket/poll, proof callback và clock cuối.
Đo thời gian còn lại ở cả issuer và requester để xác minh giả thuyết
requester tự đóng sớm. Chỉ ghi phase, mã lỗi, cờ và thời gian. Giữ thứ tự
kiểm tra, deadline gốc, khả năng revoke, giao thức, schema và quyền ghi.
Native bổ sung vào bộ test Root broker hiện có các ca socket đóng,
lease hết hạn, session bị thu hồi và clock/window hết ngay trước submit.
Chứng minh số lệnh ghi vẫn bằng 0 ở các ca từ chối. Kiểm native trước
khi chạy thêm lượt QEMU.

### R33 triển khai và CP1

Root broker ghi mã pha cố định cho kiểm tra scope, connection trước và
sau proof, chính proof và lần kiểm cửa sổ cuối. Monitor ở hai đầu ghi
lý do lease dừng, mẫu monotonic của guest, thời gian lease còn lại và
kết quả poll. Log của lệnh nhả source có giới hạn 32 dòng mỗi tiến trình.
Thứ tự kiểm tra, wire, deadline gốc, revoke và quyền ghi giữ nguyên.

Native trên Ubuntu VMware đạt 54 kiểm thử publication/broker và 10 kiểm
thử Manager qua IPC. Ca requester mất socket, hết lease và bị hủy được
phân biệt và mất quyền ghi. Regression dùng tài nguyên publisher thật
để xác nhận đóng record store làm lease Root mất hiệu lực, với metadata
vẫn nguyên. Cổng proof cuối có thiết bị NOR thực thuộc lượt QEMU.

Ba Root helper và Manager ARM64 tái tạo đúng binary R32 trước relink.
Sau thay đúng archive Root broker, 23 đầu vào repo của broker khớp native,
reader note giữ nguyên và các file package khác không đổi. CP2 chỉ chạy
startup, B1 và A2 để đo release. Chỉ mở B3 sau A2 đạt và kiểm ngoại tuyến.
Cold reopen và rollback của R32 vẫn giữ evidence riêng.
[Bằng chứng CP1 R33](../../build/evidence/rl09-vmware-release-proof-20261207/r33-cp1-evidence.tar).

### R33 CP2 xác nhận lease requester hết sớm

B1 đạt xác nhận, nhả source và đọc lại dịch vụ. A2 cài, kích hoạt và có
receipt khớp NOR cùng last-good. Root đã gửi đúng một yêu cầu nhả source
(`submitted=1`). Manager trả `submit_refused` và ghi `lease_expired`,
lease phía Manager đã hết 5.564 µs. Root ghi `manager_rejected` khi
lease phía mình còn 178.837 µs. Lease phía requester đang lấy thời điểm
gửi challenge cộng thời lượng mà issuer tính ngay trước khi trả reply.
Phần xác minh trước reply đã tiêu vào khoảng giao nhau của hai deadline.
R33 xác nhận lý do thật của lần từ chối này, độc lập với deadline xác
nhận NOR. Ngoại tuyến thấy registry rev8 còn hold, chưa có release.
B3 chưa khởi động.
[Bằng chứng CP2 R33](../../build/evidence/rl09-vmware-release-proof-20261207/r33-cp2-terminal-evidence.tar).

### R34 chuyển xác minh nhả source vào preflight

- Giữ deadline issuer gốc do `writer_deadline` tính từ operation, boot
  và pair. Với đường release đã nhận preflight xác thực, chuẩn bị và xác
  minh metadata, reader/pair, release proof và records dưới deadline này
  trước khi báo Manager bắt đầu challenge. Sau challenge vẫn xác thực
  đủ peer credential/scope/nonce, kiểm metadata/session/window còn live,
  chỉ trả phần thời gian còn lại và yêu cầu attachment đúng challenge.
- Giữ kiểm proof và physical inputs đầy đủ ngay trước dispatch, gồm
  source/reader/reset, boot/pair, selected records và NOR. Lease mất hiệu
  lực, reset/stop hoặc storage đổi đều bị chặn. Giữ nguyên công thức bảo
  thủ phía requester, không thêm retry ghi. Hợp đồng frame, schema, CAS,
  migration, các action khác và release legacy giữ nguyên.
- Phạm vi dự kiến gồm `apps/update-agent/root_job_broker.cpp`, public
  header broker tương ứng, lớp gọi trong `apps/update-agent/config_branch_activation.cpp`
  và header tương ứng nếu cần truyền tùy chọn, `tests/lab/rauc_config_branch_writer.hpp`
  và test `tests/unit/update/config_branch_publication_test.cpp`. Đường
  mặc định giữ trình tự legacy. Người dùng đã duyệt phạm vi R34.
- Native kiểm delay trước Ready không ăn ngân sách requester, deadline
  gốc hết trước Ready không cấp lease, sai peer/scope/nonce/attachment,
  revoke và mutation ngay trước dispatch đều cùng không có lệnh ghi.
  Chỉ ký một cohort sau native và parity, rồi chạy startup/B1/A2/B3 tuần
  tự. So biên thời gian ở hai đầu với R33 và đọc lại release/NOR ngoại tuyến.

#### Ranh giới triển khai và tiêu chí đối chiếu

Đường LAB hiện nhận preflight, báo Ready để requester gửi challenge, rồi
mới lấy mẫu boot cuối và gọi issuer. R34 cần đưa Ready vào issuer của nhả
source rolling sau xác minh trên cùng socket đã xác thực preflight. Lấy
mẫu boot kế tiếp và tính `writer_deadline` đúng một lần trước xác minh.
Dùng deadline này xuyên suốt Ready, challenge, reply và attachment. Nếu
hết hạn trước Ready thì kết thúc mà không phát Ready hoặc cấp lease.
Manager đã chờ Ready trước khi lấy mốc tính lease, nên dùng handshake
hiện có và giữ nguyên code requester.

Tại checkpoint native, kiểm bằng sự kiện theo thứ tự trên socket và
deadline của issuer/requester, kèm snapshot registry trước/sau cho ca
thất bại. Bằng chứng R33 cho thấy probe receipt tốn khoảng 37 ms và
Manager hụt 5,6 ms. Sau khi sửa, cần xác minh Manager thực sự nhận lệnh
khi lease còn hiệu lực và ghi durable release đúng operation, bên cạnh
việc thu hẹp độ lệch giữa hai deadline. Không suy kết quả từ handshake
thành công. B3 chỉ được mở khi A2 đủ receipt, release durable và đọc lại
dịch vụ. Rollback R32 vẫn là gate riêng trước khi đóng RL09.

#### Triển khai và CP1

LAB nhả source rolling chọn chế độ `release_ready_pending` sau khi
`accept_root_job_preflight` xác thực Manager. Issuer dùng một deadline
từ `writer_deadline` để xác minh metadata, signed readers, release proof
và records, sau đó gửi Ready rồi chờ challenge và attachment hiện có.
Issuer kiểm lại liveness trước reply. Dispatch giữ nguyên kiểm chứng
proof, owner, socket, clock và NOR. Các lệnh khác và release legacy dùng
thứ tự cũ. Deadline xác nhận 1.000 ms, wire, schema và CAS giữ nguyên.

Native Ubuntu VMware đạt 55 kiểm thử publication/broker, 10 kiểm thử
Manager và 5 kiểm thử tiến trình LAB. Regression kiểm nhánh deferred
Ready đóng kết nối khi thiếu bằng chứng và từ chối dùng với hold source.
ARM64 đối chiếu closure của broker, activation và ba helper với native,
rồi xác minh reader notes và package trước khi ký cohort mới. Tác dụng
đối với biên lease và durable release của A2 cần kết quả CP2.
[Bằng chứng CP1 R34](../../build/evidence/rl09-vmware-release-proof-20261207/r34-cp1-evidence.tar).

#### CP2 xác nhận A2 nhả source

R34 startup, B1 và A2 đạt trên QEMU Ubuntu VMware. A2 boot A, receipt
khớp toàn sector NOR, last-good và service readback đạt. Manager nhận
submit. Khi đóng broker, requester báo còn 164.330 µs và issuer còn
164.626 µs. Kiểm ngoại tuyến xác nhận registry rev9 chứa release đúng
operation và NOR khớp trạng thái sau effect. Bước quota B3 bắt đầu sau
khi target A2 và kiểm ngoại tuyến đều đạt.
[Bằng chứng CP2 R34](../../build/evidence/rl09-vmware-release-proof-20261207/r34-cp2-terminal-evidence.tar).
