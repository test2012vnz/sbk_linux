# Bảng dữ liệu history v1 — đề xuất để xem trước

Ngày: 08/12/2026. Trạng thái: **đề xuất, chưa chốt contract/schema và chưa
triển khai**. Các chu kỳ, retention và quota bên dưới là mặc định đề nghị cho
OP01; không phải cấu hình đang chạy hoặc cam kết capacity của board.

Bản xem xét dạng Excel hiện tại:
[bảng dữ liệu thiết bị v3 cùng danh mục/mapping/quy tắc](../../outputs/op01-three-tables-20261208-r1/Bang_du_lieu_thiet_bi_v3.xlsx).
V3 có26 sheet, giữ nguyên23 sheet cũ của v2 đã gộp dòng đồng hồ, gồm các
nhóm Aquarius, nước nóng, charge controller và chiếu sáng theo
`sunspec_api_format_solarbk_padded.xlsx` do người dùng chỉ định. Các bảng
thiết bị vẫn có587 dòng định nghĩa sau khi gộp34 trường chung của đồng hồ model
203/210 thành một dòng mỗi trường. `Dong_ho_AC` còn46 dòng, gồm34 trường chung
và12 trường biểu giá riêng của210. Giữ đủ80 cặp model/field, tham chiếu và ghi
chú nguồn theo từng model. Số dòng gốc đã mở rộng là594 từ32 model trong34
sheet nguồn, gồm field/khối/list và các path con; sau gộp còn560 dòng nguồn,
cộng27 đề xuất ext.* của v1 giữ riêng ở `Mo_rong_v1`. `Doi_chieu_model` vẫn
giữ số trường gốc203=34 và210=46. Các bản v2 và v1 được giữ nguyên.

Ba bảng bổ sung được người dùng duyệt ngày08/12/2026:

- `Thong_so_chuan`:120 định nghĩa, gồm45 PointId hiện có được giữ nguyên
  ID/unit/instance và75 đề xuất ext.* chưa đăng ký. Có kiểu/precision, dấu,
  identity/kênh, mức cần thiết, rule, policy/retention và cột duyệt/ý kiến.
- `Mapping_model`:621 cặp model/field riêng biệt, gồm594 dòng nguồn đã mở
  rộng và27 đề xuất v1. UUID là model payload, không phải hãng hoặc model
  phần cứng. Có229 descriptor ứng viên còn chờ xác minh,347 dòng chờ
  descriptor và45 credential/command/container không lưu telemetry. Các
  alias203/210 là hai mapping nguồn cùng tham chiếu descriptor chung, không
  nhân đôi danh mục chuẩn hay bảng `Dong_ho_AC`.
- `Quy_tac_tong_hop`:14 ruleR00–R13 cho gauge, power, PF/ratio, counter,
  counter ngày, state, bitmask, metadata, config, command, secret, container
  và cực trị. Quy định coverage/TTL, reset/rollover, precision, cửa sổ UTC,
  ngày theo timezone và tránh cộng PCC với nhánh con hoặc nguồn dự phòng.

Rule/policy/retention giữa ba bảng liên kết bằng công thức; `Chinh_sach` là
nguồn retention dùng lại. Tra descriptor thiếu/trùng trả trạng thái lỗi rõ,
không lấy dòng đầu. Không lưu không biến thành0 ngày hợp lệ. C/F cần flag
đơn vị đã xác minh; độ chênh nhiệt không dùng offset nhiệt độ tuyệt đối.
Lưu lượng ghi m3, counter mâu thuẫn unit và version803/804 giữ chờ xác minh.
Sửa descriptor cần rà lại hệ số/offset và instance. Các sheet thiết bị cũ
giữ nguyên làm nguồn đối chiếu, không tự đổi theo policy đề xuất mới.
Workbook không đăng ký PointId, sửa profile, bật writer hay apply cấu hình.

Rà soát cấu trúc lưu sau yêu cầu nhiều đích:
[đề xuất history và delivery](../architecture/telemetry-storage-proposal.md).
Khuyến nghị ba lớp live/history/delivery, history dùng bảng chung và ID số
tham chiếu metadata; outbox lưu theo packet/record tự đủ thông tin để replay,
progress/ACK riêng từng đích. Query/index, export, quota, sizing và benchmark
gate được mô tả trong tài liệu đó. Giữ schema archive/event hiện có; chưa
khóa DDL, partition/compression hoặc nhận2GiB là đủ cho retention đề nghị.

Mục 3 và mục 5 ghi cấu hình thử nghiệm mới nhất cho danh sách điểm và thời
gian giữ. XLSX v3 là bản đối chiếu định nghĩa field và mapping. Lịch gửi
server/SCADA và outbox áp dụng theo cấu hình từng đích ở mục 8.

Mỗi bảng giữ UUID/field, kiểu/đơn vị nguồn, ô tham chiếu, phân loại và policy
history đề xuất. Khối bơm/bồn/sensor có path suy luận được đánh dấu cần packet
đối chiếu. `Doi_chieu_model` ghi803/804 đổi nghĩa theo firmware, các tiêu đề
403/64117/903 không khớp tên sheet và UUID904 chỉ có trong index. Không tự sửa
wire contract, đoán đơn vị hay nhận mọi model/field đã được gửi. Field password
chỉ có định nghĩa tên, bị loại khỏi history/export; lệnh không dùng để replay.

