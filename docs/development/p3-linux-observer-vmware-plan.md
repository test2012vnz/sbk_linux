# P3 · PL10 đọc trạng thái cổng Linux trên Ubuntu VMware

Người dùng đã duyệt triển khai ngày 10/12/2026 và để phần board thật cho
đợt sau. Xem [hành vi đã triển khai và kết quả](p3-linux-ports-vmware.md).

Đầu ra là luồng chỉ đọc **Linux → Runtime → IPC → Manager HTTPS → PL10**.
Một bộ binary chạy được các profile **1 RS485/1 Ethernet, 2/2 và 3/4** bằng
cấu hình. Thử bằng cặp veth và PTY do bài kiểm tạo. PL10 hiển thị từng ID cổng,
trạng thái đã quan sát, tuổi dữ liệu và nhãn **Linux · lab VMware**. Tuyến mô
phỏng PL10 hiện có tiếp tục phục vụ fixture cũ. Giai đoạn này nghiệm thu
phần quan sát thuộc P3, còn bootstrap production đầy đủ và các gate target
được theo dõi ở [kế hoạch P3–P5](production-build-plan.md#p3--backend-linux-thật-và-production-bootstrap).

## Ranh giới kỹ thuật đã rà trong source

- [Registry](../../libs/domain/src/hardware_registry.cpp) hiện ràng buộc
  adapter, danh tính và provenance mô phỏng. Cần chế độ quan sát riêng được
  chọn bởi composition tin cậy, cùng phép kiểm danh tính và quyền như chế độ cũ.
- [Linux netlink](../../platform/linux/src/netlink_ipv4.cpp) hiện lấy `IFF_UP`
  làm trạng thái quản trị. P3 cần quan sát carrier riêng. Một cổng đã bật vẫn
  có thể mất link. Thành phần quan sát dùng Netlink chỉ đọc để Runtime không
  kéo theo những thao tác cấu hình thuộc net-agent.
- [IPC runtime read](../../libs/ipc/include/sbk_edge/ipc/query.hpp) có sẵn
  owner query, ACL và immutable `RuntimeReadSource`. Validator, projection và
  [Web PL10](../../web_ui/web.html) còn giả định provenance mô phỏng. Cần cập
  nhật đồng bộ IPC, API và UI cho đầu vào Linux đã thương lượng. Giữ các giới
  hạn và quyền đọc trong [contract PL10](pl10-capabilities-web-api.md).

## Hành vi đề xuất

**Cấu hình và quyền sở hữu.** Dùng schema `hardware.json` v1 đang có, với
`environment=lab`, Ethernet khớp tên hoặc MAC, và RS485 dùng khai báo
`linux_termios`/`kernel_rs485`. `of_path` để dành cho đợt board. Khi chỉ quan
sát serial, khai báo direction là kỳ vọng của profile, chưa xác nhận kernel
hỗ trợ direction. Chạy executable Runtime quan sát riêng, bật rõ trong build
development. Composition chọn chế độ và danh sách tài nguyên lab được cấp
quyền. Cấu hình chỉ khai báo ánh xạ, không cấp quyền mở thiết bị tùy ý. Runtime
sở hữu snapshot, Manager chỉ đọc IPC. Phạm vi không bao gồm gửi frame Modbus,
ghi thiết bị, sửa cấu hình mạng, OTA hoặc bật variant production.

| Đầu vào | Runtime quan sát | PL10 hiển thị |
| --- | --- | --- |
| Ethernet | Đọc dump và thông báo link bằng rtnetlink. Gắn binding theo namespace, ifindex và dấu hiệu nhận diện từ interface đã khớp. Kiểm lại danh tính trước khi xuất snapshot. | Tách `admin up/down` khỏi carrier `up/down/unknown`. Veth có carrier chỉ chứng minh trạng thái link do kernel báo trong lab. |
| RS485 | Xác minh node serial trong mount lab riêng. Dùng metadata/descriptor chỉ để nhận diện, đối chiếu kiểu, danh tính và nguồn khai báo. Các ca dùng PTY được fixture cấp phát. | `Node hiện diện`, `Không tìm thấy` hoặc `Chưa xác minh`. Giữ nhãn PTY và trạng thái direction chưa kiểm. Quan sát node không suy ra truyền/nhận hay thiết bị phản hồi. |
| Cổng lỗi hoặc quá hạn | Một phép đọc lỗi, timeout, mất binding hay mất sự kiện phải vô hiệu giá trị hiện tại. Gắn tuổi từ thời điểm kernel được quan sát và giữ nguyên tuổi khi phục vụ cache. | Hiển thị unavailable/unknown hoặc cũ với lý do phù hợp. Không tô xanh bản ghi cũ và không đổi cổng lỗi thành số 0. |

Thiếu cổng bắt buộc khi khởi động thì từ chối publish registry, Web báo chưa có
inventory và log Runtime chỉ rõ ID logic. Thiếu cổng tùy chọn vẫn giữ hàng
cổng đó trong snapshot ở trạng thái unavailable. Hai selector trỏ cùng một
interface/node bị từ chối, kể cả khi một khai báo là tùy chọn. Link xuống/lên
trên cùng binding chỉ tăng `status_revision`. Node/interface bị thay dưới
cùng tên, sự kiện xóa hoặc overflow làm mất đảm bảo danh tính buộc hạ trạng
thái về unavailable. Ngoại trừ thay đổi link trên binding đang được chứng
minh, khôi phục binding bằng restart có đối chiếu profile và epoch mới. Không
tự thay cổng đang chạy. Giữ `ready_for_control=false` trong toàn bộ đợt.

## Triển khai và tương thích

| Checkpoint | Thành phần và tệp dự kiến | Điều kiện qua |
| --- | --- | --- |
| P3 CP0 · Hợp đồng | Ghi contract của nguồn quan sát, binding, failure, deadline và giới hạn RAM trên fixture. Chốt handshake và enum trước khi sửa `schemas/ipc/runtime_read/v1/`, `schemas/api/` và option khởi động Web. Kiểm khả năng tạo netns/veth, PTY, chạy UID thường và Firefox có trust CA. | Có ví dụ payload hợp lệ và bị từ chối, kế hoạch rebind, mẫu profile và phép đối chứng độc lập từ kernel. Thiếu điều kiện môi trường được báo riêng. |
| P3 CP1 · Linux → Runtime | Thêm adapter quan sát riêng trong `platform/linux/` và fixture trong `tests/unit/platform/`. Tách xác thực binding cụ thể theo chế độ trong `libs/domain/` và đưa nguồn mới vào `apps/runtime/` qua composition developer riêng. Dùng lại loader `libs/config/`, epoch và immutable registry/status. Đăng ký target/test opt-in tại các CMake leaf. | Test component đạt lookup, trùng đích, loại thiết bị sai, lỗi permission, thay identity, hành vi required/optional, age/deadline, stop/join/cleanup. Kiểm build graph target mới chỉ link nguồn Linux trong đề xuất và không gọi mock để lấp dữ liệu thiếu. |
| P3 CP2 · Runtime → PL10 | Dùng query-only UNIX IPC với CURVE/ZAP hiện có. Bổ sung capability thương lượng ở minor kế tiếp, thêm field protobuf tùy chọn cho provenance/observation sau các tag đã phát hành. Phạm vi dự kiến `libs/ipc/` gồm codec, validation, projection, tuổi, transport và tests. Manager tái dùng `HardwareCapabilities`, quyền `hardware.read`, TLS và executor tại `apps/manager/web/`. Bổ sung `GET /api/v2/hardware/capabilities` và schema v2. Cập nhật chế độ nguồn chọn rõ trên `web_ui/web.html` và fixture `tests/pl10/`. | Manager lấy snapshot từ Runtime thật trong VM, Firefox thấy đổi carrier trên đúng ID, thấy PTY ở trạng thái chỉ quan sát, thấy unavailable khi Runtime dừng và kết nối lại sau restart. So kết quả byte/field quan trọng của v1 và kiểm quyền trên cả hai đường. |
| P3 CP3 · Chốt VMware | Dùng build độc lập của PL10/P3, manifest source và compiler/dependency. Ghi cách build/chạy vào tài liệu Runtime/IPC và PL10, cùng OpenAPI/schema thực tế. | Debug và smoke Release trong phạm vi, ASan/UBSan cho parser/binding/lifetime và Clang 19 TSan cho worker, publish và stop. Có log CTest, Firefox, hash và cleanup. |

`hardware.json`/JSONL v1 và config Web hiện có không cần migration. Cấu hình
Web mới chọn nguồn Linux tường minh lúc khởi động và yêu cầu feature IPC mới.
Peer v1 thiếu feature phải nhận trạng thái lỗi có nghĩa, không nhận payload
Linux gắn nhãn mô phỏng. Cặp Runtime/Manager v1 tiếp tục trả đúng JSON v1.
JSON v2 giữ ID, epoch, generation, revision và age, bổ sung nguồn quan sát
có kiểu, `carrier` và trạng thái node. Dùng `hardware-capabilities-v2.schema.json`
riêng vì v1 khóa tập trường. UI chọn rõ nguồn, khi nguồn Linux mất thì hiện
unavailable thay vì tự chuyển sang nguồn mô phỏng. Giữ no-store, quyền đọc,
quy tắc TLS loopback và giới hạn response cũ. IPC/API chỉ xuất ID logic và
trạng thái, giữ path/MAC/selector và khóa trong phạm vi owner có quyền.

## Kiểm thử native trên VMware

Ubuntu 22.04 VMware, dùng toolchain native đã nghiệm thu PL10 và rootfs Noble
chỉ đọc nếu cần. Build tree riêng, cache dependency và host protoc kiểm hash.
Tái dùng cách tạo namespace đối chứng từ [net-agent lab](net-agent-lab.md)
trong phạm vi fixture. Launcher tạo veth, `/dev/pts` riêng và loopback trước
khi chạy Runtime/Manager bằng UID thường. Chỉ fixture có quyền thay link
trong namespace; quan sát trước/sau xác nhận interface, route và policy ngoài
namespace giữ nguyên. Nếu VM thiếu quyền tạo namespace, ghi CP2 chưa đạt và
chỉ giữ kết quả unit đủ điều kiện. Không chuyển bài kiểm sang mạng đang dùng.

| Nhóm | Kịch bản và kết quả cần thấy |
| --- | --- |
| Topology | Cùng Runtime/Manager binary chạy ba profile 1/1, 2/2, 3/4 và thêm 2/2 với IPC query-only `low_memory_256_mib`. Đảo thứ tự JSON, ID và ánh xạ vẫn đúng. Không suy kết quả thành số đo RAM board. |
| Ethernet | So với `ip -j link` trong namespace và trạng thái đầu peer. Bật cổng nhưng hạ peer phải hiện admin up, carrier down; đổi carrier chỉ cập nhật đúng hàng. Xóa và tạo interface cùng tên phải xuất mất binding cho tới restart có đối chiếu. |
| Serial và khai báo lỗi | So metadata `/dev/pts` với fixture. Kiểm file thường, selector ngoài mount lab, đóng PTY, trùng node qua alias, thiếu cổng bắt buộc/tùy chọn. Không có ca nào nhận PTY là RS485 đã truyền. |
| Freshness và lifecycle | Dừng xuất mẫu bằng lỗi có điều khiển, đóng Runtime và restart cùng profile. Snapshot quá 1 giây và quan sát cổng quá 600 ms bị loại theo age hiệu lực; đọc cache không làm mới age. Đo đổi carrier tới UI, mục tiêu lab trong 3 giây khi pipeline đã sẵn sàng. Đo recovery khi đã vào backoff, mục tiêu trong 8 giây; báo rõ số đo và pha timeout. Đổi epoch không dùng lại trạng thái cũ. |
| Auth và tương thích | Browser Firefox dùng CA lab có xác minh. Thiếu phiên `401`, thiếu quyền `403`, sai peer không cấp snapshot và request sai không làm lộ inventory. Giữ hồi quy v1, JSONL import và kiểm old/new peer. Thử payload sai provenance, thiếu field bắt buộc, cursor lùi, kích thước vượt ngân sách và source unavailable. |

Tại CP1/CP2 chỉ build nhóm target bị chạm. Target và test có sẵn làm hồi quy
theo `tests/pl10/CMakeLists.txt`: `pl10-capabilities-unit`,
`manager-hardware-capabilities-process`, `pl10-web-session-unit`,
`pl10-https-auth-process`. Đề xuất bổ sung filter `^p3-` cho component,
process, compatibility và browser. Sau khi đăng ký test, dùng CTest
`--no-tests=error --output-on-failure` với filter rõ. Chưa thể chạy filter
`^p3-` trước khi có source và test tương ứng. Chốt Release/sanitizer một lượt
ở CP3 hoặc sớm hơn khi có finding cần soi, theo [quy tắc checkpoint](testing-checkpoints.md).

Sau mỗi checkpoint, lưu log, cấu hình đã làm sạch, baseline/commit và hash
source, toolchain, binary cùng kết quả actual/expected. Dọn namespace, PTY,
socket, credential, Firefox profile và file chuyển riêng sau khi hết process,
giữ build/cache còn dùng. Cập nhật `SESSION.md`. Báo cáo trong chat này.

Quyền cổng vật lý, mapping theo board, carrier/DE-RE/half-duplex, tốc độ và
timing RS485, boot cold, ABI target và triển khai Web qua LAN thuộc đợt board
sau. Trạng thái toàn hạng mục roadmap P3/PL10 phụ thuộc các gate target đó.
