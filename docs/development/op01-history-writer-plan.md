# OP01 — đề xuất kho lịch sử độc lập sau OP02

Ngày khảo sát: 08/12/2026. Trạng thái: **kế hoạch đề xuất, chưa duyệt source**.
Không có build/test OP01 trong lượt lập kế hoạch này.

[Bảng dữ liệu v1 để người dùng xem trước](op01-history-data-v1-proposal.md)
đề xuất trường, nhóm point, aggregate và retention/quota. Các giá trị đó chưa
được chốt hoặc triển khai; không coi yêu cầu lập bảng là duyệt schema/source.

Bổ sung yêu cầu nhiều hãng/model: mục7 của bảng v1 tách inventory/role/profile/
point descriptor khỏi sample. History dùng canonical point và cấu trúc chung,
không có bảng/cột theo hãng; unknown descriptor fail closed. Registry point
động/protocol mới phải chốt riêng theo MX02, không mở rộng source OP01.1 ngầm.

Role kind phải hỗ trợ nhiều assignment. Mục7.1 của bảng v1 đề xuất identity
measurement point/scope/group và nguồn chính/dự phòng/cộng không chồng lấn;
history giữ provenance theo binding, không khóa duy nhất theo role. Control
multi-zone, topology authority và đổi wire/legacy map là phạm vi riêng; chỉ
thiết kế ranh giới dữ liệu trong OP01, chưa cấp source mở rộng các phần đó.