Có inventory nhiều hãng, assignment nhiều PCC, policy chung và trường
metadata/time/quality. Dòng inventory là ví dụ; mapping canonical/profile và
policy còn chờ chốt. Chỉnh workbook không tự apply hoặc duyệt source/schema.
SHA nguồn giữ nguyên
`2b67d04f1e787f4b75c1ecef20d2fce5a5b63bc48763ba02e04e660704cb0e52`;
XLSX v3 SHA
`07fa814391ed7a498c24144cf6693f8452f03b4971bf71547d73e1951c40bb2c`.
Evidence `build/evidence/op01-three-tables-20261208-r1/verification.json`
và `final-reopen.json`:26 sheet, đầy đủ coverage model/field,23 sheet cũ
bảo toàn typed cells/formula/style/dimensions/native features. Kiểm formula,
style/print/XML-order/error-cache đạt; thử policy/rule, retention45/trống/0,
descriptor thiếu/trùng và credential guard trên bản trong bộ nhớ rồi khôi
phục. Hex PointId lưu đúng text theo typed readback; preview engine có thể
hiện dạng số. Không có kiểm native Excel, VM hoặc implementation OP01.

## 1. Mục tiêu và nguồn dữ liệu

Lưu telemetry có định danh và quality để vẽ lịch sử, tổng hợp và truy vết.
Manager là owner history. Nguồn là canonical point/snapshot đã validate;
không mở thêm transport để đọc lại thiết bị. Journal sự kiện OP02, archive
replay IEC104 và MQTT outbox giữ owner/DB/policy riêng.

Căn cứ: [catalog point](../../libs/domain/include/sbk_edge/domain/point_catalog.def),
[snapshot](../architecture/device-snapshot.md),
[feedback BESS](../architecture/storage-feedback.md),
[roadmap mục 8.2/19.3](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) và
[kế hoạch OP01](op01-history-writer-plan.md).

## 2. Những trường cần lưu

Đây là cấu trúc logic. Metadata/binding được lưu riêng và tham chiếu bằng ID
để không lặp chuỗi dài trên từng sample. DDL SQLite, encoding số nguyên và
index sẽ chốt sau khi người dùng duyệt contract dữ liệu và benchmark.

| Nhóm | Trường logic | Mục đích và quy tắc đề xuất |
| --- | --- | --- |
| Metadata DB | `schema_version`, `store_id`, `site_id` nếu đã provision, `created_utc_ms` | Version độc lập DB history, định danh kho/công trình; không tự dựng site identity; version tương lai fail closed |
| Định danh chuỗi | `series_id`, `device_id`, `identity_generation`, descriptor point/version và `instance` | Descriptor chuẩn tham chiếu PointId đã phát hành; phân biệt thiết bị/point và việc thay thiết bị, không dùng vị trí trong danh sách |
| Ngữ nghĩa chuỗi | `catalog_version`, `profile_id`, `profile_revision`, `profile_hash`, `unit`, `value_kind`, `sign_convention` | Giữ cách hiểu giá trị tại thời điểm lưu; lấy từ contract đã xác minh, không tự gán unit/dấu |
| Metadata thiết bị/role | Vendor/model/firmware nếu biết, device kind, measurement point/scope và role binding/version | Metadata allowlist có giới hạn; một role type có nhiều assignment, tham chiếu nguồn inventory/config tin cậy; không lặp trên mỗi sample và không trở thành nguồn cấu hình thứ hai |
| Binding nguồn | `binding_id`, `runtime_epoch`, `config_revision`, `source_schema_version` | Theo dõi nguồn cấu hình và phiên Runtime; thay binding tạo đoạn mới |
| Identity observation | `snapshot_sequence`, `point_id`, `instance`, `sampled_mono_ns` nếu có | Phát hiện duplicate/out-of-order; monotonic chỉ có nghĩa trong clock domain/epoch đã xác định |
| Thời gian observation | `observed_utc_ms`, `observed_mono_ns`, `clock_epoch`, `clock_generation`, `timestamp_basis` | UTC trusted tại admission; không dùng giờ flush làm giờ dữ liệu |
| Thời gian sample | `sampled_utc_ms` nếu chứng minh được ánh xạ, tuổi mẫu tại admission | Phân biệt lúc đo với lúc quan sát; thiếu phép chiếu đúng thì để trống, không dựng lại giờ |
| Giá trị | `value`, kiểu gauge/counter/state hoặc bitmask | Gauge hữu hạn; state/bitmask có miền; mã hóa numeric tường minh, không payload tùy ý |
| Chất lượng | `point_quality`, `time_quality`, validity/age policy reference | Giữ good/stale/communication_error/... theo domain; quality lỗi thì value NULL |
| Chính sách | `policy_version`, `record_kind` | Theo dõi chu kỳ/TTL/retention đã áp dụng và periodic/change/quality-change |
| Truy vấn | `record_sequence` nội bộ kho | Cursor tăng ổn định, tách snapshot sequence của Runtime |

Đơn vị W/Wh/V/A/Hz/percent/degC lấy từ catalog. Chuyển kW/kWh ở lớp hiển thị;
không đổi đơn vị lưu âm thầm. Grid exchange hiện quy ước dương mua/âm bán;
EH12 battery power âm sạc/dương xả theo profile đã có. Profile khác phải có
semantic được xác minh trước, không suy dấu từ tên point.

