# Cấu trúc lưu telemetry và gửi lại nhiều đích — đề xuất

Ngày08/12/2026. Trạng thái: **đề xuất kiến trúc sau rà soát, chưa có DDL,
implementation hoặc benchmark**. Tên file/bảng/index dưới đây là tên logic
dự kiến, không phải schema đang chạy. Không sửa SQLite dependency, archive
IEC104, journal OP02, wire hoặc cấu hình deployment trong lượt này.

## 1. Kết luận thiết kế

Giữ một cấu trúc số đo chung cho mọi loại thiết bị, nhưng tách kho phục vụ
truy vấn khỏi kho bảo đảm chuyển giao. Live snapshot nằm ở Runtime; history
và outbox có owner, transaction, quota và retention riêng. Không tái tạo gói
chờ gửi từ history có thể đã downsample/prune hoặc đổi metadata/profile.

| Lớp | Owner | Dạng dữ liệu và mục đích |
| --- | --- | --- |
| Live | Runtime | Immutable snapshot trong RAM, source binding/sequence/time/quality; dùng cho hiển thị hiện tại và admission của consumer |
| History, dự kiến `history.db` | Manager | Số đo chuẩn hóa, metadata truy vết, tổng hợp; dùng chung bảng giữa inverter/meter/pin/nước nóng/đèn |
| Delivery, dự kiến `delivery.db` cho adapter mới | Connector | Gói hoặc record chuyển giao bất biến, hàng đợi/progress theo đích; gửi lại đúng nội dung nghiệp vụ |
| Archive giao thức đã có | Connector/adapter tương ứng | IEC104 giữ kho/cursor/format riêng; không ép vào MQTT queue hoặc đổi DB đang có |
| Event OP02 và config | Owner hiện tại | Giữ journal riêng; cấu hình gốc tiếp tục là file transactional của Manager |

Một server nhận một gói toàn thiết bị mỗi120s; SCADA khác có cadence, field
selection và format riêng. Cadence gửi không xác định cadence history, cũng
không tự có nghĩa là average120s. Nguồn dữ liệu chung không có nghĩa các
đích dùng chung cursor/ACK. Không tạo DB/table theo từng thiết bị/hãng.

### 1.1. Phương án vận hành đề nghị cho đợt thử nghiệm v1

| Nhu cầu | Mặc định đề nghị | Điều chỉnh theo công trình |
| --- | --- | --- |
| Xem realtime | Một snapshot mới nhất trong RAM theo `device_id`. Với 50 inverter có 50 mục trạng thái inverter. Mỗi thông số giữ thời điểm đo và quality. | Runtime cập nhật theo nhịp đọc đã cấu hình. Sau khi gateway khởi động lại, hiển thị chờ mẫu mới, sau đó kiểm tuổi theo TTL. |
| Gửi server hiện tại | Đóng một gói SolarBK toàn bộ thiết bị mỗi 120 giây. Lưu một record outbox đã commit trước khi gửi. | Giữ nội dung, ID và thời gian gốc qua retry. Xác minh cách server hiện tại lấy giá trị và xác nhận gói theo contract. |
| Gửi SCADA khác | Mỗi đích dùng tập điểm, nhịp và format riêng. Lưu record của mỗi kỳ vào kho bền vững của adapter. | Quota, ACK, thứ tự và tốc độ gửi bù riêng. Kênh nhận lịch sử phụ thuộc giao thức và khả năng phía nhận. |
| Xuất lịch sử trên gateway | Bật history cho nhóm điểm cần xem. Ví dụ mỗi inverter có công suất AC tổng, điện năng phát tích lũy và nhiệt độ nội bộ nếu profile đã xác minh. Lỗi và trạng thái ghi khi đổi. | Giữ bản tổng hợp 1 phút trong 7 ngày cho đợt thử nghiệm. Các tầng 15 phút và ngày có mục tiêu 180 và 730 ngày, phụ thuộc kết quả đo và quota. |
| Chẩn đoán chi tiết | Raw và chi tiết MPPT tắt mặc định trong cấu hình thử nghiệm. | Có thể bật theo thiết bị/kênh, giới hạn thời gian, số chuỗi và dung lượng riêng. |

