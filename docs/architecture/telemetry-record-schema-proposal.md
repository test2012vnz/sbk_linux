# Thiết kế lưu và lấy telemetry v1

Ngày 10/12/2026. Tài liệu này chốt thiết kế logic v1 cho nguồn dữ liệu,
các bảng lõi, cách ghi history và gửi lại outbox. DDL, giới hạn dung lượng
triển khai và contract kết nối backend được xác minh theo checkpoint.
[Căn cứ kiến trúc](telemetry-storage-proposal.md).

## 1. Dữ liệu đi đâu

| Nơi lưu | Chủ sở hữu | Đơn vị dữ liệu | Vòng đời |
| --- | --- | --- | --- |
| RAM của Runtime | Runtime | Một `DeviceSnapshot` mới nhất cho mỗi `device_id` đang hoạt động. Mỗi snapshot gồm các point/kênh, giá trị, thời điểm mẫu, quality và phiên Runtime/cấu hình. | Cập nhật mỗi lần đọc hợp lệ. Dùng cho giao diện hiện tại và cho các consumer. Sau khởi động chờ mẫu mới. |
| SQLite History trên đĩa gateway, dự kiến `history.db` | Manager | Mỗi dòng số đo là một chuỗi hoặc một kênh trong một cửa sổ. Bảng dùng chung cho mọi loại thiết bị. | Dùng để vẽ biểu đồ và xuất CSV. Giữ theo độ phân giải, thời gian và quota của history. |
| SQLite Delivery trên đĩa gateway, dự kiến `delivery.db` | Connector | Một dòng cho một gói hoặc bản ghi cần chuyển giao theo hợp đồng của đích. | Ghi bền vững trước gửi. Gửi bù từ kho này. Dọn nội dung theo ACK và chính sách từng đích. |
| Kho riêng theo giao thức | Adapter sở hữu giao thức | IEC104 hiện có archive với điểm đo, quality, timestamp và cursor của riêng nó. | Tích hợp nhiều SCADA theo khả năng nhận lịch sử của từng hệ thống. [Archive IEC104](iec104-northbound.md#replay-và-cursor-iec1044c) |
| Cấu hình gốc và nhật ký cấu hình | Manager | File cấu hình có version, revision và lịch sử giao dịch theo contract ConfigOwner. | Trả lời thay đổi cấu hình nào được lưu và đã áp dụng đến đâu. [ConfigOwner](config-owner-contract.md#63-saved-applied-confirmed) |

Lịch sử và các gói gửi tách ngân sách đĩa, writer và kết quả commit. Với
50 inverter có 50 snapshot inverter hiện hành trong RAM. Cùng một snapshot
có thể đóng góp vào cửa sổ history và vào gói của nhiều đích. Số lượng point
giữ trong history và danh sách field phải gửi được cấu hình độc lập.

### Cách lấy dữ liệu thiết bị

1. Manager cấp inventory và profile đã validate, gồm thiết bị, cổng/bus,
   địa chỉ và mapping register. Runtime là owner transport. Runtime đọc
   Modbus RTU/TCP theo lịch của profile, đổi về `PointId` và kênh chuẩn,
   chuẩn hóa đơn vị/dấu, rồi công bố `DeviceSnapshot` bất biến. Mỗi mẫu
   giữ thời điểm lấy mẫu và quality. Snapshot mang `device_id`, Runtime
   epoch, revision cấu hình, thế hệ thiết bị và sequence.
2. **Xem hiện tại.** Consumer đọc bản mới nhất theo binding và kiểm TTL
   từng điểm. Mất giao tiếp, mẫu hết hạn hoặc chưa có thì trả quality phù
   hợp và giá trị rỗng. Sau reboot đợi mẫu từ Runtime epoch mới.
3. **Ghi history.** Lấy các quan sát mới của point đã bật ghi từ lần Runtime
   công bố snapshot, qua hàng đợi hữu hạn. Cùng quan sát chỉ cấp một ID ổn
   định trong scope nguồn. Đọc lại snapshot đã thấy không tạo một mẫu mới.
   Khi luồng history chậm hoặc mất sequence, báo khoảng thiếu bằng mốc
   còn biết được và dùng snapshot hiện tại để đồng bộ lại binding. Lấy UTC
   tin cậy tại lúc quan sát qua phép chiếu của TimeOwner, giữ epoch đồng hồ.
   Khi UTC không tin cậy, đánh dấu thiếu và ghi nhận sau khi có mốc phù hợp.
   Polling và control tiếp tục theo monotonic clock, không chờ ghi SQLite.
4. **Đóng gói gửi đi.** Connector lấy bản mới nhất của các thiết bị trong
   mỗi kỳ gửi, pin revision và kiểm tuổi/quality theo profile đích trước
   khi encode. Gói SolarBK dùng danh sách thiết bị theo contract và giữ
   thời điểm thu gói cùng metadata mẫu mà payload cho phép. Gateway gắn
   chất lượng thiếu theo format đã chốt. Khi format chưa định nghĩa cách
   biểu diễn dữ liệu thiếu, ghi kỳ chưa thể tạo gói thay vì điền số giả.
   Tra cứu hoặc xuất CSV lấy dữ liệu từ `history.db` theo thiết bị và thời
   gian, kèm độ phân giải và độ phủ. Gửi bù lấy gói đã lưu từ `delivery.db`.

Runtime hiện đã lấy và giữ snapshot theo thiết bị. Đường IPC
`telemetry.evn.read` đang cấp projection EVN. Feed quan sát theo thiết bị
cho History và đường lấy snapshot toàn fleet theo profile SolarBK cần
được xác minh khi tích hợp. OP01.1 native dùng fixture theo contract nguồn.
[Snapshot thiết bị](device-snapshot.md), [polling Runtime](../development/runtime-device-polling.md).

## 2. Quy ước chung

- ID nội bộ, sequence DB, thời gian UTC millisecond, mã quality và duration
  dùng `INTEGER` theo miền đã kiểm. Chuỗi định danh/nhãn có giới hạn dùng
  `TEXT`. Gauge hữu hạn dùng `REAL`. Enum và counter nguyên dùng `INTEGER`
  trong miền signed 64-bit. Gói sử dụng `BLOB` để giữ nguyên byte đã encode.
  Ưu tiên bảng `STRICT` và kiểm ràng buộc chéo trong writer. [Kiểu SQLite](https://www.sqlite.org/datatype3.html#storage_classes_and_datatypes) và [bảng STRICT](https://www.sqlite.org/stricttables.html).
- Revision, generation và source sequence hiện có trường `uint64_t`. Nếu
  API cần giữ toàn miền, dùng BLOB đúng 8 byte big-endian có version cho nhóm
  trường đó. Sequence DB nội bộ là số dương hữu hạn cấp cùng transaction.
  Counter đọc qua nguồn `double` chỉ được nhận khi kiểm được giá trị nguyên
  trong miền an toàn của nguồn. Counter lớn hơn cần đường số nguyên chính
  xác end-to-end cùng phiên bản lưu trữ tương thích. Counter nguồn có phần
  lẻ dùng số nguyên theo thang đo khi profile chứng minh được thang và làm
  tròn, hoặc dùng `REAL` theo độ phân giải nguồn đã xác minh. Writer kiểm
  miền và tràn khi tính delta hoặc tổng.
- `observed_utc_ms` là mốc chính cho history v1. `sampled_utc_ms` tùy chọn
  khi TimeOwner chứng minh được ánh xạ. Lưu `age_ms` nếu nguồn có thông tin.
  Day rollup dùng timezone công trình có version. UTC thiếu tin cậy hoặc
  quality lỗi được biểu diễn bằng trạng thái/gap. Giá trị thiếu là `NULL`.
  Số 0 có quality hợp lệ vẫn là số đo thật. [Snapshot và quality](device-snapshot.md).
- Các khóa trong tài liệu là khóa logic. Kho history dùng ID số để tham
  chiếu metadata. Khi lưu hai khóa có thể suy ra lẫn nhau để phục vụ index,
  kiểm ràng buộc để writer tránh tạo cặp `series_id`/`segment_id` sai.

## 3. Bảng trong History

Bảng lõi **OP01.1** gồm `store_meta`, `series`, `series_segments`,
`aggregate_1m` và `history_gaps`. Metadata tối thiểu của thiết bị và mô tả
điểm nằm ở chuỗi/đoạn cho đợt này. Các bảng còn lại mô tả phần mở rộng và
chưa nằm trong DDL OP01.1.
[Phạm vi và tiêu chí đo](../development/op01-history-writer-plan.md#phạm-vi-op011-đề-xuất-sau-rà-soát).

| Bảng và khóa | Giá trị sẽ ghi | Sinh dòng hoặc cập nhật khi nào |
| --- | --- | --- |
| `store_meta` · một dòng | `site_id`, `store_id`, `store_generation`, `schema_version`, thời điểm tạo nếu biết và `last_record_seq` | Lúc tạo kho. Tăng sequence cùng transaction append. Reader kiểm identity và version khi mở. |
| `device_versions` · `device_version_id`, unique theo `device_id` và version | `device_id`, `identity_generation`, tên hiển thị, loại, hãng/model, serial cho phép, firmware, `config_revision`, mốc hiệu lực nếu có, lifecycle `active`/`removed` | Thêm khi tạo, sửa metadata, thay hoặc xóa thiết bị. Ví dụ tên lúc bản ghi được thu là `INV-001`, generation `1`. Có thể tham chiếu thiết bị theo ID sau khi xóa. |
| `point_descriptors` · `descriptor_id`, unique `point_key + descriptor_version` | PointId hiện có hoặc khóa mở rộng đã duyệt, đơn vị, kiểu, dấu, `aggregation_rule`, giới hạn instance và quy ước kênh | Tạo khi thông số được nhận diện. Ví dụ `ac.active_power.total`, `W`, `gauge`, instance `0`. Thêm phiên bản khi thay đổi hợp đồng có ảnh hưởng cách diễn giải. |
| `series` · `series_id`, unique `device_id + identity_generation + point_key + descriptor_version + instance` trong site của kho | Mã điểm, phiên bản định nghĩa, đơn vị, kiểu tổng hợp, thiết bị/generation và instance chuẩn. Ví dụ `series_id=501` cho công suất AC tổng của một inverter. | Lần đầu một chuỗi được bật ghi. Đổi tên giữ ID chuỗi. Đổi thiết bị vật lý hoặc định nghĩa point tạo identity chuỗi phù hợp. |
| `series_segments` · `segment_id` thuộc `series_id` | Metadata thiết bị tối thiểu, binding/kênh nguồn, `runtime_epoch`, `clock_epoch`, `config_revision`, profile và policy version, mốc mở/đóng, lý do và tiến độ nguồn đã commit. Metadata role/PCC theo binding hiệu lực khi có. | Khi bắt đầu ghi hoặc đổi nguồn/binding/epoch/profile/policy. Tách baseline counter khi reset hoặc mất tính liên tục. |
| `raw_samples` · `record_seq` | `series_id`, `segment_id`, source sequence, `observed_utc_ms`, `sampled_utc_ms` và tuổi nếu có, `quality_code`, `value_real` hoặc `value_int` theo loại | Khi bật lưu mẫu thô cho kênh đã chọn. Ví dụ công suất `24000.0 W`, quality `good`. Dòng lỗi có giá trị `NULL`. |
| `aggregate_1m` · unique `series_id + segment_id + window_start_utc_ms` trong phạm vi mỗi lớp policy | `record_seq`, window start/end, số mẫu hợp lệ, `valid_ms`, `unknown_ms`, trạng thái coverage và các thống kê theo loại ở mục 4 | Một dòng cho mỗi chuỗi/đoạn/cửa sổ có dữ liệu hoặc cần biểu diễn trạng thái từng phần. Ghi theo batch khi cửa sổ đóng. |
| `aggregate_15m` · khóa cùng dạng `aggregate_1m` | Trường thống kê cùng contract. Nguồn là các cửa sổ phút đã chốt và gap trong cùng đoạn tương thích. | Cuối cửa sổ 15 phút. Nếu writer restart, tiếp tục dựa vào kết quả đã commit và khóa idempotency. |
| `aggregate_day` · khóa cửa sổ có thêm `calendar_revision` khi cần | Thống kê cùng contract, thêm `local_day`, timezone và mốc UTC đầu/cuối của ngày công trình | Cuối ngày hiệu lực. Ngày 23/25 giờ được tính theo biên thời gian thực. Mẫu thiếu vẫn giảm coverage. |
| `quality_changes` · `record_seq` | `series_id`, `segment_id`, source sequence, observation UTC, quality trước/sau, mã state/fault trước/sau theo point và lý do typed | Ghi khi có chuyển trạng thái quan sát, ví dụ `running → fault` hoặc `good → communication_error`. Mẫu quan sát đầu tiên sau restart có cờ baseline. |
| `history_gaps` · `gap_seq`, scope theo store/device/series | Mốc đầu/cuối đã biết, lý do như `clock_untrusted`, `writer_full`, `source_unavailable` hoặc `retention`, độ phân giải/phạm vi và count nếu đo được | Gom theo sự cố hoặc phạm vi bị cắt, hạn chế sinh dòng cho mọi point khi cả gateway offline. Mốc chưa biết trả khuyết. Reporter phân biệt thời gian mất mẫu với thời gian bị prune. |

Scope DB v1 là một site. `device_id` dùng để tìm mọi generation, còn khóa
chuỗi luôn kèm generation. `series_segments` pin metadata tại lúc ghi.
Danh sách thiết bị đang cài đặt lấy từ Manager, còn truy vấn thiết bị đã
xóa lấy từ history. Giữ metadata trong khi còn record tham chiếu và giữ
định danh thiết bị đã cấp theo lifecycle của nguồn cấu hình.

ID quan sát gồm binding của thiết bị, point/kênh và số thứ tự do Runtime
cấp cho quan sát mới. Có thể dùng sequence snapshot khi snapshot đó chứa
đúng một quan sát mới của chuỗi. Writer loại quan sát lặp khi tổng hợp.
Khi đóng cửa sổ một phút, commit kết quả và tiến độ nguồn cùng giao dịch.
Cùng khóa cửa sổ và nội dung trả kết quả đã có. Cùng khóa khác nội dung
báo conflict; mẫu muộn sau khi đã đóng cửa sổ được đếm. Mốc tiến độ qua
restart ngăn phát lại mẫu cũ vào cửa sổ mới hoặc tái tạo dòng đã hết hạn.
Trình tự UTC và sequence cấp bởi writer là hai chiều riêng khi đồng hồ
điều chỉnh. Nếu tiến trình bị dừng trước commit, phần mẫu chưa lưu trong
RAM có thể mất; lần mở lại công bố khoảng thiếu theo mốc đối chiếu được.

## 4. Giá trị cụ thể của các dòng đo

Ba điểm xuất phát lấy đúng khóa/đơn vị đã có trong
[catalog point](../../libs/domain/include/sbk_edge/domain/point_catalog.def).
Ví dụ dưới đây giả định gateway quan sát `INV-001` trong cửa sổ `08:00–08:01`
giờ Việt Nam, tương ứng `[01:00Z,01:01Z)` ngày 09/12/2026.

| Thông số | Cột dùng trong một dòng `aggregate_1m` | Ví dụ ghi và giá trị trả khi xuất |
| --- | --- | --- |
| `ac.active_power.total` · `W` | `first`, `last`, `min`, `max`, `weighted_value_ms`, `valid_ms`, `unknown_ms`, số mẫu hợp lệ, `coverage_status` | `min=23000`, `max=26000`, `last=25000`, `weighted_value_ms=1320000000`, `valid_ms=55000`, `unknown_ms=5000`, `partial`. API trả `avg=24000 W`, coverage `91,7%`. `avg` tính khi đọc để tránh lưu trùng thống kê. |
| `energy.generated.total` · `Wh` | `first_counter`, `last_counter`, `known_delta`, `counter_status`, trạng thái coverage và mốc quan sát đầu/cuối | `first=12345600`, `last=12346000`, `known_delta=400 Wh` từ đoạn công tơ hợp lệ. Nếu coverage chỉ đủ một đoạn, báo phần đo được cùng cờ `partial`. |
| `device.temperature.internal` · `degC` | Cùng dạng gauge với công suất | Nếu phút đó vắng số đo hợp lệ, giá trị và average để trống, `valid_ms=0`, `unknown_ms=60000`. Khi có số đo, min/max/last và trung bình tính theo đúng quy tắc gauge. |
| Trạng thái vận hành hoặc mã lỗi | `quality_changes` ghi `previous_code`, `current_code`, quality trước/sau và thời điểm. Bảng tổng hợp có thể ghi last và số lần đổi cho điểm được bật. | Ví dụ mã lỗi có giá trị thật xuất hiện lúc `08:00:42`. Điểm mất giao tiếp giữ quality lỗi. Report thời lượng chi tiết chỉ bật khi có quy tắc rõ và miền mã có giới hạn. |

Gauge dùng tổng `value × valid_ms` và chia cho tổng `valid_ms`. Mỗi số đo
chỉ đóng góp trong thời gian còn hiệu lực. Rollup 15 phút và ngày cộng tử
số, mẫu số, số mẫu và khoảng thiếu của các phần liên quan. Min/max phản ánh
các mẫu thực sự đến được luồng history. Nếu đổi segment giữa một cửa sổ,
mỗi dòng ghi phần thời gian được giao cho segment đó. Reader ghép coverage
theo thời gian thực để tránh đếm trùng cửa sổ.

Counter chỉ cộng delta đã xác nhận, cùng định danh vật lý, đơn vị và baseline
liên tục. Reset, thất lạc quá ngưỡng hoặc qua biên cửa sổ mà chưa phân bổ được
thì giữ trạng thái gián đoạn. Rollover cần modulus theo profile. V1 có thể
báo phần delta chưa phân bổ trong coverage và để giá trị tương ứng trống.
Đường đo dùng cho báo cáo sản lượng cần benchmark tỷ lệ delta phân bổ được
ở các nhịp polling thật. Điểm trạng thái dùng mã/bitmask và số lần đổi.
Nhật ký cảnh báo có vòng đời riêng ở [OP02](../../libs/observability/README.md).

## 5. Bảng trong Delivery

Bảng lõi **NB02** gồm `store_meta`, `delivery_streams`, `outbox_messages`,
`delivery_checkpoints` và `delivery_gaps`. Bảng `delivery_receipts` là mở
rộng khi có yêu cầu tra biên nhận. Payload gốc chỉ nằm trong queue đang
chờ xác nhận ở đợt đầu.

| Bảng và khóa | Giá trị sẽ ghi | Sinh dòng hoặc cập nhật khi nào |
| --- | --- | --- |
| `store_meta` · một dòng | `site_id`, `store_id`, generation và schema version của kho Connector | Khi tạo kho. Kiểm identity/version khi mở. |
| `delivery_streams` · `stream_id`, unique `destination_id + destination_generation` | Kiểu nội dung và giao thức, profile/format version, đích định tuyến đã bind, `config_revision`, cadence, ACK policy, quota/TTL và trạng thái active/drain/retired. Transport credentials do owner cấp qua tham chiếu phù hợp. | Đăng ký khi áp dụng đích gửi. Thay identity hoặc routing/profile ảnh hưởng backlog tạo generation riêng. |
| `outbox_messages` · unique `stream_id + sequence` và khóa `stream_id + capture_key` | `message_id`/`packet_uuid`, sequence, `capture_key`, `observed_utc_ms`, `created_utc_ms` nếu biết, version, dung lượng, checksum và payload `BLOB`. Routing cố định cho bản ghi, ví dụ topic/QoS/retain theo version hợp đồng MQTT. | Mỗi kỳ tạo một record cho đích. Gói SolarBK là byte JSON UTF-8 đã encode từ toàn bộ thiết bị theo hợp đồng. Adapter SCADA có thể lưu record nghiệp vụ có kiểu để encode frame theo phiên mới. Retry đọc lại record cũ. |
| `delivery_checkpoints` · `stream_id` | `last_capture_slot`, `last_assigned_seq`, `resolved_through_seq`, ACK gần nhất và thời điểm/mức ACK khi có, số gói pending, bytes pending, số drop/expired, health reason | Commit kỳ đã xử lý, sequence và accounting cùng append hoặc gap. Commit tiến độ khi nhận ACK đúng hoặc có terminal outcome theo policy. Giữ mốc kỳ đã xử lý sau khi dọn payload, tránh tạo lại kỳ cũ sau reboot. `resolved_through_seq` chỉ tiến qua dải terminal liên tục. |
| `delivery_gaps` · `gap_seq`, có `stream_id` | Khoảng kỳ gửi/sequence nếu có, `reason`, số lượng và bounds thời gian đã biết, chẳng hạn `quota_rejected`, `expired`, `missing_snapshot` | Gom khoảng lỗi liên tiếp. Gói bị từ chối trước khi cấp sequence được theo dõi bằng kỳ gửi. Gói đã vào kho rồi hết hạn có sequence gốc. |
| `delivery_receipts` · `stream_id + sequence` · tùy chọn | `message_id`, ACK level, trạng thái cuối và `received_utc_ms`. Có thể giữ mã biên nhận ứng dụng nếu backend cung cấp. | Bật khi người vận hành cần xem gói nào đã được xác nhận. Chỉ giữ metadata có thời hạn. Payload đã ACK chỉ giữ thêm khi có yêu cầu truy xuất nguyên gói và quota riêng. |

### Ghi, gửi lại và xác nhận

1. Connector tạo một gói SolarBK toàn bộ thiết bị mỗi **120 giây**, encode
   một lần theo profile phát hành. Khóa kỳ gửi `capture_key` thuộc stream
   và generation, lấy từ lịch UTC tin cậy của profile. Commit payload
   `BLOB`, sequence, ID gói, thời điểm gốc, checksum và tiến độ cùng giao
   dịch trước lần gửi đầu. Nếu gateway reboot và bỏ qua kỳ thu dữ liệu,
   ghi gap cho kỳ biết được. Khi UTC chưa tin cậy, không cấp kỳ UTC mới
   cho dữ liệu thiếu mốc. Không tái dựng gói cũ từ mẫu hiện tại.
2. Mỗi stream có tối đa **một gói đang chờ ACK**, gửi từ đầu queue. Mất
   mạng, mất ACK hoặc reboot thì lấy lại cùng payload, ID, timestamp và
   routing đã pin. Retry có backoff và giới hạn tốc độ gửi bù. Các stream
   tiến độc lập. Nếu đổi đích/routing hoặc schema làm đổi nghĩa payload,
   mở generation mới. Giải quyết backlog cũ qua policy của stream cũ.
3. Chỉ hoàn tất một gói khi ACK khớp stream/generation và gói đang gửi
   theo mức ACK cấu hình. Với MQTT, PUBACK chỉ xác nhận mức broker.
   Contract yêu cầu backend đã nhận thì dùng biên nhận ứng dụng có thể
   so khớp với ID gói. Lưu tiến độ và dọn gói hoàn tất trong cùng giao
   dịch. ACK trùng hoặc cũ không làm tiến cursor của gói kế tiếp. Trường
   hợp gửi lại vì mất ACK có thể tới peer hai lần; dedup đầu nhận dựa
   vào ID ổn định nếu contract hỗ trợ. Mức ACK của backend phát hành
   vẫn cần xác minh trước nghiệm thu production.

Ví dụ mất đường truyền lúc `08:00` thì stream server có thể giữ các bản ghi
sequence `1201` lúc `08:00`, `1202` lúc `08:02` và `1203` lúc `08:04`. Nếu
`1201` đã commit và ACK của nó bị mất, lần gửi lại vẫn dùng cùng ID và byte
gói. Connector tiến độ riêng cho SCADA. History của `INV-001` vẫn có các
cửa sổ phút để xuất nếu gateway tiếp tục quan sát được thiết bị.

SCADA có kênh replay và hỗ trợ thời gian gốc thì gửi bù qua kênh đó, theo
cadence, quota và ACK riêng. IEC104 tiếp tục dùng archive và budget
live/replay hiện có. Adapter phục vụ đọc giá trị hiện tại lấy snapshot.
Queue v1 chỉ mang telemetry. Lệnh điều khiển giữ nguyên vòng đời của Runtime.

Quota tính cả DB/WAL/SHM. Mỗi stream có hạn mức riêng trong ngân sách
chung của outbox. Chừa dung lượng cho ACK, gap và dọn queue. Khi đầy, dọn
gói terminal theo policy, giữ gói pending đã commit còn hạn, từ chối gói
mới nếu vẫn thiếu chỗ và ghi kỳ bị bỏ. TTL theo profile đích. Khi hết
hạn, ghi lý do `expired` cùng giao dịch giải phóng payload. Nếu không ghi được
gap, báo lỗi lưu trữ và đối chiếu khoảng thiếu khi ghi được trở lại.
History có quota riêng và dọn theo tuổi theo từng lô. Hết ngân sách history
thì ghi nhận thiếu dữ liệu, giữ hoạt động polling và control.

## 6. Tra cứu, tăng quy mô và thay đổi thiết bị

| Tình huống | Cách mở rộng đề nghị |
| --- | --- |
| Thêm inverter thứ 51 cùng model | Thêm cấu hình và ID thiết bị trong Manager. Runtime tạo một snapshot. History tạo metadata và các series đã chọn. Gói server bổ sung thiết bị theo contract và giới hạn kích thước hiện hành. |
| Thêm hãng/model cùng đại lượng | Profile chuyển field nguồn về point chuẩn đã có. Đo lại unit/dấu/instance và độ phủ quality. Dùng tiếp cùng cấu trúc bảng số đo. |
| Thêm loại dữ liệu hoặc thêm MPPT | Đăng ký descriptor/capability và quy tắc tổng hợp phù hợp. MPPT dùng cùng khóa point và instance theo kênh, bật history theo nhu cầu. Loại giá trị mới cần version schema nếu biểu diễn hiện tại chưa đủ. |
| Đổi tên, sửa profile, thay hoặc xóa thiết bị | Đổi tên giữ series. Binding/profile mới mở segment ghi provenance. Thiết bị vật lý thay thế nhận identity mới hoặc generation mới dưới vị trí logic đã bind, giữ riêng baseline công tơ. Xóa đóng binding và lưu tombstone, lịch sử dọn theo retention. |
| Nhiều PCC | Mỗi điểm đấu nối có identity và binding riêng. View site chỉ tổng hợp theo topology đã chốt, tránh đếm PCC và nhánh con hoặc chính và dự phòng cùng lúc. |
| Bồn nước nóng, pin, bộ sạc hoặc đèn | Nhiệt độ, SOC, dòng điện và trạng thái đi qua rule tương ứng. Bồn và cảm biến có ID kênh ổn định. Device profile giữ mapping theo hãng, version và kiểu dữ liệu. File XLSX v3 là nguồn đối chiếu, trạng thái mapping cần được xác minh trước khi bật ghi. |
| Thêm hệ nhận | Tạo destination/profile/stream theo hợp đồng. Có cadence, nội dung, quota và ACK riêng. Khi đổi người nhận, backlog cũ chờ xử lý theo policy của stream cũ. |
| Xuất CSV một thiết bị | Tìm `series` theo `device_id` và các generation cần xem, đọc trang theo `(series_id, thời gian, record_seq)`. Trả thêm descriptor, unit, khoảng đo, độ phân giải và coverage. Export nhất quán dùng retention lease có giới hạn, hoặc báo partial nếu có dữ liệu bị prune trong lúc đọc. |

Ví dụ dòng CSV cho số đo đã tổng hợp, với cột thời gian ghi UTC:

```csv
window_start_utc,device_id,identity_generation,point_key,unit,resolution,avg,min,max,coverage,status
2026-12-09T01:00:00Z,101,1,ac.active_power.total,W,1m,24000,23000,26000,0.9167,partial
```

Các chỉ mục v1 ưu tiên hai đường chính. History tra thiết bị ra chuỗi và
lọc chuỗi theo dải thời gian. Delivery lấy phần đầu mỗi queue theo
`(stream_id, sequence)`. Đo thứ tự prune/expiry và `EXPLAIN QUERY PLAN` trước
khi thêm index phụ. Bắt đầu bằng bảng chung với ID số. Chia shard theo thời
gian hoặc nén at-rest là phương án khi đo thấy giới hạn cụ thể.
[SQLite Query Planner](https://www.sqlite.org/queryplanner.html).

## 7. Mặc định thử nghiệm và tiêu chí chốt

| Tầng | Mặc định đề nghị | Lý do và tải minh họa |
| --- | --- | --- |
| History 1 phút | 7 ngày, thử thêm 30 ngày. Inverter chọn công suất AC tổng, điện năng phát tích lũy và nhiệt độ nội bộ nếu có. | 50 × 3 × 1.440 ≈ 216.000 dòng/ngày, 1.512.000 dòng/7 ngày. 200 inverter cùng cấu hình ≈ 6.048.000 dòng/7 ngày. |
| History 15 phút và ngày | Mục tiêu 180 và 730 ngày tùy dung lượng. | Với 150 chuỗi cùng bật đủ, khoảng 2.592.000 dòng 15 phút/180 ngày và 109.500 dòng ngày/730 ngày. |
| Raw và MPPT chi tiết | Tắt mặc định. Bật tạm theo kênh/thiết bị khi chẩn đoán. | Giới hạn bytes, thời lượng và số series theo policy công trình. |
| Server backlog | Bài thử 7 ngày offline. | 720 gói/ngày, 5.040 gói/7 ngày. Giả định 100 KiB/gói thì khoảng 492 MiB payload, trước SQLite/WAL và phần dự phòng. |
| SCADA backlog | Đặt mục tiêu theo từng hợp đồng và đo song song với server. | Ước lượng từ `số bản ghi/ngày × bytes đo được mỗi bản ghi × số ngày offline`, cộng phần overhead và dư địa ACK/dọn dẹp. |

Các phép đếm history giả định một dòng mỗi chuỗi/cửa sổ, nhiều lớp có thể
được giữ đồng thời. Segment, trạng thái, gap, index, WAL và các thiết bị khác
làm tải thực khác ví dụ. Thử 50 rồi 200 inverter, kiểm bytes thực trên đĩa,
chi phí commit và export một thiết bị 7/30 ngày cùng lúc writer và prune.
Đo replay server/SCADA khi vẫn sinh gói mới. Để bắt kịp, tốc độ xác nhận gói
trong thời gian gửi bù phải cao hơn tốc độ phát sinh gói của đích đó.

OP01.1 đã chốt bộ bảng lõi và khóa logic. Fixture đo truy vấn khi đổi
metadata, đổi segment/reset counter, thiếu mẫu và kill/reopen. CP0 xác
minh DDL, kiểu lưu và chỉ mục, benchmark chốt ngân sách đĩa/retention.
NB02 có checkpoint riêng cho snapshot toàn fleet, payload khớp server,
ACK, retry, hai đích khác chu kỳ và quota. Fixture kill/reopen kiểm phục
hồi process; power-cut eMMC/SSD là gate riêng của target. Lượt chốt này
cập nhật thiết kế. Triển khai source và test OP01.1/NB02 theo phạm vi
duyệt tương ứng.