Yêu cầu người dùng bổ sung ngày08/12/2026 được ghi tại
[mục8: nhiều đích và lưu khi mất mạng](op01-history-data-v1-proposal.md#8-yêu-cầu-gửi-dữ-liệu-nhiều-đích-và-lưu-khi-mất-mạng):
server hiện tại một gói toàn thiết bị mỗi120s, giữ để gửi lại sau mất mạng;
các SCADA có chu kỳ/format riêng và cũng phải lưu chờ gửi. Mỗi đích có
sequence/cursor, ACK, retry, backlog và quota/retention độc lập; một đích
offline không chặn đích khác. Bản ghi chờ gửi commit bền vững trước trạng
thái queued/gửi; giữ timestamp và nội dung nghiệp vụ qua retry.

History/query/export vẫn thuộc OP01/Manager. Outbox/adapter đa đích và
contract nhận/replay phía server/SCADA thuộc Connector/NB02 và phần giao
thức tương ứng, cần kế hoạch source riêng; không đưa ngầm vào OP01.1 hoặc
đổi archive IEC104 hiện có. Latest-value hay aggregate của gói120s, ACK/dedup,
thời gian giữ offline và cách xử lý full phải chốt trước nghiệm thu. Việc
khảo sát hiện chỉ đọc contract, chưa sửa XLSX/source/schema hoặc chạy test.

Rà soát storage:
[telemetry-storage-proposal](../architecture/telemetry-storage-proposal.md)
đề nghị v1 dùng một history DB với bảng chung/metadata ID, baseline index
theo series/time và keyset export; delivery DB của adapter mới giữ envelope
hoặc protocol record riêng, không trỏ vào history có thể đã prune. IEC104
archive và OP02 journal giữ nguyên. Bố trí rowid/index/retention phải đo
bytes/record, query plan, commit/WAL/export và multi-destination offline
trước khóa DDL. Packing/nén/dedup/time-sharding chỉ mở khi có bằng chứng,
không biến thành prerequisite mới cho OP01.1. Đây vẫn là tài liệu đề xuất;
không cho phép sửa source/schema/test mới ngoài scope được duyệt.

[Phương án vận hành thử v1](../architecture/telemetry-storage-proposal.md#11-phương-án-vận-hành-đề-nghị-cho-đợt-thử-nghiệm-v1)
dùng một snapshot RAM theo thiết bị, history 1 phút cho các điểm cần xuất
file, raw bật có thời hạn khi chẩn đoán và outbox độc lập theo đích. Benchmark
OP01 so sánh giữ 7 và 30 ngày ở tải 50 inverter với 3 chuỗi định kỳ, rồi tăng
dần số chuỗi và số thiết bị. Kiểm truy vấn/xuất theo một thiết bị đồng thời với
writer và prune. Đo số byte/dòng thực, WAL, độ trễ, CPU/RSS và khoảng lưu thực.
Bài thử NB02 riêng dùng 5.040 gói server cho 7 ngày mất mạng và một đích SCADA
có chu kỳ khác. Kiểm restart và tốc độ gửi bù khi gói mới tiếp tục phát sinh.

[Đặc tả bảng ghi v1](../architecture/telemetry-record-schema-proposal.md)
chi tiết khóa/giá trị và ví dụ cho history lẫn delivery. OP01.1 dùng các
trường history để thiết kế fixture. Delivery là phần đối chiếu cho NB02.

## Căn cứ và lựa chọn

[Roadmap mục 11](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) giữ OP01 mở:
history writer, aggregate, retention; nghiệm thu benchmark storage, quota/full
disk và reboot. Mục 8.2/19.3 quy định Manager sở hữu history, SQLite WAL, một
writer, tách ngân sách config/history/outbox/log và không chặn control loop.

Source hiện có `DeviceSnapshot` immutable mang PointId/quality/binding/sequence
và TimeOwner có phép chiếu UTC trusted. Chưa tìm thấy component history tổng
quát dưới `libs/`. Kho `EvnArchiveStore` trong IEC104 phục vụ replay của
Connector, có identity/cursor/lineage riêng; không dùng DB đó làm kho OP01.
EventJournal OP02 là nhật ký sự kiện, không phải kho telemetry nhiều point.

| Ưu tiên | Hạng mục | Khả năng độc lập và đầu ra |
| --- | --- | --- |
| 1 | OP01.1 — lõi history | Component/fixture native mới, không cần OTA hoặc Web; là nền cho lịch sử UI và phân tích |
| 2 | MX02 — spike profile package chỉ đọc | Có loader/profile/golden để khảo sát; có thể chốt schema/PoC/estimate mà không đợi phần cứng hoặc Web |
| 3 | MX05 — lõi alarm lifecycle | Tái dùng OP02; engine độc lập được, nhưng toàn story full-stack còn API/UI/role acknowledge cần điều phối PL10 |

OP03 backup/restore chạm ConfigOwner/recovery đang giao với RL09. OP04/OP05
chạm account/HTTPS/UI của PL10. NB02 cần chốt contract MQTT ACK/identity và
reconnect riêng. Không ưu tiên các vùng đó trong đợt độc lập đầu tiên.

## Đợt đề nghị duyệt: OP01.1 component và native fixture

Mục tiêu: ghi và đọc lại telemetry có quality/identity, writer và truy vấn
có giới hạn; đo storage và kiểm recovery bằng dữ liệu tổng hợp. Kết quả đợt
này là **component history đạt**, chưa gạch toàn ID OP01 hoặc nhận là đã nối
luồng Runtime → Manager thật.

File/component dự kiến mới:

- `libs/history/CMakeLists.txt`, `README.md`.
- `libs/history/include/sbk_edge/history/history_store.hpp` và
  `history_types.hpp`; implementation dưới `libs/history/src/`.
- `libs/history/tests/`: unit/golden, fixture process writer/reopen và
  benchmark tổng hợp; dùng output directory riêng.
- Tài liệu kỹ thuật `docs/development/op01-history.md` khi triển khai và
  checkpoint riêng trong SESSION.

Đợt này không sửa Manager entrypoint/ConfigOwner, IPC wire, Runtime producer,
Web, schema OTA, DB IEC104, DB event OP02, root CMake/test runner hoặc dependency
lock. CMake component chạy standalone theo convention của observability;
SQLite lấy đúng source/version/hash đã khóa. Trước tích hợp process chung phải
chốt một SQLite target/ABI, không link hai amalgamation hoặc kéo dependency
ngược từ history vào IEC104.

### CP0 — contract trước implementation

Rà và dùng lại phần phù hợp từ [EventJournal OP02](../../libs/observability/README.md#eventjournal):
SQLite đã khóa, mẫu ghi theo giao dịch, quy tắc đối soát sau lỗi commit và
fixture đầy dung lượng/mở lại trên Ubuntu VMware. OP02 đọc theo sequence
sự kiện, giữ theo số dòng và dùng một connection độc quyền. OP01.1 cần
kiểm riêng truy vấn theo thiết bị và khoảng thời gian, đọc đồng thời với
writer, tổng hợp theo cửa sổ và retention theo độ phân giải. Phạm vi triển
khai OP01.1 tập trung vào các yêu cầu này, giữ nguyên journal và schema OP02.

Chốt DTO typed và các trần hữu hạn: point/batch, queue, page query, retention,
DB pages, budget writer/stop. Binding chứa Runtime epoch/device ID/config
revision/identity generation; identity sample và duplicate/conflict policy
phải giữ nguyên dữ liệu đã commit. Không ghi raw config, credential hay payload
tự do. Chốt đồng hồ gốc và ánh xạ UTC tại observation, không dùng giờ lúc flush
để sửa timestamp. Thiếu UTC trusted báo unavailable/drop có số đếm rõ.

Schema DB history v1 mới, độc lập các DB hiện hành; version tương lai hoặc
identity không phù hợp bị từ chối, không tự migration/format. DB này chưa được
đưa vào OTA/reset production ở đợt component.

### CP1a — writer, read và reopen

Một writer owner, SQLite WAL, append batch nguyên tử, phân trang có cursor
ổn định và bound. Giữ value rỗng cùng quality cho mẫu invalid/stale; không đổi
thành zero/GOOD. Ghi lỗi phải có receipt/status xác định; commit chưa rõ phải
đóng/reopen/đối soát trước retry, không âm thầm replay.

Fixture kiểm round-trip, duplicate/conflict, sai identity/version/time/value,
input quá giới hạn, query pagination và process kill/reopen ở transaction.
Đây là crash process trên host, không phải power-cut eMMC.

### CP1b — aggregate, retention và benchmark

Aggregate cửa sổ UTC cố định cho một tập point được chọn: count/min/max/average
cùng valid count và gap/quality. Không trung bình hóa counter điện năng thành
power hoặc coi khoảng mất dữ liệu là zero. Counter/reset/rollover phải có
policy tường minh; demand/billing ledger nâng cao thuộc MX09.

Kiểm boundary cửa sổ, UTC discontinuity, dữ liệu thiếu/lặp/đến muộn, đổi binding,
retention và checkpoint. Benchmark workload synthetic tăng dần, gồm mốc tham
chiếu 3.000 point/s của mục 8.2; ghi tốc độ thực, latency, queue/drop, DB/WAL
bytes, CPU/RSS và số byte/sample. Mốc tải không tự là cam kết capacity.

Page cap hoặc `journal_size_limit` không được gọi là hard quota tổng. CP1 kiểm
SQLite capacity và đường lỗi write/busy an toàn; hard quota DB/WAL/SHM thực nằm
ở đợt tích hợp tiếp theo. Build/test component trực tiếp trên Linux host với
cache riêng, không QEMU ở đợt này.

## Các đợt tiếp theo, chưa nằm trong phạm vi source OP01.1

1. OP01.2: owner worker/mailbox trong vùng mới `apps/manager/history/`, native
   process fixture cấp snapshot/UTC đúng contract. Kiểm backpressure, stop,
   writer chậm/full disk mà config/control vẫn giữ kết quả đúng. Chốt schema
   reader/writer, reset và retention contract trước nối service thật.
2. OP01.3: nối nguồn Runtime → Manager hiện có sau khảo sát khả năng cung cấp
   telemetry; thiếu contract phải trình riêng, không tự mở IPC wire. Serialize
   hunk CMake/entrypoint và persistence participant với owner RL09 khi cần.
   Kiểm ext4 quota riêng, reboot/recovery, source identity và preservation.
3. Nghiệm thu: gom strict Release, ASan/UBSan memory/lifetime và TSan
   queue/stop theo testing-checkpoints, tái dùng Clang19 tool root OP02 nhưng
   build cache history riêng. ARM userspace/cross-build trước; full-system chỉ
   khi có slot, image riêng và đúng profile. Board/HIL ghi riêng.

Đóng OP01 toàn ID chỉ khi writer/aggregate/retention, benchmark, full quota,
reboot và luồng tích hợp đã có bằng chứng đúng scope; fixture không thay luồng
live. Phần độc lập OP01.1 không cần kết quả RL09/PL10, còn hunk tích hợp và
tài nguyên VM/QEMU phải điều phối. Không mở đồng thời nhiều biến thể build
nặng khi VM bận; không dùng mirror/cache/image của hai workstream đó.

## Ưu tiên sau RL10 LAB và kế hoạch Ubuntu VMware

Ngày 10/12/2026, đề xuất chọn **OP01.1** là đợt lập trình kế tiếp. OP02 đã
đóng và đề xuất telemetry v1 có đủ ví dụ để xây fixture history độc lập.
RL10 LAB đã chốt. Backend phát hành và board để sau theo yêu cầu. Dùng lại
bằng chứng RL10 khi rà các tiêu chí LAB liên quan của RL06–RL08. PL10 đang
tạm dừng theo [checkpoint HTTPS](pl10-https-pause.md). NB02 là đợt sau
khi đã chốt nhận dạng gói, ACK và gửi bù theo từng đích.

Phạm vi trình duyệt là component độc lập và test trong `libs/history/`
cùng tài liệu kỹ thuật của OP01. Dùng SQLite cho DB history v1 riêng,
version chưa hỗ trợ phải được từ chối khi mở. Các DB hiện hữu không có
migration trong đợt này. Các target `sbk-edge-device-snapshot-tests` và
`sbk-edge-time-owner-tests` là điểm đối chiếu khi chốt nguồn dữ liệu.

| Checkpoint | Chạy trên Ubuntu VMware | Đầu ra cần để qua mốc |
| --- | --- | --- |
| CP0 — Khóa contract và fixture | Đối chiếu `DeviceSnapshot`, TimeOwner và đề xuất telemetry v1. Chốt khóa thiết bị/chuỗi theo binding, UTC tại lúc quan sát, cursor, giới hạn batch/truy vấn, policy retention và SQLite đã khóa. Dùng fixture có dữ liệu đúng, thiếu, stale, lặp và đến muộn. | Có bộ dữ liệu nhỏ với kết quả kỳ vọng độc lập. Nêu rõ cách xử lý UTC không tin cậy, reset counter và đổi revision hoặc thay thiết bị. |
| CP1 — Writer, aggregate, retention và phục hồi | Gom một build Debug native cho nhóm history rồi chạy unit và process. Thử commit, pagination, writer bận, lỗi ghi khi chạm giới hạn SQLite và dừng tiến trình trước/sau commit. Mở lại DB, đọc song song lúc ghi và prune. Đo bằng Release cho profile 50 inverter, ba chuỗi mỗi thiết bị với 7 ngày dữ liệu tổng hợp. Khi ca cơ sở đạt, đo 30 ngày và chạy 3.000 point/s như bài đo tải riêng. | Khớp khóa, thứ tự, quality và dữ liệu đã commit sau reopen. Gửi lặp không tạo thêm dòng, lỗi ghi không làm mất batch đã commit, cursor đọc đúng qua các trang, prune giữ đúng phạm vi. Lưu thông lượng, p95 đọc/ghi, CPU/RSS, số byte/dòng, DB/WAL và số mẫu bị từ chối hoặc bỏ. |
| CP2 — Tích hợp OP01.2/OP01.3, phạm vi sau | Nối nguồn Runtime → Manager và worker của Manager. Thử ext4 riêng với quota tổng DB/WAL/SHM, writer chậm, restart và ảnh hưởng tới config/control. Sau native đạt, dùng một lượt QEMU ARM64 256 MiB để đo và xác minh đọc lại sau reboot khi cần nghiệm thu ảnh tích hợp. | Đọc lại history thật sau restart/reboot, ghi nhận lỗi đầy ổ và backpressure theo contract, kiểm config/control không bị history chặn. Đây mới là mốc xét đóng toàn ID OP01. |

Với ba chuỗi định kỳ và một dòng tổng hợp mỗi chuỗi mỗi phút, fixture
50 inverter có khoảng 1,512 triệu dòng trong 7 ngày và 6,48 triệu dòng
trong 30 ngày. Ca 3.000 point/s là tải tham chiếu riêng, ghi kết quả đo
và điểm bắt đầu quá tải.

Mỗi checkpoint lưu lệnh, phiên bản toolchain/SQLite, nguồn và SHA-256 fixture,
log kiểm thử, kết quả đo và lý do nếu có ca chưa chạy. Sau khi xác minh
bằng chứng và tiến trình đã kết thúc, dọn DB/WAL tạm, output benchmark bỏ
dở và bản sao thử nghiệm. Giữ cache incremental và bằng chứng nghiệm thu.
Kế hoạch này đang chờ duyệt để triển khai OP01.1.

## Phạm vi OP01.1 đề xuất sau rà soát

Triển khai một luồng để chốt thiết kế trên Ubuntu VMware: fixture cấp mẫu
theo contract `DeviceSnapshot` và UTC tin cậy, bộ tổng hợp đóng cửa sổ mỗi
phút, một writer ghi SQLite `history.db`, reader đọc theo thiết bị và
khoảng thời gian khi writer đang chạy. Runtime vẫn giữ snapshot mới nhất
trong RAM. Manager sẽ sở hữu DB history khi tích hợp CP2. OP02 giữ
`op02_event`, chính sách cảnh báo và đường xuất chẩn đoán hiện có.

Dùng SQLite đã khóa và quy tắc giao dịch theo lô, đối soát khi kết quả
commit chưa rõ, kiểm hồi phục và bố trí fixture ext4 từ OP02. Rà phần mã
dùng chung trong CP0 trước khi chọn điểm tái sử dụng. `EventJournal` đọc
theo sequence, giữ theo số sự kiện và mở một connection độc quyền. History
cần truy vấn theo thời gian với writer hoạt động, transaction của reader
hữu hạn để WAL còn thu gọn được và cửa sổ đã chốt có khóa riêng. CP1 dùng
build standalone, CP2 mới chốt một SQLite target/ABI trong Manager.

### Bảng lõi đã chốt cho đợt đầu

| Bảng | Dữ liệu tối thiểu và vai trò |
| --- | --- |
| `store_meta` | Định danh kho/site, phiên bản schema, tiến độ đã commit đủ để mở lại và đọc lại đúng kho. |
| `series` | ID thiết bị, thế hệ thiết bị vật lý, mã thông số, kênh, đơn vị và phiên bản định nghĩa. Dùng một bộ bảng cho các thiết bị. |
| `series_segments` | Đoạn chuỗi gắn với binding, profile và epoch có hiệu lực. Giữ thông tin cần để phân biệt hai nguồn hoặc công tơ trước/sau khi reset. |
| `aggregate_1m` | Khóa duy nhất theo chuỗi, đoạn và cửa sổ UTC. Lưu thống kê và thời lượng hợp lệ theo kiểu điểm đo. Truy vấn theo chuỗi và thời gian, dùng cursor ổn định. |
| `history_gaps` | Khoảng thiếu biết được theo kho, thiết bị hoặc chuỗi, cùng nguyên nhân và số đếm khi có. Gộp theo lần gián đoạn để giới hạn số dòng. |

Đây là phần triển khai đầu của mô hình bảng v1. Giữ đủ định danh và đơn vị
để diễn giải dữ liệu sau khi thay thiết bị hoặc đổi profile. DDL, chỉ mục và
cách biểu diễn cursor chốt ở CP0 trước khi viết source. Tách `device_versions`
và `point_descriptors`, lưu raw để chẩn đoán, tổng hợp 15 phút/ngày và bảng
chuyển trạng thái riêng theo nhu cầu các đợt sau. Số liệu phút ghi theo batch
trong một giao dịch, giữ SQLite WAL và đo tổng DB/WAL/SHM. Retention dọn
từng lô nhỏ và tái dùng page. Chỉ cân nhắc nén hoặc chia file sau khi phép
đo xác định được điểm nghẽn cụ thể.

[Thiết kế lưu và lấy telemetry v1](../architecture/telemetry-record-schema-proposal.md)
chốt luồng lấy dữ liệu thiết bị và bộ bảng của History/Delivery. OP01.1 dùng
phần History với fixture theo contract `DeviceSnapshot`. Việc nối feed
Runtime nằm ở CP2. Bảng và contract gửi lại của Delivery thuộc NB02.

### Quy tắc dữ liệu và kiểm thử

- **Công suất và nhiệt độ.** Tính trung bình có trọng số thời gian, giữ
  min/max/last và độ phủ. Một khoảng mẫu chỉ được tính khi chất lượng và
  tuổi mẫu hợp lệ. Giá trị chưa biết để trống, số 0 đo hợp lệ giữ nguyên.
- **Công tơ điện năng.** Delta chỉ tính trên các cặp mẫu liên tục cùng
  công tơ. Đổi thiết bị, reset hoặc qua biên phút mà thiếu căn cứ phân bổ
  thì giữ cờ gián đoạn. Tránh suy sản lượng từ dữ liệu khuyết.
- **Chốt cửa sổ và restart.** Dùng UTC hợp lệ tại lúc quan sát và mốc
  nguồn để loại quan sát lặp. CP0 chốt thời hạn nhận mẫu muộn. Sau khi cửa
  sổ đóng, mẫu đến muộn ngoài hạn có số đếm, cửa sổ đã commit giữ nguyên.
  Ghi lặp cùng khóa và nội dung trả kết quả đã có. Cùng khóa khác nội dung
  trả conflict. Nếu tiến trình dừng trước commit, phần mẫu còn trong RAM
  có thể mất; khi có mốc thời gian đối chiếu được thì ghi khoảng thiếu.
- **Bài đo theo thứ tự.** Chạy fixture nhỏ đủ ca logic trước. Dùng thời
  gian mô phỏng để sinh 7 ngày cho 50 inverter × 3 chuỗi, khoảng 1.512.000
  dòng trong điều kiện đủ mẫu và không đổi đoạn. Đọc lịch sử một thiết bị
  đồng thời với ghi và retention. Đo p95 đọc/ghi, peak WAL, RSS, tổng dung
  lượng và số mẫu bị từ chối. Tăng lên 30 ngày và chạy tải đầu vào 3.000
  point/s sau ca cơ sở. Quota sản phẩm cần chốt từ số đo, giới hạn đĩa và
  yêu cầu retention thực. CP2 kiểm hết chỗ trên ext4 và đọc sau reboot.

Phạm vi đã duyệt gồm CP0 và CP1 trong `libs/history/`, fixture/benchmark
của component, schema `storage.json` của Manager và tài liệu tương ứng.
CP2 nối writer vào Manager, bổ sung trạng thái
đọc qua OP02, NB02, backend phát hành và board là các phạm vi sau.

## Phương án điều phối OP01 và OP02 trong cùng chat

Hợp đồng CP1 và chính sách `storage.json` của Manager nằm ở
[OP01.1 · History SQLite và cấu hình volume](op01-history-storage.md).

Người dùng duyệt điều phối cả hai hạng mục trong chat **OP02 - Gói chẩn
đoán chỉ đọc trên host**. Chat này giữ kế hoạch, quyết định phạm vi và
báo cáo checkpoint của cả hai ID. Mỗi ID có trạng thái, tiêu chí nghiệm
thu và bằng chứng riêng. OP01.1 đã được duyệt triển khai và kiểm trên
VMware.

| ID | Trạng thái và trách nhiệm |
| --- | --- |
| OP01 | ID đang mở. Manager sở hữu SQLite history, tổng hợp và retention của lịch sử đo đạc. Đợt đầu là component native trong `libs/history/`. Dùng [đề xuất bảng telemetry v1](../architecture/telemetry-record-schema-proposal.md) làm đầu vào để chốt fixture. |
| OP02 | Baseline backend đã đóng theo [checkpoint OP02](../../SESSION.md#op02-đóng-backend-baseline-sau-gate-tsan-08122026). Journal, cảnh báo và [gói chẩn đoán chỉ đọc](../../tools/diagnostics/README.md) tiếp tục dùng bằng chứng đã có. Với phần bổ sung sau này, kiểm lại theo ranh giới bị thay đổi và ghi kết quả dưới OP02. |

Thứ tự thực hiện:

1. **OP01.1, CP0–CP1.** Chốt contract/schema thử và dữ liệu đối chứng,
   rồi thực hiện writer, truy vấn phân trang, tổng hợp, retention và
   phục hồi. Chạy native trên Ubuntu VMware, gom build theo checkpoint.
   Chốt component khi đọc lại đúng dữ liệu đã commit, không nhân bản khi
   gửi lại và ghi được kết quả benchmark 7/30 ngày cho 50 inverter.
2. **OP01.2/OP01.3, CP2 sau.** Tích hợp Runtime → Manager, thử quota
   tổng DB/WAL/SHM trên ext4 riêng, writer chậm, restart và đọc lại sau
   reboot. Đo ảnh hưởng tới config/control trước khi xét đóng toàn OP01.
   Dùng QEMU ARM64 256 MiB ở checkpoint nghiệm thu ảnh tích hợp sau native.
3. **Chẩn đoán bổ sung qua OP02 nếu cần.** Trình phạm vi nhỏ cho các mã
   trạng thái và số đếm của history, ví dụ lỗi ghi, quota hoặc số mẫu bị
   bỏ. Owner history xuất trạng thái đã kiểm kiểu cho OP02 đọc. Kho
   history và journal giữ riêng. Test chỉ đọc, lọc dữ liệu nhạy cảm, giới
   hạn tốc độ sự kiện, và xác minh writer history vẫn chạy đúng. Khi cả
   hai cùng link vào Manager, chốt một SQLite target/ABI và kiểm lại
   lifecycle và stop của tiến trình chung.

Dùng build/cache riêng cho CP1 history và chạy đối chứng OP02 theo phạm
vi thực sự bị ảnh hưởng, hoặc dùng lại bằng chứng khi input còn khớp. Sau
mỗi checkpoint, ghi `SESSION.md` theo ID, lưu log/manifest/SHA-256 rồi dọn
file tạm. NB02, backend phát hành và board nằm ở các đợt sau.

## Checkpoint và tương thích

Sau mỗi checkpoint: pin source/flags/input, lưu report/hash rồi dọn DB/WAL/SHM,
scratch/transfer bỏ dở đúng vùng history, giữ cache incremental còn dùng. CP0
chỉ incremental/test trực tiếp, CP1 kiểm component; không lặp full matrix sau
mỗi sửa nhỏ. Không thay hành vi mặc định, schema config/OTA/wire hay artifact
RL09/PL10. Trước mở đợt tích hợp phải trình exact file/hunk và migration/reset
policy còn thiếu; không tự suy kế hoạch này là source đã được duyệt.