Domain hiện cấp giá trị `double`. Với counter/bitmask, không được tuyên bố
giữ chính xác số nguyên vượt khả năng biểu diễn của nguồn; số nguyên vượt
2^53 hoặc không đúng miền phải báo unsupported/invalid theo contract đã chốt,
không làm tròn để tính điện năng. V1 không tự thêm một PointId mới cho giá trị
chưa có canonical source, kể cả tổng PV/toàn công trình.

## 3. Dữ liệu bật mặc định và cách tổng hợp

Chỉ bật point mà profile thực sự có và mapping đã validate. Không có BESS,
meter hay MPPT thì không tạo mẫu zero cho nhóm đó. Các chu kỳ là chu kỳ history,
không thay chu kỳ polling/control của Runtime.

| Nhóm dữ liệu | Các point đề xuất | Mặc định | Cách tổng hợp |
| --- | --- | --- | --- |
| PCC/lưới | P tổng, điện năng mua/bán, grid exchange nếu có nguồn | Summary 1 phút cho điểm đã chọn. U/I từng pha và tần số bật theo nhu cầu. | Gauge giữ min/max, trung bình theo thời gian valid, last và coverage. Sản lượng lấy theo counter. |
| Inverter | P AC tổng, điện năng phát tích lũy, nhiệt độ nội bộ nếu có. Operating/fault ghi khi đổi. | Ba chuỗi số đề nghị bật summary 1 phút trong đợt thử nghiệm. Daily counter nguồn bật khi có nhu cầu riêng. | Gauge như trên. Điện năng tổng lấy delta hợp lệ. Daily counter nguồn lưu last theo ngày của thiết bị. |
| BESS | P pin, SOC, operating state và fault nếu có. SOH và giới hạn sạc/xả bật theo nhu cầu. | Summary cho P/SOC đã chọn và ghi thay đổi state/fault. | P/SOC/limits dùng gauge. State/fault giữ thay đổi và thời lượng theo coverage. |
| Trạng thái/quality | operating state, fault/bitmask và chuyển đổi good ↔ lỗi | Ghi khi thay đổi; heartbeat5min chỉ khi còn observation mới, hợp lệ | Last, số thay đổi, thời lượng từng trạng thái và unknown duration; không lấy average mã lỗi |
| Q/S/PF và công suất từng pha | Các point tương ứng trong catalog | Opt-in; bật theo nhu cầu công trình | Min/max/last, thống kê theo semantic đã chốt; không coi trung bình PF là PF tính tiền điện |
| DC/MPPT | U/I/P từng MPPT/instance | Tắt mặc định; bật chọn lọc khi cần chẩn đoán | Gauge theo từng instance, không gộp các MPPT khác nhau |

Raw tắt mặc định trong cấu hình thử nghiệm. Khi chẩn đoán có thể bật P PCC,
grid exchange, P/SOC pin hoặc kênh khác đã chọn, với trần thử nghiệm tối đa
32 series toàn gateway. Danh sách cấu hình theo nhu cầu và dung lượng.

State/fault trong history chỉ biểu diễn telemetry. Alarm active/cleared/ack,
notification hoặc quyền acknowledge thuộc OP02/MX05 và API riêng; không tạo
một nguồn lifecycle cảnh báo thứ hai trong history.

## 4. Các bản ghi tổng hợp

| Trường | Ý nghĩa |
| --- | --- |
| `series_id`, binding/policy/time-context | Khóa và provenance; không trộn các nguồn có semantic khác nhau |
| `window_start_utc_ms`, `window_end_utc_ms`, `resolution` | Khoảng nửa mở `[start,end)`;1min/15min/day |
| `first`, `last`, thời điểm tương ứng | Giá trị đầu/cuối hợp lệ, không phải field được dùng để tự lấp gap |
| `min`, `max` | Cực trị của mẫu hợp lệ thực sự quan sát được |
| `weighted_value_ms`, `valid_ms`, `average` | Gauge: average = weighted_value_ms / valid_ms; valid_ms=0 thì NULL |
| `good_sample_count`, quality counts, `unknown_ms`, coverage | Phân biệt đủ dữ liệu/partial/unavailable; không đổi lỗi thành GOOD |
| `known_delta`, `counter_status` | Chỉ cho cumulative counter; có cờ discontinuity/reset/partial, không phải tổng các counter |
| `state_durations`, `transition_count` | Chỉ cho state; tập mã và output bị giới hạn, khoảng mất dữ liệu là unknown |
| `status`, `finalized_at_utc_ms` | Provisional/complete/partial/unavailable; không âm thầm sửa cửa sổ đã final |

Quy tắc gauge: giữ mẫu trong khoảng còn valid theo TTL của nguồn, cắt tại
mẫu mới hoặc hết TTL/biên cửa sổ. Không kéo giá trị qua mất kết nối. Summary
1min lấy từ các observation hợp lệ được nhận, không chỉ từ raw đã downsample.
15min/day cộng numerator và thời lượng hợp lệ của các cửa sổ con; không lấy
trung bình đơn giản của các average. Không tái đếm sample cũ chỉ vì snapshot
được đọc nhiều lần. Min/max là cực trị quan sát, không hứa bắt mọi transient.

