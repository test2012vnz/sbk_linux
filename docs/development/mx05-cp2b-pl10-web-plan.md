# MX05 CP2b · API và màn hình cảnh báo qua PL10

Ngày 10/12/2026. Người dùng đã duyệt và CP2b đạt LAB native. Dùng [MX05 CP2a native](mx05-cp2a-runtime-manager-plan.md#kết-quả-native)
và [PL10 HTTPS native](pl10-manager-https.md) làm baseline. Mục tiêu là
xem cảnh báo đang hoạt động, ACK theo quyền của tài khoản Web và kiểm
restart từng process trên Ubuntu VMware. Cảnh báo và ACK tiếp tục ở RAM
Manager. Database, lưu bền, board thật và OP01 để sau. Phạm vi là LAB
native x86_64, dùng HTTPS loopback hiện có.

## Luồng và quyền sở hữu

**SG33CX qua PTY → Runtime → worker cảnh báo Manager → PL10 HTTPS → Web.**
Runtime tiếp tục sở hữu bus và phát telemetry IPC. `Mx05AlarmService` giữ
lõi, occurrence và ACK. `sbk-edge-manager-web` đang là process riêng, tái
dùng HTTPS, cookie, `SessionAuthority` và executor PL10. Web đọc view và
gửi ACK qua IPC Manager có CURVE và thương lượng feature. Dùng một peer
riêng có quyền đọc cảnh báo và chuyển ACK. Đường pipe LAB của CP2a vẫn
dùng cho fixture. Cấu hình polling và ngưỡng 75/70 kW, delay 1/2 giây
tiếp tục lấy từ baseline CP2a.

| Tài khoản PL10 | Xem cảnh báo | ACK từng cảnh báo |
| --- | --- | --- |
| `viewer` | Có | Không |
| `operator`, `admin` | Có | Có, theo phiên hiện tại và danh tính đã provision tại Manager |
| `restricted` | 403 | 403 |
| Chưa đăng nhập, phiên hết TTL/idle hoặc đã bị thay thế | 401 | 401 |

- Thêm quyền `alarms.read` và `alarms.ack` theo bảng. Web suy ra account
  ID từ phiên đã xác thực. Manager chỉ nhận account ID do peer Web tin cậy
  chuyển qua IPC, đối chiếu bảng startup tối đa 16 account được phép ACK
  sang các `AlarmActorId` duy nhất. Validate ID trùng, không hợp lệ và
  actor bằng 0 khi startup. Tên hoặc mã actor trong body/header HTTP không
  cấp quyền. ACK qua pipe CP2a vẫn giữ actor bootstrap của fixture.
- Web kiểm quyền lúc nhận yêu cầu và kiểm lại đúng phiên ở lần bàn giao
  cuối cho IPC, sau khi qua executor. Lệnh đã bàn giao được xử lý trong
  deadline ban đầu, chặn thêm bởi hạn TTL/idle đã xác định từ phiên. Nếu
  logout hoặc login thay phiên trước bàn giao, lệnh bị chặn. Sau bàn giao,
  ACK có thể hoàn tất trong ngân sách còn lại dù phiên đã logout. Không
  chuyển cookie, mật khẩu hoặc session token qua IPC. Các ca kiểm phân
  biệt rõ hai thời điểm.
- ACK mang nguyên `manager_epoch`, `rule_id`, `occurrence_id` từ view.
  Manager kiểm lại deadline, peer được cấp quyền, actor đã provision và
  bộ ID ngay trước khi worker áp dụng. Handler IPC enqueue một lần rồi
  kiểm kết quả theo peer/transport session/request ID trên các lượt tick,
  giữ số pending hữu hạn. Không đợi future trên thread socket hoặc giữ
  session lock qua IPC. Client không gửi lại ACK khi timeout, mất reply
  hoặc đổi Manager instance. Đọc lại view để xác định ACK đã được ghi hay
  chưa. Yêu cầu mới từ người vận hành cùng bộ ID là idempotent.

## API và giao diện

| API đề xuất | Contract |
| --- | --- |
| `GET /api/v1/alarms/current` | View hiện tại với `manager_epoch`, `source_state`, `active` và `can_ack` theo quyền Web. `active` là `null` hoặc có `rule_id`, `rule_revision`, `occurrence_id` và `acknowledged`. Mẫu hợp lệ kèm công suất kW, tuổi mẫu và giới hạn tuổi thực. Nguồn Runtime mất vẫn trả 200 nếu Manager còn trả được view, với `source_state=unavailable`, công suất và tuổi mẫu `null`. |
| `POST /api/v1/alarms/ack` | Chỉ nhận JSON gồm `manager_epoch`, `rule_id`, `occurrence_id`. Epoch là chuỗi hex 32 ký tự, ID occurrence 64 bit là chuỗi thập phân nguyên dương để giữ chính xác trong JS. ACK đã áp dụng hoặc lặp hợp lệ trả 200 với `acknowledged` hoặc `already_acknowledged`. Epoch cũ hoặc occurrence không còn active trả 409. |

Hai route dùng `no-store`, không query; POST yêu cầu exact Origin, JSON
nghiêm ngặt và body tối đa 512 byte. Giữ lỗi 400 cho payload sai, 405 cho
sai phương thức, 429 cùng `Retry-After` khi vượt quota/hàng đợi, 503 khi
Manager hoặc feature không khả dụng và 504 khi hết budget. Route CP2b tắt
trả 404. Dùng budget tối đa 500 ms cho mỗi request, tính từ admission qua
executor và IPC đến worker. Giữ executor 2 worker/4 việc, limiter phiên
PL10 và queue MX05 8 slot. Mất phản hồi POST có thể xảy ra sau khi ACK
được áp dụng. UI đọc lại GET trước khi cho phép thao tác tiếp.

- Dùng trang **Sự kiện** hiện có cho mục **Cảnh báo đang hoạt động**. Hiển
  thị công suất khi mẫu hợp lệ, nguồn chưa sẵn sàng/mất kết nối, trạng thái
  chưa ACK, đã ACK và không có cảnh báo đang mở. Đợt này hiển thị view
  hiện tại, không biến các dòng demo hoặc nhật ký 7 ngày thành dữ liệu
  live. Nút ACK hàng loạt hiện có của demo không áp dụng vào MX05.
- Dùng lại đăng nhập/đăng xuất PL10. Nút ACK chỉ hiện cho phiên được phép,
  nguồn Manager còn sẵn sàng và occurrence chưa ACK. Chỉ hiển thị kết quả
  theo phản hồi backend và view đọc lại. Poll khoảng 1 giây khi trang mở,
  một GET đang chạy, có timeout/backoff. Tính thêm thời gian chờ request
  và thời gian trên màn hình bằng đồng hồ monotonic của trình duyệt để
  xóa kW hết tuổi. Khi mất Web hoặc
  Manager, xóa dữ liệu live và khóa ACK. Khi chỉ mất Runtime, giữ trạng
  thái cảnh báo mà Manager xác nhận và đánh dấu nguồn unavailable. Xóa
  view khi logout/401/403 hoặc đổi epoch. Hủy callback cũ theo generation
  khi rời trang/đổi phiên; không lưu view hoặc ACK vào localStorage.

## Phạm vi dự kiến sau duyệt

1. **Manager và IPC.** `apps/manager/config_ipc_lab.cpp`, worker và header
   `apps/manager/observability/`, adapter Manager riêng cho view/ACK bất
   đồng bộ. Dùng `Role`/`RequestContext` và client/server đang có trong
   `libs/ipc/{include/sbk_edge/ipc/manager_config,manager_config}/`. Thêm
   request/reply vào `schemas/ipc/manager_config/v1/manager_config.proto`
   ở tag mới, feature opt-in `mx05_alarms_v1`, scope các file
   `types`, `codec`, `projection`, `client`, `server` liên quan. Không đổi
   số tag hoặc quyền hiện có. Giữ schema/wire telemetry Runtime và polling
   v1. Peer v1 hiện có hoạt động như cũ. Cặp Web/Manager khác phiên chỉ báo
   chưa hỗ trợ cảnh báo khi thiếu feature. Khởi động/dừng adapter theo
   lifetime worker, đóng admission và thu các request đang chờ trước khi
   giải phóng owner.
2. **PL10 và UI.** `apps/manager/web/{https_main.cpp,session_authority.cpp,CMakeLists.txt}`,
   header SessionAuthority, adapter Web mới và `web_ui/web.html`. Bổ sung
   block `mx05` tùy chọn cho `schemas/manager-web-v1.schema.json`, route
   cho `schemas/api/manager-web-v1.openapi.json` cùng schema JSON view nếu
   cần validate độc lập. Giữ schema tài khoản, cookie, TLS, CSP, route
   capabilities và OTA hiện có. Khi option tắt, config trước đây vẫn dùng
   được. Không có migration dữ liệu ở CP2b.
3. **Đăng ký và fixture.** CMake của Manager, `tests/CMakeLists.txt` và
   `tests/pl10/CMakeLists.txt` theo target. Mở rộng các test tương ứng ở
   `apps/manager/observability/tests/`, `tests/unit/ipc/` và `tests/pl10/`.
   Gộp một fixture process CP2b từ PTY/Runtime CP2a và CA/session/Firefox
   PL10. Cập nhật đặc tả MX05, PL10 HTTPS và `SESSION.md` theo kết quả.

## Kiểm thử trên Ubuntu VMware

Pin đúng source, schema, dependency và flags của **cùng một** snapshot ghép
CP2a và PL10 trước build. Dùng một build native Debug cho nhóm target
Manager/PL10/Runtime/IPC/PTY, ưu tiên cache đã kiểm. Kiểm tra nhanh codec,
worker và session theo nhóm, rồi mới chạy process và Firefox. Firefox
headless dùng CA lab và giữ `acceptInsecureCerts=false`.

| Ca nghiệm thu | Bằng chứng cần có |
| --- | --- |
| Hiển thị xuyên suốt | Mô phỏng 65 → 80 → 72 → 65 kW. Cảnh báo xuất hiện sau delay, ACK hiện đúng, 72 kW giữ occurrence, 65 kW đủ delay thì view rỗng. Sentinel làm nguồn unavailable. Trang không hiện dữ liệu demo như cảnh báo live. |
| Quyền ACK | Viewer xem được và POST trực tiếp trả 403. Operator và admin đều ACK được trên hai occurrence khác nhau. Account restricted, mất phiên, Origin sai, actor giả và peer IPC ngoài allowlist bị chặn. Mỗi ca âm giữ nguyên ACK trong Manager. Bad ID, lặp, hết deadline và queue đầy có mã phản hồi đúng. |
| Cạnh tranh và mất reply | Hai phiên ACK cùng occurrence chỉ ghi một lần, giữ actor và thời điểm đầu. Kiểm logout/thay phiên trước bàn giao và ACK đã bàn giao trước logout. Mất reply thì lần GET sau cho biết kết quả, không tự gửi lại POST qua reconnect. |
| Runtime restart | Giữ Manager và Web sống. UI báo nguồn unavailable, giữ ID/ACK từ Manager. Sau reconnect, Runtime epoch mới có dữ liệu mới và clear đúng delay. |
| Manager restart | Giữ Runtime và PL10 Web sống. UI báo Manager unavailable rồi nhận view/epoch mới. Đợi mẫu cao đủ delay và kiểm cùng số occurrence, token epoch cũ trả 409. Phiên Web vẫn hoạt động. |
| PL10 Web restart | Giữ Manager và Runtime sống. Cookie cũ trả 401. Đăng nhập lại thấy cùng occurrence và ACK trong Manager. Firefox xóa view cũ trên logout/expiry, không nhận callback của màn hình/phiên trước. |
| Hồi quy và teardown | Chạy MX05 CP2a, Manager config codec/transport, PL10 session/HTTPS/capabilities và OTA opt-in smoke nếu chạm đường dispatch dùng chung. Kiểm flag tắt, peer cũ, stop khi có ACK pending và các process được reap. Release smoke và sanitizer tập trung vào parser, pending/queue và stop. Ghi riêng kết quả TSan theo runtime thực dùng. |

**Điều kiện chốt CP2b native** là API và Firefox có bằng chứng của các ca trên,
quyền được cưỡng chế ở backend và cả ba restart có oracle riêng. Lưu log,
JUnit, trace view/ACK theo epoch, kết quả Firefox và hash source/binary.
Giữ cache incremental. Sau khi các process dừng và archive đã đối chiếu
checksum trên Windows, dọn transfer, scratch, profile Firefox và key/CA
LAB tạm. CP2b là mốc Web trong RAM của MX05. Phần lưu bền có cổng nghiệm
thu riêng.

## Kết quả trên Ubuntu VMware

| Kiểm | Kết quả |
| --- | --- |
| API native Debug | `mx05-web-api-process` đạt 1/1, 30,51 giây. Viewer và restricted bị từ chối ACK. Operator và admin ACK được, hai request đồng thời chỉ ghi một ACK. Epoch Manager cũ trả 409 với `stale_manager`. Cookie Web cũ trả 401. Runtime restart giữ nguyên occurrence/ACK. |
| Firefox | Firefox 130 với CA LAB và `acceptInsecureCerts=false`. Thấy cảnh báo live, viewer không có nút ACK, operator ACK và UI đọc lại đúng khi fixture bỏ phản hồi POST. Kiểm đủ restart Runtime, Manager và PL10 Web, clear và logout. |
| Hồi quy | CP2a process, worker và adapter IPC đạt. Manager config 110/110 unit, process cũ và checksum descriptor đạt. PL10 5/5 CTest khi bật MX05, 1/1 HTTPS process khi tắt tính năng và hai route cảnh báo trả 404. |
| Build tối ưu và sanitizer | Smoke API đạt với các đơn vị biên Manager/Web biên dịch lại `-O2 -DNDEBUG`, liên kết dependency Debug đã pin. ASan/UBSan worker và adapter đạt. GCC TSan chưa có kết quả hợp lệ. Worker thoát 139 và chương trình thread/join tối giản dừng trước main với lỗi runtime mapping, exit 66. |

Native x86_64 trên VMware Ubuntu 22.04.5, userland Ubuntu 24.04.5 và
GCC 13.3.0. Snapshot riêng ghép đúng phần CP2a/CP2b và baseline PL10 đã pin.
Rebuild lại object dự án sau khi phát hiện cache sao chép còn object
storage không khớp source. Build kết hợp live Windows với OP02, dependency
PL10 đang thay đổi và OTA opt-in nằm ngoài kết quả này. Không chạy board.
Đã đối chiếu checksum archive và 40 tệp bằng chứng. Trong 56 đầu vào
Windows được đối chiếu lúc bàn giao, 55 khớp snapshot. File test shutdown
PL10 là khác biệt được ghi trong manifest.
Đã dọn 3,33 GiB scratch/profile Firefox trên VM và bốn đầu ra tạm Windows.
Cache native gốc và cache PL10 được giữ.

[Contract triển khai](../architecture/mx05-pl10-web-lab.md) ·
[Tóm tắt bằng chứng](../../build/evidence/mx05-cp2b-20261210/summary.json) ·
[Archive native](../../build/evidence/mx05-cp2b-20261210/mx05-cp2b-native.tar.gz).