Runtime vẫn đọc thiết bị theo nhu cầu điều khiển và hiển thị. History tổng hợp
các mẫu quan sát hợp lệ theo cửa sổ rồi ghi kết quả theo batch. Phần công suất
giữ min/max và trung bình theo thời gian có dữ liệu. Sản lượng lấy từ delta hợp
lệ của counter khi đủ căn cứ, có cờ reset/gap. Luồng cấp mẫu cho phép tổng hợp
phải chứng minh độ phủ. Nếu chỉ quan sát được snapshot mới nhất ở mỗi lần đọc,
min/max mô tả các mẫu thực sự quan sát được.

Với 50 inverter và 3 chuỗi định kỳ, tầng 1 phút tạo khoảng 216.000 dòng mỗi
ngày theo giả định một dòng mỗi chuỗi mỗi cửa sổ, tương đương 1.512.000 dòng trong 7
ngày hoặc 6.480.000 dòng trong 30 ngày. Kịch bản 30 ngày vẫn cần đo để biết
chi phí khi nâng thời gian lưu chi tiết. Các số này chỉ tính tầng 1 phút,
chưa tính tách segment trong một cửa sổ, trạng thái, tầng tổng hợp khác, index
hay kích thước SQLite trên đĩa. Toàn bộ thông số được yêu cầu trong gói gửi vẫn
theo contract đích, kể cả các thông số ngoài danh sách history.

Mỗi ngân sách lưu cần đo riêng. Server tạo 720 gói mỗi ngày, tương đương
5.040 gói trong bài thử 7 ngày offline. Bài thử phải đo kích thước gói thực,
tốc độ gửi bù đồng thời với gói mới và dung lượng DB/WAL/SHM. Chọn thời gian
giữ offline của từng đích theo yêu cầu công trình sau khi đo. Dành dung lượng
cho queue đã commit và cho các thao tác ACK/dọn queue. Hiển thị dung lượng,
tuổi backlog, gói hết hạn và khoảng mất dữ liệu khi chạm giới hạn.

Khi mất mạng, gateway đang chạy vẫn tạo gói theo lịch và giữ lịch sử cục bộ.
Sau khi có mạng, mỗi đích gửi bù các gói chưa được xác nhận theo contract của
đích đó. Nếu gặp khoảng thời gian gateway tắt hoặc nguồn đo thiếu, giữ dấu
hiệu khoảng trống và quality gốc. Tải CSV theo thiết bị đọc từ bảng history
chung bằng chỉ mục thời gian và chuỗi, kèm độ phân giải và khoảng dữ liệu còn
giữ. Công trình tra cứu hoàn toàn trên server có thể tắt history cục bộ.

Xem [đặc tả từng bảng ghi và ví dụ giá trị](telemetry-record-schema-proposal.md)
để đối chiếu khóa, cột, thời điểm ghi, retention và các trường hợp mở rộng.

## 2. Căn cứ từ source

- [Roadmap8.2/19.3](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) quy định
  SQLite WAL, owner riêng history/outbox, quota và writer ngoài control loop.
- [DeviceSnapshot](device-snapshot.md) giữ immutable identity/time/quality;
  sample lỗi không được biến thành0 hoặc GOOD.
- [EventJournal OP02](../../libs/observability/README.md) đã có commit receipt,
  version, bounded writer và `commit_unknown`; không dùng DB event để chứa
  telemetry hoặc lấy locking mode exclusive của fixture làm mặc định history.