Quy tắc counter: tính delta trong đoạn cùng identity/binding, đúng unit,
không reset hoặc gap quá giới hạn. Counter giảm thì đánh dấu discontinuity;
không tự nhận là rollover nếu profile chưa khai báo modulus. Daily counter
của thiết bị có chu kỳ reset riêng: v1 lưu last và status, không cộng nó theo
phút hoặc mặc định reset trùng ngày công trình. Counter tổng được ưu tiên
để tính known energy delta; phần thiếu không nội suy, không công bố billing.

Cửa sổ UTC1min/15min cố định. Ngày công trình dựa timezone IANA đã provision;
đề xuất `Asia/Ho_Chi_Minh` cho site tại Việt Nam, chỉ có hiệu lực khi đã chốt
site config. Lưu UTC start/end, timezone và policy version; ngày không bắt
buộc đúng24h cho mọi timezone. Chưa có timezone tin cậy thì không tạo báo cáo
gắn nhãn ngày địa phương. Thay timezone không viết lại lịch sử cũ âm thầm.

V1 ưu tiên `timestamp_basis=observation`: bucket theo thời điểm quan sát đã
trusted. `sampled_utc_ms` chỉ được điền khi có mapping đúng clock domain và
bao phủ mốc sample; API `project_utc` hiện tại không tự chứng minh phép chiếu
ngược. Không trộn sample-time và observation-time trong một aggregate. Muốn
nâng lên sample-time phải chốt adapter/time proof, không tự sửa TimeOwner.

## 5. Chính sách lưu mặc định đề nghị

| Tầng | Nhịp/điều kiện lưu | Mục tiêu giữ | Mục đích |
| --- | --- | --- | --- |
| Raw shortlist | Tắt mặc định. Khi bật thử, tối đa 1 mẫu/10s/series và 32 series. | Tối đa 24 giờ khi bật | Xem nhanh diễn biến khi chẩn đoán |
| Summary phút | 1 phút cho các point core đã chọn | Mốc thử 7 ngày. Đo thêm phương án 30 ngày. | Biểu đồ và đối chiếu vận hành gần đây |
| Summary15min | Tổng hợp từ phút | 180 ngày | Xu hướng dài hơn với ít row |
| Summary ngày | Gauge/state/counter đúng semantic; ngày site đã xác minh | 730 ngày | Báo cáo xu hướng và điện năng có quality |
| State/quality changes | Khi đổi; heartbeat5min từ dữ liệu mới | 30 ngày | Tra cứu các đoạn hoạt động/lỗi, không phải alarm ack |

Raw/summary được chốt theo admission deadline, không lấy mẫu cũ làm heartbeat
mới. V1 không reorder/backfill observation đã đến trễ; đếm/drop rõ. Sau khi
đóng cửa sổ chỉ commit aggregate hoặc partial/gap, không tạo kết quả GOOD
khi flush thiếu. Queue/transition storm bị bound; overflow phải có loss
indicator, không hứa lưu đủ mọi cạnh. Các retention ở bảng là **mục tiêu tối
đa theo tuổi**, có thể ngắn hơn do quota; query phải báo available-from/gap.

Prune tầng chi tiết chỉ sau khi aggregate liên quan đã commit bền vững hoặc
đã ghi rõ phần aggregate/gap bị mất. Không xóa input rồi công bố summary đủ
dữ liệu. Phần age/coverage/loss cần được kiểm qua kill/reopen và quota.

| Ngân sách | Đề xuất |
| --- | --- |
| Lab/native fixture | Tổng history DB/WAL/SHM256MiB, vùng test riêng; không tạo volume hoặc quota trong lượt lập bảng |
| Site ban đầu | Đề nghị trần2GiB gồm DB/WAL/SHM trên storage đủ điều kiện; chỉ áp dụng sau benchmark và chốt partition/production policy |
| Ngưỡng | Cảnh báo80%; bắt đầu prune sớm ở90%, hướng về75%; tuổi hết hạn vẫn được prune định kỳ |
| Thứ tự cắt do dung lượng | Raw cũ → summary1min cũ →15min cũ → state changes cũ → daily cũ; công bố actual retention |
| Khi không reclaim được | Dừng nhận ghi có status/gap/drop counter rõ; không mở rộng vô hạn hoặc dùng quota config/credential/outbox |

Page cap/`journal_size_limit` không phải hard quota tổng. Hard quota thực
phải đến từ filesystem/volume hoặc cơ chế đã kiểm, gồm DB/WAL/SHM; pruning
và checkpoint phải được benchmark để chứng minh reclaim. Không nhận2GiB là
đủ30 ngày cho mọi fleet.

Ví dụ tính row:60 thiết bị ×10 point ×1.440 phút/ngày =864.000 row summary
phút/ngày;30 ngày =25.920.000 row. Nếu giả định100 byte/row thì riêng tầng
này khoảng2,59GB, chưa tính các tầng khác và overhead nếu giả định chưa bao
gồm index. Đây chỉ là minh họa, chưa phải phép đo SQLite. Vì vậy cần benchmark,
chọn point/retention theo dung lượng và báo phần lịch sử đã cắt.

## 6. Dữ liệu không đưa vào history và lỗi phải biểu diễn rõ

Không lưu secret/token/key/raw configuration hoặc payload giao thức tùy ý.
Không lưu control command để replay. Không tự lưu raw tất cả MPPT và các
register không có canonical definition. Serial/model/profile metadata chỉ
lấy trường allowlist có ích và không dùng làm credential.

Sai quality giữ NULL và mã lỗi; stale giữ tuổi mẫu. Thiếu UTC trusted thì
không tạo row UTC giả hoặc giữ queue vô hạn để backdate sau; đếm mất dữ liệu
và ghi gap có đủ căn cứ sau khi nguồn giờ trở lại. Chưa xác định được UTC
đầu gap thì chỉ báo khoảng chưa biết/count, không dựng timestamp.

Duplicate identity + cùng nội dung không append lại; khác nội dung báo
conflict. Reboot/đổi thiết bị/profile/đơn vị/dấu chia binding/series segment;
không cộng xuyên các đoạn chưa chứng minh tương thích. Source sequence và
clock generation là hai loại định danh riêng, không thay thế nhau.

## 7. Mở rộng nhiều hãng, model và nhiều đồng hồ

Đây là bổ sung thiết kế theo yêu cầu người dùng, chưa phải capability đã có
đầy đủ trong Runtime/profile engine. Luồng đề xuất:

`Transport owner → profile/decoder → canonical snapshot → history writer`.

Phần đọc register/FC/word order/scale/sentinel/protocol riêng nằm ở adapter và
profile. History nhận descriptor và giá trị đã chuẩn hóa; không rẽ nhánh theo
hãng/model, không đọc raw register hoặc tự sửa dấu. Cùng đại lượng có cùng
point chuẩn và đơn vị, ví dụ hai meter A/B đều publish
`ac.active_power.total` bằng W, dù A cung cấp kW còn B cung cấp W. Ví dụ này
minh họa contract, không xác nhận register map của model cụ thể.

| Thành phần logic | Thông tin cần có | Quy tắc mở rộng |
| --- | --- | --- |
| Device inventory binding | ID logic, identity generation, kind; vendor/model/firmware nếu xác minh được, endpoint reference | Hãng/model là metadata; địa chỉ bus/IP/Unit ID có thể đổi mà không trở thành identity. Thay thiết bị thật tạo generation mới |
| Role binding theo thời gian | Role kind PCC/load/PV/BESS, scope/measurement point/group ID, device/point reference, effective boundary và config revision | Role kind là phân loại có nhiều assignment; measurement point có identity riêng. Lấy từ config authority, chỉ bật role mới khi validator/consumer đã hỗ trợ |
| Profile package/descriptor | ID/revision/hash, protocol, model/firmware compatibility, mapping và capability | Cùng hãng có thể cần nhiều profile cho firmware/map khác; chọn explicit/validate, không fallback đoán theo vendor |
| Point descriptor | Stable key/ID, namespace/version, kiểu giá trị, unit/dimension, sign, gauge/counter/state và aggregation policy | Point chuẩn giữ nguyên semantic/ID; point đặc thù phải được đăng ký và validate, không raw JSON tự do |
| Series binding | Device identity + point/instance + profile/semantic/policy context | Metadata immutable và sample tham chiếu series/binding; đổi semantic tạo đoạn mới, không ghi đè lịch sử |
| Samples/aggregates | Bảng logic chung ở các mục trên | Thêm device/model/point cùng kiểu đã hỗ trợ tạo metadata/row mới, không thêm bảng/cột theo hãng |

Point descriptor trong history là bản ghi provenance của catalog/profile tin
cậy, không phải registry cho người dùng nhập tùy ý để tự cấp quyền đọc/ghi.
Inventory, role và cấu hình gốc vẫn do Config owner giữ. Nếu source chưa có
metadata thì đánh dấu unknown/unavailable; không suy model/firmware từ một
giá trị đo hoặc tự dùng serial làm identity toàn cục.

Chọn policy lưu theo device kind + role + capability + point semantic; có
override hữu hạn theo thiết bị. Ví dụ các meter hãng khác nhau ở PCC cùng áp
policy PCC, meter ở nhánh tải áp policy nhánh tải. Không tự bật nhóm điện năng
export, ba pha hoặc MPPT nếu profile không có. Một pha/ba pha/số MPPT lấy từ
capability thực, không hard-code theo vendor hoặc điền channel thiếu bằng0.

History lưu riêng từng meter. Tổng hợp site phải có topology/measurement
selection đã validate: meter tổng và meter nhánh có thể đo chồng nhau nên
không cộng mọi `active_power.total` hoặc counter chỉ vì cùng đơn vị. Đổi CT/PT,
chiều lắp, role, scale/sign, thiết bị hoặc semantic profile phải có effective
revision/segment; không cộng delta counter hay gộp aggregate xuyên boundary
khi chưa chứng minh tương thích. Meter dự phòng cũng cần policy chọn nguồn,
không cộng cả nguồn chính và dự phòng.

Điểm đặc thù hãng có hai hướng: nếu cùng đại lượng chuẩn thì map về PointId
chuẩn; nếu là semantic mới thì đề xuất descriptor có namespace/version và
kiểu/đơn vị/giới hạn/cách tổng hợp tường minh. Unknown descriptor bị reject,
không tự thành GOOD. Catalog C++ hiện dùng enum PointId và profile đã có giới
hạn format/function/transport; cơ chế registry mở rộng động chưa được triển
khai. V1 history trước mắt hỗ trợ canonical descriptor đã đăng ký. Nếu cần
nạp point mới hoàn toàn mà không rebuild, phải chốt package registry theo MX02
và compatibility trước, không tự đổi PointId/IPC hoặc vượt scope OP01.1.