- [IEC104 archive/replay](iec104-northbound.md#replay-và-cursor-iec1044c) có
  kho và cursor theo ACK APCI riêng. Capture lab còn RAM batch trước flush,
  không chứng minh mỗi capture đã bền vững hoặc bảo đảm nhiều đích.
- Đã đọc source tham chiếu `D:\NamNN\aster_v2`:
  `components/edge_cloud/mqtt_publish_envelope.hpp` định nghĩa MPE1 chứa
  topic/QoS/retain, gateway/cloud identity, packet UUID, timestamp và exact
  JSON payload. Header giới hạn JSON100KiB; comment kích thước fleet là
  evidence tham chiếu của project đó, không phải phép đo của lượt này.
  `cloud_telemetry.cpp::publish_captured` hiện publish online trước, lưu
  envelope khi không nhận ACK; `replay_oldest` publish payload gốc rồi mới
  checkpoint. `edge_history/mqtt_outbox_storage.cpp` lưu file ngày `.MQO`
  cùng index/ACK trên SD. Không bê format file, SDK ESP hoặc code I/O đó vào
  Linux; giữ contract nội dung/identity sau khi backend xác nhận.

Đây là khảo sát source, không chạy Aster/native/QEMU/board trong lượt này.
Không suy sự tồn tại file source thành nghiệm thu đầy đủ online/offline.

## 3. History: gọn metadata, dễ truy vấn

Đề xuất v1 bắt đầu bằng một DB history cho một site/store generation. Các
thiết bị dùng chung tập bảng; metadata và chuỗi dài chỉ lưu khi thay đổi.

| Bảng logic | Trường/chức năng chính |
| --- | --- |
| `store_meta` | Version, store/site identity, generation, sequence đã cấp và trạng thái retention; không tự adopt kho khác site |
| `device_versions` | Projection allowlist của device identity/generation, vendor/model/firmware, effective boundary và tombstone; không là owner cấu hình thứ hai |
| `point_descriptors` | Point key/ID, version, unit, kind/precision, sign và instance contract; không thay semantic đã phát hành |
| `series` | ID số nội bộ ánh xạ device identity + descriptor version + instance/channel; không lặp tên thiết bị/field/unit trên từng mẫu |
| `series_segments` | Context của series: binding, Runtime/time epoch, revision/profile/policy; không ghép dữ liệu khác semantic hoặc counter baseline |
| `raw_samples` | Record sequence, series/segment, observation UTC, source observation identity, sample-time/age khi có, value có kiểu và quality |
| `aggregate_1m`, `aggregate_15m`, `aggregate_day` | Cửa sổ, series/segment, kind và thống kê theo rule; gauge weighted sum/valid duration, counter delta/reset status, state duration/unknown; không average enum/counter |
| `quality_changes` | Chuyển quality/state telemetry đã chọn, bounded theo policy; không tạo alarm lifecycle thứ hai |

Trong mẫu nóng chỉ giữ ID số, timestamp, value và flags/context references
cần thiết. Không lặp JSON toàn fleet, vendor/model, chuỗi unit, profile hash
hoặc tên role trên từng point. Không mở bảng/cột mới khi thêm một inverter
cùng model. Đổi tên thiết bị không làm mất ID hoặc tạo lại mọi sample;
thay thiết bị vật lý/profile semantic tạo identity/series segment phù hợp.
Metadata còn được record tham chiếu không bị xóa chỉ vì device đã tombstone.

Kiểu numeric phải giữ precision thực sự có ở nguồn. Snapshot hiện dùng
double, không phục hồi được các bit đã mất. DDL cần chốt discriminator và
cột/encoding cho f64/i64/u64/code/bitmask: SQLite signed INTEGER không được
coi là toàn miền u64, còn REAL không được dùng để làm tròn counter lớn.
Nếu nguồn/DTO chưa hỗ trợ kiểu chính xác thì báo unsupported/invalid, không
tự mở rộng domain/wire. Quality lỗi giữ NULL; không dùng0 thay unavailable.

### 3.1. Index dự kiến

| Mục đích | Index/khóa ứng viên |
| --- | --- |
| Lấy các chuỗi của một thiết bị | `series(device_identity_id, descriptor_id, instance)` với uniqueness đúng contract |
| Lọc số đo theo chuỗi và thời gian | `raw_samples(series_id, observed_utc_ms, record_sequence)` |
| Phát hiện append trùng/conflict | Unique source observation identity trong segment của series; cùng identity khác nội dung phải báo conflict |
| Prune theo tuổi | Index bắt đầu bằng thời gian, thêm sequence để delete theo batch; cần đo overhead trước chốt |
| Query aggregate | Khóa unique theo series/segment, window start và time/policy context; index kết thúc cửa sổ cho retention nếu thực sự cần |

Record sequence là cursor nội bộ kho có scope store generation. Owner cấp và
persist sequence cùng append; không dựa vào khả năng rowid tự cấp có thể tái
sử dụng hoặc giả sequence liên tục không có gap. Miền và exhaustion phải
được chốt khi viết DDL/API. Source sequence tách record sequence.

Chỉ thêm index theo query/delete thật, không index mọi field hoặc JSON
payload. Index tìm theo chuỗi/time phục vụ query sau khi resolve device ra
series, không buộc scan toàn history. Kiểm `EXPLAIN QUERY PLAN` với dữ liệu
đại diện trước nhận tối ưu. [SQLite query planner](https://www.sqlite.org/queryplanner.html).

V1 lấy rowid table với ID/cursor số làm baseline để đo. So sánh
`WITHOUT ROWID` cho khóa ghép nhỏ nếu có lợi; không áp dụng hàng loạt cho
payload BLOB lớn. SQLite mô tả lợi ích phụ thuộc kích thước row và kiểu khóa,
không phải một lựa chọn luôn nhanh/nhỏ hơn.
[SQLite WITHOUT ROWID](https://www.sqlite.org/withoutrowid.html#when_to_use_without_rowid).

### 3.2. Query và export

API nhận device identity, khoảng `[from,to)`, point/instance selection,
resolution và timezone hiển thị. Resolve series/segment rồi đọc trang bằng
keyset `(timestamp, sequence)` với cursor gắn bộ lọc/store generation và
high-water mark; không OFFSET lớn hoặc load toàn lịch sử vào RAM. Metadata
trả đúng version tại thời điểm đo; không lookup toàn bộ bằng profile hiện tại.

Export đọc từng trang/transaction ngắn, giới hạn bytes/rows/deadline và số
job. Không giữ read transaction cả lượt xuất dài vì có thể chặn checkpoint
tiến triển, làm WAL tăng. [SQLite WAL](https://www.sqlite.org/wal.html).
High-water mark ngăn lẫn dữ liệu append mới nhưng tự nó không chống prune.
Nếu cần export nhất quán toàn khoảng, phải có retention lease bounded theo
job với timeout/quota; chưa có lease thì trả rõ coverage/pruned/partial,
không nhận là snapshot export đầy đủ. Không giữ lease vô hạn khi client chậm.

History không ACK hoặc giải phóng outbox. Backfill có chủ đích từ history
là job riêng có identity/progress và báo resolution/gap, không tự tái tạo
gói pending đã mất hoặc lấy last-known history làm snapshot live.

## 4. Delivery: lưu theo đơn vị chuyển giao

Đối với server120s, đơn vị lưu là một envelope chứa full JSON toàn thiết bị,
không tách thành hàng nghìn row chỉ để ghép lại khi replay. Payload frozen
sau encode/validate, giữ packet UUID, original timestamp, profile version và
routing identity. Hash/length kiểm toàn vẹn không thay xác minh auth/owner.
Chỉ lưu telemetry allowlist, không credential/private key/raw config.

Đối với SCADA, adapter lưu application record đã version hóa, đủ để encode
lại frame của phiên mới theo đúng contract. Không lưu byte APCI/TCP frame
phiên cũ rồi phát lại như frame mới. Nội dung nghiệp vụ/time/quality giữ
nguyên; control command không thuộc telemetry replay.

### 4.1. Bảng ứng viên cho adapter mới

| Bảng logic | Nội dung và index ứng viên |
| --- | --- |
| `delivery_streams` | Destination ID/generation, protocol/profile/format version, identity binding và policy references; projection của config owner, không credential; unique theo stream identity |
| `outbox_messages` | ID số, stream ID, sequence, original UTC, packet/record identity, format/kind, typed envelope BLOB, length/hash và thời hạn nếu contract cho phép; unique `(stream_id,sequence)` và khóa idempotency |
| `delivery_checkpoints` | Sequence/progress đã ACK đúng stream, ack semantics/session context cần thiết và số đếm expiry/loss; update theo transaction |
| `delivery_gaps` | Khoảng không admit/expired/loss có căn cứ, reason typed và bounds; không log payload tùy ý |

Export theo thiết bị lấy các point/resolution đã bật trong history và công
bố coverage. Nó không mặc định tái tạo đầy đủ JSON đã gửi lên server. Outbox
giữ pending để giao nhận, không mặc định lưu vĩnh viễn packet đã hoàn tất.
Nếu cần xuất lại exact packet đã gửi, phải có policy giữ completed payload
có thời hạn/quota và receipt metadata tương ứng; không nhận là đã có chỉ
vì history lưu cùng nguồn point. Chốt nhu cầu này trước khi khóa GC/retention.

Tách index/metadata hàng đợi khỏi nội dung BLOB để chọn head/kiểm backlog
không cần parse JSON. Với v1, payload ở ngay record, tránh thêm file payload
rời cần hai pha commit/garbage collection. Không chỉ giữ foreign key sang
history hoặc tham chiếu RAM. Mọi data/profile definition cần để replay phải
ở cùng boundary durable hoặc được pin theo contract kiểm chứng được.

Hàng đợi logic tách theo stream, ACK server không xóa dữ liệu chưa ACK của
SCADA. Có thể chung DB cho các adapter mới cùng Connector owner, nhưng có
accounting/quota logic, scheduler fair và deadline theo đích. Hard quota tổng
vẫn ở filesystem/volume, không coi `length(payload)` là hard quota SQLite.
Protocol/receiver cần failure isolation mạnh có thể dùng store riêng sau
benchmark; không tạo DB mới mặc định theo từng thiết bị/đích.

Archive IEC104 đã có giữ schema/file/cursor riêng trong đợt đầu. Bảng trên
không là lệnh migrate archive hoặc chứng minh đã có adapter dùng chung.
ACK/outcome mỗi giao thức riêng; không ánh xạ PUBACK thành IEC104 ACK hay
thành xác nhận backend đã lưu DB.

### 4.2. Transaction và retry

1. Tạo bounded DTO/envelope cho từng kỳ, kể cả offline; kiểm source/time,
   payload cap và version trước append. Không tự chia gói server nếu backend
   chưa chốt. Mọi response lỗi giữ phân biệt chưa admit và commit chưa rõ.
2. Append record, sequence/accounting cần thiết trong cùng transaction;
   chỉ trả queued receipt hoặc cho send sau durable commit. Group commit
   có trần latency/bytes, không gom RAM chờ hết120s rồi nhận là durable.
3. Gửi đúng head/record đã admit, có budget live/backlog và giữa các đích.
   Retry không ghi thêm một bản payload cho mỗi lần thử; giữ cùng identity.
4. Nhận ACK hợp lệ thì commit progress. V1 có thể bắt đầu với một record
   in-flight mỗi stream để giữ ordering đơn giản; nếu tăng concurrency phải
   lưu ACK gaps/ranges, không lấy max ACK nhảy qua record chưa xác nhận.
5. GC payload đã hoàn tất theo chính sách ngắn; record chưa ACK giữ đến
   receipt hoặc expiry/drop policy đã chốt. Retry/ACK mất có thể gửi trùng;
   không nhận exactly-once khi backend chưa có dedup receipt phù hợp.

History append và delivery append là hai receipt độc lập. Không dùng
transaction `ATTACH` nhiều WAL DB như proof commit nguyên tử cả pipeline;
SQLite không bảo đảm atomic across attached WAL DBs. Nếu một kho lỗi, báo
status riêng, không báo history commit là đã queued mọi đích hoặc ngược lại.
[SQLite WAL, attached database limits](https://www.sqlite.org/wal.html).

## 5. Ghi bền vững, checkpoint và cleanup

- Một writer tuần tự mỗi DB, queue/batch/connection có giới hạn, I/O ngoài
  Runtime control và ConfigOwner lock. Reader history có deadline; không
  copy locking mode exclusive của fixture journal sang nhiều reader.
- WAL + `synchronous=FULL` làm baseline cho receipt được công bố durable.
  Không đổi sang NORMAL để có benchmark xanh mà vẫn hứa cùng độ bền mất
  nguồn. FULL sync WAL mỗi commit; NORMAL có thể mất transaction qua power
  loss dù WAL còn consistent. Storage target vẫn cần power-cut thực.
  [SQLite synchronous](https://www.sqlite.org/pragma.html#pragma_synchronous).
- Checkpoint theo budget/WAL size và tiến độ reader; không truncate/vacuum
  sau mỗi packet/ACK. Dự phòng headroom cho WAL/SHM, metadata ACK, prune và
  recovery. Bảo đảm one receiver/backlog không dùng quota config/event.
- `busy/full/io/commit_unknown` có status riêng. Commit chưa rõ thì đóng/
  reopen/reconcile theo identity và exact committed content trước retry.
  Không coi send thành công hoặc callback không đúng mức ACK là receipt.
- Retention xóa theo batch hữu hạn, aggregate commit trước prune raw tương
  ứng hoặc ghi gap rõ. Page trống có thể được tái sử dụng, không bắt buộc file
  nhỏ ngay. Không dựa full VACUUM khi gần hết đĩa: lệnh có thể cần tới khoảng
  hai lần kích thước DB làm dung lượng trống.
  [SQLite VACUUM](https://www.sqlite.org/lang_vacuum.html#how_vacuum_works).
- Mỗi store private có version/identity/read-floor, open tương lai fail
  closed, reset participant và purge catalog đúng site/epoch. Đổi/xóa đích
  không reroute backlog sang peer/site khác; xóa thiết bị không tự cascade
  mất history hoặc pending packet cũ. Reset/OTA/migration chưa được nối từ
  đề xuất này; không format DB cũ để vượt gate tương thích.

## 6. Ngân sách dung lượng theo workload

Các con số sau **chỉ là phép tính minh họa**, không là benchmark hoặc quota
đã cấp. Dung lượng payload chưa gồm envelope, SQLite page/index, WAL/SHM,
filesystem và phần trống dự phòng. Kích thước trung bình và worst case phải
đo bằng exact fleet/profile có đủ thiết bị.

| Workload ví dụ | Lượng bản ghi | Payload một ngày | Payload7 ngày offline |
| --- | ---: | ---: | ---: |
| Server120s, giả định20KiB/gói |720 gói/ngày |14,06MiB |98,44MiB |
| Server120s, giả định100KiB/gói |720 gói/ngày |70,31MiB |492,19MiB |
| SCADA1s, giả định1KiB/record |86.400 record/ngày |84,38MiB |590,63MiB |

SCADA1s/1KiB chỉ là scenario tải, không là cấu hình mặc định. Kích thước
100KiB là mốc cap thấy ở header Aster tham chiếu, chưa xác nhận cap backend
hoặc kết luận mọi gói thực tế đều đạt kích thước đó.

History50 inverter ×10 point ×1.440 phút/ngày =720.000 row phút/ngày,
21.600.000 row/30 ngày, chưa tính raw, state, metadata và aggregate tầng khác.
Không nhận ngân sách2GiB cũ là đủ cho retention30 ngày/mọi fleet khi chưa đo.
Outbox phụ thuộc số đích × tần suất × kích thước envelope × số ngày offline;
history phụ thuộc số series được bật × cadence/aggregate × retention và
bytes/record thực. Hai ngân sách phải tính riêng và còn hard cap toàn storage.

Cấu hình thử nghiệm ưu tiên summary của các điểm cần tra cứu. Raw bật có
thời hạn khi chẩn đoán và metadata ghi khi đổi. Mốc giữ chi tiết 1 phút là
7 ngày để thử và 30 ngày để so sánh. Mốc 180/730 ngày cho tầng thưa hơn phụ
thuộc benchmark và quota. Xem [policy history](../development/op01-history-data-v1-proposal.md#5-chính-sách-lưu-mặc-định-đề-nghị).
Query công bố độ phân giải và khoảng dữ liệu thực. Queue chờ xác nhận có
chính sách giữ riêng theo đích.

## 7. Tối ưu nên làm và nên đo trước

| Làm ngay trong thiết kế v1 | Chỉ mở khi benchmark chứng minh cần |
| --- | --- |
| ID số + metadata/version riêng, bảng chung, index theo query | Frame/block packing hoặc typed compression nếu row/index overhead quá lớn |
| Một packet/record mỗi đơn vị gửi, không append payload theo lần retry | Dedup blob xuyên nhiều đích chỉ khi payload thực sự giống; format/cadence khác không tự chia sẻ |
| WAL/FULL, group commit hữu hạn, queue/cursor/quota riêng | Nén at-rest có codec version/size/hash/bounds; giải nén trả đúng wire bytes, không đổi format server |
| Prune hữu hạn và reuse page, export paged có giới hạn | Chia history thành file theo thời gian nếu retention/reclaim không đạt với một DB |

Không chọn time-sharding chỉ vì có50 inverter. Nếu cần shard thì mỗi shard
phải có identity/schema/context closure, manifest recovery, reader pin và
seal/checkpoint lifecycle trước unlink; mở lại/export qua shard không suy
atomicity nhiều WAL DB. Không âm thầm tạo hàng trăm file/bảng rồi tăng độ
phức tạp reset/OTA/backup khi chưa có bằng chứng lợi ích.

## 8. Phạm vi triển khai và gate đề nghị

Đề xuất này chỉ tài liệu. OP01.1 tiếp tục ở component
`libs/history/` cùng fixture/README theo
[kế hoạch đã trình](../development/op01-history-writer-plan.md); chưa cấp
source mới bằng việc rà soát này. NB02 cần CP0 riêng cho delivery DTO/API,
protocol receipts và destination lifecycle trước thêm component/adapter mới.
Không sửa Manager/Connector entrypoint, global CMake, dependency lock hoặc
schema archive/event trong checkpoint thiết kế.

Gate cần đo một lượt theo source/toolchain/input pin:

1. Đối chiếu schema/index baseline và biến thể nhỏ: bytes/point/aggregate/
   packet tính cả index/WAL, insert/commit latency p95/p99, CPU/RSS/IO và
   `EXPLAIN QUERY PLAN`. Workload50 thiết bị trước, tăng fleet/point/cadence
   đến trần đã công bố;3.000 point/s roadmap là scenario, không cam kết.
2. Export một thiết bị trong khoảng ngắn, 7 ngày và 30 ngày ở cấu hình thử
   mở rộng khi writer vẫn chạy;
   nhiều series, segment đổi profile, quality gap, retention chạy giữa các
   trang, reader chậm và timeout/lease hết. Không công bố đủ khi thiếu row.
3. Server120s full fleet + SCADA cadence khác, offline riêng từng đích,
   reconnect, ACK cũ/trùng/out-of-order, sender chậm và queue overflow.
4. Kill/reopen trước/sau append/receipt/send/ACK/cursor commit; commit_unknown
   reconcile, cùng ID khác nội dung, quota DB/WAL/SHM, headroom ACK/GC và
   no-loss trong miền receipt đã công bố. Ghi riêng power-cut target.
5. Thêm/sửa/xóa/thay thiết bị, đổi destination/profile, reset/OTA boundary:
   không trộn identity, không gửi sang sai site, không replay command; giữ
   format server và contract IEC104 đã phát hành.

Sau benchmark mới khóa DDL, index set, partition/compression và ngân sách
retention. Lượt rà soát không tạo DB/test image, không build/test hoặc sửa
XLSX; chỉ kiểm nội dung/link/diff và checkpoint tài liệu.