| Khi thêm thiết bị | Phần thường cần thay | Điều kiện nghiệm thu |
| --- | --- | --- |
| Hãng/model mới dùng protocol/encoding/point đã hỗ trợ | Profile package và inventory binding | Map đúng tài liệu model/firmware, golden scale/word order/sign/sentinel/identity, decode và history round-trip |
| Model có point đặc thù mới | Descriptor/catalog version + mapping; package registry nếu cần dynamic | Kiểu/unit/semantic/aggregation rõ, không trùng ID, old reader fail closed hoặc bỏ qua theo contract được chốt |
| Protocol hoặc encoding mới | Adapter/decoder dùng chung + profile/schema tương ứng | Boundary/lifecycle/bounds và regression của profile cũ; không hứa chỉ sửa JSON là đủ |
| Thêm meter cùng profile đã có | Instance cấu hình/role/binding | ID/endpoint không trùng, đúng bus owner, capacity và topology không cộng trùng |

Giữ profile device riêng với hardware profile board. Bản đầu kiểm hai meter
fixture có encoding/scale khác nhưng cùng canonical output, thêm một nguồn
có capability thiếu; kiểm policy/quality/round-trip. Thay generation/profile/
role phải giữ row cũ và ngăn aggregate/counter ghép nhầm. Trường hợp protocol
mới hoặc ghi điều khiển thuộc kế hoạch source riêng, không được suy là đã
hỗ trợ chỉ từ history/schema linh hoạt.

### 7.1. Một role có nhiều thiết bị và nhiều PCC

Cardinality cần hỗ trợ: một site có nhiều điểm đấu nối/điểm đo; một role kind
như PCC có nhiều assignment. Một điểm đo có thể có nhiều nguồn thiết bị với
quan hệ được khai báo. `role_kind=pcc` không được dùng làm khóa duy nhất của
thiết bị hoặc series.

Một scope có thể chứa một hoặc nhiều PCC theo contract, không mặc định mỗi
zone chỉ có một meter. Cùng điểm đo có thể được tham chiếu ở view zone và
view site, nhưng mỗi view phải có member set rõ để không đếm hai lần. Các
controller cùng tham chiếu một nguồn đo không tự có quyền cùng điều khiển
một actuator; arbitration/lease vẫn thuộc owner Runtime.

| Khái niệm | Identity/thông tin đề xuất | Quan hệ |
| --- | --- | --- |
| Site | `site_id` | Có danh sách measurement points/scopes/role assignments hữu hạn |
| Scope | `scope_id` và boundary/version | Phạm vi tổng hợp/điều khiển được định nghĩa; một site có thể có nhiều scope |
| Điểm đo/PCC cụ thể | `measurement_point_id`, vị trí/boundary và role kind | PCC-A/PCC-B là hai instance khác nhau cùng role PCC, không phải hai role type hard-code |
| Nhóm nguồn đo | `measurement_group_id`, member references, selection/aggregation policy | Một điểm đo có thể lấy từ một meter, một bộ chính/dự phòng hoặc các phần tử không chồng lấn đã xác minh |
| Assignment | `binding_id`, role/scope/point/group, `device_id`, PointKey/channel, source relationship, revision/effective boundary | Tách device identity khỏi vai trò; cùng device nhiều kênh phải có mapping rõ, không tạo transport owner thứ hai |

Ví dụ topology để minh họa:

| Điểm đấu nối | Scope | Thiết bị đo | Policy |
| --- | --- | --- | --- |
| PCC-A | zone-A | Meter101 chính + Meter102 dự phòng, có thể khác hãng | Chọn một nguồn hợp lệ theo policy đã xác minh; không cộng hai meter cùng đo một dòng điện |
| PCC-B | zone-B | Meter201 | Dùng nguồn đã bind và kiểm quality/age |
| Site summary | site | Effective source của PCC-A/PCC-B | Chỉ cộng khi cùng boundary báo cáo, độc lập/không chồng lấn và đủ điều kiện timestamp/quality |

Mỗi meter vẫn có history vật lý riêng. View theo PCC/zone/site tham chiếu
measurement binding và topology revision đúng thời điểm; metadata là bản
provenance immutable từ config authority, không là nguồn cấu hình thứ hai.
Aggregate nguồn thiết bị và aggregate derived của group/scope phải có origin
và member lineage riêng để query không cộng tiếp cả row gốc lẫn row derived.
V1 không tự suy topology hoặc cấp PointId mới cho mọi tổng derived.

Các policy cần khai báo tường minh:

- `single`: một nguồn đã bind.
- `select_one`: chính/dự phòng hoặc chọn nguồn; thứ tự, độ tin cậy, TTL,
  điều kiện chuyển và hysteresis phải chốt trước dùng. Mất chính không tự
  chọn bất kỳ meter còn online. Đối chiếu sai số không tự sửa số đo.
- `sum_non_overlapping`: cộng các measurement members cùng đại lượng/unit/
  sign đã chuẩn hóa, không đo chồng lấn và có timestamp skew trong giới hạn.
- `compare_only`: nguồn kiểm chứng độc lập, không tham gia tổng điều khiển.

Các tên policy trên là đề xuất contract, chưa phải enum/config đã triển khai.
Không chọn bằng thứ tự array hoặc cộng chỉ vì cùng role. Required member bị
stale/missing làm kết quả required unavailable theo policy; partial reporting
chỉ dùng khi cấu hình cho phép và phải thể hiện coverage/member thiếu. Không
gán0 hoặc dùng partial làm proof control đủ dữ liệu. Không cộng điện áp/tần
số các PCC khác nhau; U/f hiển thị theo điểm đo hoặc qua policy tham chiếu rõ.

Meter tổng/nhánh hoặc đường điện có topology thay đổi phải có selection theo
boundary/trạng thái được xác minh; không cộng tổ tiên và phần tử con. Đổi
scope/role/topology hoặc chuyển nguồn meter tạo context/segment mới. Counter
hai meter có baseline khác nhau không được trừ chéo khi failover. Điện năng
mua/bán giữ riêng từng PCC và chỉ gộp theo policy; net công suất toàn site
không thay các counter import/export hoặc giới hạn riêng từng đấu nối.

Ví dụ dương mua/âm bán: PCC-A=-10kW và PCC-B=+20kW thì net site=+10kW, nhưng
PCC-A vẫn đang xuất10kW. Nếu quy định hạn chế xuất tại mỗi PCC, tổng net dương
không chứng minh đạt tại PCC-A. Controller phải giữ measurement/actuator/
budget/lease và fail-safe đúng scope đã được nghiệm thu; history chỉ chuẩn bị
identity/context để lưu, không tự mở điều khiển multi-zone.

Đối chiếu source hiện tại: polling schema có danh sách device và role
`pcc/pv/pcs`; `project_evn_telemetry` đã duyệt nhiều PCC source, cộng công
suất và tạo một projection tổng. Đây là khả năng thấy trong code, chưa chạy
test ở lượt thiết kế. Nó không phải chứng minh đầy đủ topology multi-zone,
chính/dự phòng hoặc từng PCC control scope. Roadmap P1.1/GAP06 giữ phần mở
rộng multi-zone/topology riêng. Không đổi projection/register/IOA legacy để
nhét thêm PCC; nếu thêm view theo PCC cần contract versioned riêng.

Khi triển khai history, cần regression fixture ít nhất: hai PCC độc lập; một
PCC có hai meter chính/dự phòng; meter tổng+nhánh không cộng trùng; member
required stale; failover counter khác baseline; đổi binding/reorder danh
sách; công suất hai PCC trái dấu. Fixture chứng minh history/provenance và
tổng hợp được duyệt, không thay nghiệm thu anti-export multi-zone trên bench.

## 8. Yêu cầu gửi dữ liệu nhiều đích và lưu khi mất mạng

Người dùng xác nhận ngày08/12/2026: server hiện tại nhận một gói mỗi120s,
gồm dữ liệu của tất cả thiết bị. Các gói trong thời gian mất mạng phải được
lưu để gửi sau khi kết nối lại. Gateway còn cần kết nối các hệ SCADA khác,
mỗi đích có chu kỳ/format riêng và cũng phải giữ dữ liệu chờ gửi. Đây là yêu
cầu thiết kế đã nhận, không phải bằng chứng các đường gửi đã triển khai.

### 8.1. Owner và cấu hình từng đích

History OP01 do Manager sở hữu phục vụ query/export/aggregate. Connector sở
hữu adapter northbound và outbox/archive chờ chuyển giao. Không dùng retention
history như cursor xác nhận gửi, hoặc xóa history chỉ vì một server đã nhận.
Adapter nhận canonical snapshot có binding/quality/time hợp lệ, không mở lại
transport thiết bị. Chu kỳ capture/polling, history, đóng gói và retry độc lập.

| Đích | Chu kỳ/format yêu cầu | Trạng thái gửi độc lập |
| --- | --- | --- |
| Server hiện tại |120s, một gói chứa toàn bộ thiết bị theo format SolarBK hiện tại | Queue/outbox, sequence, retry và ACK riêng |
| SCADA-A | Theo cấu hình và contract giao thức/đối tác | Archive/outbox và cursor riêng cho đích đó |
| SCADA-B hoặc đích tiếp theo | Có thể khác SCADA-A về point, chu kỳ, aggregate và format | Không dùng chung ACK hoặc cursor với đích khác |

Các tên SCADA-A/B là ví dụ kiến trúc, không phải endpoint đã provision.
`destination_id` ổn định, phiên/generation và revision đích, profile version,
point selection, cadence, giới hạn payload/batch, retry/backoff, replay order,
quota/retention và ACK contract cần cấu hình có version do Manager quản lý.
Secret chỉ qua reference đến credential owner, không nằm trong record/log/export.
UUID model payload không thay thế identity đích hoặc hãng/model thiết bị.

Mỗi đích có hàng đợi logic, quota và progress riêng; một đích mất mạng không
được chặn các đích còn lại. Hàng đợi riêng không bắt buộc mỗi thiết bị hoặc
mỗi đích có một file DB. Chọn bố trí file/table sau benchmark, giữ một writer
owner mỗi DB và trần tổng DB/WAL/SHM. MQTT outbox và IEC104 replay giữ contract
adapter riêng, không suy ACK hoặc representation của giao thức này sang cái khác.

### 8.2. Ghi bền vững và gửi lại

Trong thiết kế mới, mỗi kỳ gửi tạo record cho đích tương ứng dù mạng đang
online hay offline. Record phải commit vào kho bền vững trước khi được coi
là queued hoặc được phép gửi. Lưu `destination_id/generation`, identity gói
hoặc record, sequence, profile/format version, thời điểm observation/gói,
source/binding provenance và nội dung nghiệp vụ bất biến hoặc reference bền
vững tương ứng. Không chỉ bắt đầu lưu khi socket báo lỗi, hoặc giữ queue RAM
rồi công bố đã lưu bền vững. Thiếu UTC/quality có policy rõ theo từng format,
không giả thời gian/mẫu GOOD để lấp một kỳ gửi.

Đối với format server hiện tại, giữ field/UUID/unit/timestamp contract và gói
toàn thiết bị; gửi120s không tự có nghĩa là average120s. Latest-value hay
aggregate từng field phải đối chiếu sender/backend trước chốt implementation.
Kích thước tối đa cần nghiệm thu theo fleet; không cắt field/thiết bị hoặc
tự chia gói khi backend chưa hỗ trợ.

Khi reconnect, tiếp tục từ progress chưa xác nhận của chính đích đó, có
deadline/backoff và budget giữa live/backlog. Retry giữ cùng identity và nội
dung nghiệp vụ, không thay bằng snapshot mới hoặc đổi timestamp thành giờ
retry. Frame/session sequence của giao thức có thể phải encode lại đúng
phiên mới; không replay nguyên byte frame cũ bất chấp contract giao thức.

ACK chỉ được áp dụng cho record/range đã cấp trong đúng destination/session.
Server hoặc SCADA phải có contract nhận trùng; sự cố sau nhận nhưng trước
commit cursor có thể tạo retry. Không nhận là exactly-once nếu chưa có proof
dedup đầu cuối. ACK transport chỉ mang ý nghĩa của transport; muốn xác nhận
đã lưu DB phía server phải có receipt/ACK ở mức ứng dụng tương ứng.

ACK của server không giải phóng record chưa ACK của SCADA. Đổi/xóa endpoint,
profile hoặc identity đích phải có policy backlog explicit: không chuyển
dữ liệu cũ sang endpoint/site khác hoặc encode lại bằng format mới ngầm.
Không lưu/replay control command trong luồng telemetry này.

### 8.3. Replay SCADA và giới hạn cần nghiệm thu

Lưu cục bộ và khả năng phía SCADA nhận lại lịch sử là hai contract phải kiểm
riêng. Đích có replay phải giữ timestamp/quality lịch sử và cách phân biệt
với live; đích chỉ đọc giá trị hiện tại cần kênh truy vấn/import history được
thỏa thuận, không đưa số đo cũ trở lại như giá trị đang sống.

Source hiện tại có [archive/replay IEC104](../architecture/iec104-northbound.md#replay-và-cursor-iec1044c)
cho peer đã provision, cursor theo ACK APCI và có thể hết hạn record chưa ACK.
Capture lab hiện có batch RAM trước flush, không phải proof mọi mẫu chờ đã
bền vững. Không gọi đường này là đáp ứng đầy đủ yêu cầu multi-destination,
server120s hoặc mất nguồn; không đổi contract/format DB đó trong lượt thiết kế.

Thời gian giữ offline, backlog tối đa, ưu tiên, quota và xử lý đầy cần chốt
theo từng đích và tổng storage. Yêu cầu giữ/gửi lại được nghiệm thu trong ngân
sách đã cấp, không hứa thời gian offline vô hạn trên storage hữu hạn. Gần đầy
phải có metric/alarm; hết hạn/full/drop hoặc không admit được phải có trạng
thái và số đếm rõ, không âm thầm báo đã gửi/đã lưu đủ.

Kiểm thử tiếp theo tối thiểu: các đích khác chu kỳ/format; mất mạng riêng
từng đích; offline vẫn tạo gói đúng cadence; reconnect/duplicate/ACK mất hoặc
cũ; restart/kill sau append/send/ACK/commit cursor; slow receiver/queue full;
đổi profile/endpoint khi còn backlog; retention/quota và payload vượt trần;
source stale/UTC mất tin cậy; replay có timestamp đúng, không biến thành live.
Ghi riêng durability host/QEMU và power-cut storage target.

## 9. Những quyết định người dùng đang xem xét

1. Đồng ý nhóm core PCC/inverter/BESS và MPPT/Q/S/PF opt-in như bảng hay cần
   thêm/bớt point ngay ở v1?
2. Đồng ý tắt raw mặc định, bật có thời hạn khi chẩn đoán và thử giữ summary
   1 phút trong 7 ngày? Mốc 30 ngày, 15 phút/180 ngày và ngày/730 ngày phụ
   thuộc kết quả đo và quota.
3. Đồng ý lab256MiB; site2GiB là đề xuất chờ benchmark/storage, không phải
   phân bổ ngay trên board?
4. Đồng ý UTC observation-time v1, ngày theo timezone site, không billing và
   không ước lượng điện năng từ power khi chưa có counter tin cậy?
5. Đồng ý tách inventory/role/profile/point descriptor khỏi sample, history
   dùng cấu trúc chung và point đặc thù đi qua registry version hóa?
6. Đồng ý role kind có nhiều assignment; mỗi PCC có measurement point/scope
   riêng và nhóm nguồn đo dùng policy explicit, không auto-sum theo role?

Tài liệu này chưa cho phép sửa schema/source theo AGENTS. Sau khi chốt, cập
nhật kế hoạch exact API/file/test trước triển khai trong scope đã được duyệt.
