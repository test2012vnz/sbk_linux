# API cấu hình WAN trên Manager

Manager cung cấp tùy chọn WAN IPv4 trên listener HTTPS của PL10.
Thành phần đã nối vào cấu hình khởi động `sbk-edge-manager-config-lab run-config`
và bản `sbk-edge-manager-web` Linux. Cần khai báo cấu hình ở cả hai tiến
trình. API nhận đúng một cổng đã có vai trò WAN. Mặc định Manager
cho phép ghi `network.json` schema 1. Tùy chọn `wan_write.schema2`
trong `run-config` của Manager bật nhánh schema 2. Bản Web Horus
thuộc lần tích hợp riêng.

[OpenAPI và schema](../../schemas/api/manager-web-v1.openapi.json) ·
[Kế hoạch kiểm thử](network-wan-write-plan.md).

## Gọi API

| Route | Quyền và kết quả |
| --- | --- |
| `GET /api/v2/network/wan` | Viewer, operator hoặc admin đọc cổng WAN và cấu hình đã lưu. Lưu header `ETag` nguyên dạng, kể cả dấu ngoặc kép. |
| `POST /api/v2/network/wan` | Admin gửi `Origin` trùng cấu hình HTTPS, `Content-Type: application/json`, `If-Match` và `Idempotency-Key`. Dùng một chuỗi 32 ký tự hex thường khác toàn số 0 cho mỗi thao tác. `202` xác nhận đã ghi nhận bền vững. `200` cho biết thao tác đã kết thúc. Cả hai trả về `Location`. |
| `GET /api/v2/network/wan/operations/{id}` | Cùng tài khoản admin đọc trạng thái, revision ứng viên và revision phục hồi sau khi ứng dụng hoặc Manager khởi động lại. |

`port_id` lấy từ GET. Chọn một trong hai cấu hình `ipv4` dưới đây.

```json
{"port_id":"eth_wan","ipv4":{"mode":"dhcp"}}
```

```json
{"port_id":"eth_wan","ipv4":{"mode":"static","address":"192.0.2.2","prefix":24,"gateway":"192.0.2.1","dns":["192.0.2.1"]}}
```

Static cho phép bỏ gateway hoặc DNS. Manager kiểm host/prefix, gateway,
DNS và xung đột với LAN theo loader mạng. Request JSON tối đa 2 KiB và
deadline HTTP 500 ms gồm thời gian xếp hàng. Backend kiểm lại quyền và
thời hạn session khi lấy việc khỏi hàng đợi. Tất cả route WAN dùng
`Cache-Control: no-store`. Client nên cách các lần poll khoảng một giây.

- `428` khi thiếu `If-Match`. `412` khi ETag không còn khớp. Khi nhận
  `412`, đọc GET trước khi tạo thao tác mới.
- `409` khi dùng lại key với nội dung hoặc tài khoản khác, đã có thao tác
  đang chạy hoặc cần can thiệp phục hồi. Nếu hai đường ghi cạnh tranh
  sau khi nhận `202`, ConfigOwner kiểm lại phiên bản và có thể kết thúc
  thao tác WAN ở `conflict`.
- `422` khi bundle mạng không hợp lệ. `503` khi thiếu baseline, nguồn
  dữ liệu hoặc cấu hình đang dùng không thuộc phạm vi hỗ trợ. Nếu
  POST bị timeout hoặc mất kết nối, hỏi operation ID, hoặc gửi lại
  nguyên key, ETag và payload từ cùng tài khoản.
- `no_change` giữ revision. `confirmed` có receipt và readback mới của
  revision ứng viên. `rolled_back` có revision phục hồi được áp và kiểm
  readback. Với `recovery_required`, giữ journal và store để chẩn đoán
  trước khi nhận thay đổi WAN tiếp theo.

GET v1 và v2 của Mạng giữ envelope hiện có. Dùng `GET /api/v2/network`
để đọc IPv4, gateway và DNS thực tế. ETag của WAN gắn với store, binding,
epoch, revision, generation và hardware profile. Đổi lease không đổi ETag.

## Khởi động lab

Provision riêng key CURVE bằng `sbk-edge-manager-config-lab wan-writer-key <key-directory>`.
Manager nhận `wan_write.public_key_file`, `wan_write.journal_directory`
và `network_reader_public_key_file` trong cấu hình `run-config`. Thư mục
journal riêng phải tồn tại, do UID của Manager sở hữu và có quyền
`0700`. Cấu hình Web thêm `wan_write` với `endpoint_directory`,
`public_key_file`, `secret_key_file` và `server_key_file`. Đường dẫn
đều tuyệt đối. Định danh reader của API Mạng và định danh writer WAN
có key khác nhau. Phân quyền CURVE áp dụng thêm vào session Web.

Composition lab hỗ trợ `serve-wan-v2` bằng cùng bộ key để kiểm schema 2.
Để nhận job schema 2, Manager cần baseline có confirmed version khớp
active, cùng readback còn hạn của net-agent. Lệnh `confirm` trong
fixture `serve-wan-v2` cũng kiểm proof trước khi đánh dấu baseline.
`run-config` cần baseline đã confirmed từ quy trình provision của
môi trường triển khai.

Để có baseline, chạy apply hiện có với net-agent có publish observation.
Workflow cần snapshot cùng version và hardware profile, có readback WAN,
LAN và resolver còn mới. Backend DHCP cũng hỗ trợ apply cấu hình tĩnh
trên cùng cổng. Cấu hình listener PL10 có thể bind đúng cổng LAN. Quyền
của Web chỉ cho phép gửi yêu cầu đến Manager. Quyền thao tác kernel và
resolver thuộc net-agent.

## Firewall và IPsec của schema 2

Manager ghi dấu băm của phần document ngoài IPv4 WAN vào journal trước
khi lưu ứng viên. CAS đối chiếu cả version và dấu băm khi lưu và phục
hồi. Giữ nguyên LAN, NAT, forwarding, ACL, protected prefix, tunnel và
credential reference. Journal có record schema 2 dùng envelope version 2.
Bản Manager mới đọc được cả journal version 1 và 2.

Sau ACK terminal trùng delivery, net-agent commit backend và đọc lại
firewall, route/XFRM và tunnel. Với tunnel bật, proof chỉ có khi CHILD
SA và selector đúng policy cùng với rule VPN đang mở. Với tunnel tắt,
net-agent kiểm guard còn đóng. Proof nội bộ gắn apply ID, full version,
hardware và phiên đã thương lượng. GET Mạng giữ nguyên biểu diễn HTTP
hiện hành. Schema 2 dùng cửa sổ apply 28 giây và apply phục hồi 29 giây.
Sau restart giữa thao tác, Manager yêu cầu proof của lần áp mới trước
khi trả trạng thái đã xác nhận hoặc đã rollback.

## Commit, xác nhận và phục hồi

ConfigOwner giữ nguồn persistent. Journal WAN lưu tối đa 16 record,
trần 64 KiB. Nó lưu bản sao chính xác của cấu hình IPv4 WAN trước khi
ghi ứng viên, cùng full version và danh tính thao tác. Bản sao này giữ
dữ liệu cần cho CAS rollback khi generation cũ đã được GC. Journal
được ghi bằng staging file, rename và fsync. Store vẫn dùng journal
commit sẵn có để xác định save nào thực sự đã hoàn tất.

Khi mở lại journal có record đã commit, Manager kiểm tra store ID,
binding ID và epoch trong version dự kiến, ứng viên và bản rollback.
Sai binding làm startup dừng trước khi chạy worker và để nguyên cả
journal đã commit lẫn staging file. Manager đồng bộ việc dọn staging
sau khi xác minh journal thuộc đúng store đang mở. Quy tắc này giữ
nguyên format journal v1/v2 và không yêu cầu di trú dữ liệu.

Ở bước lưu hoặc phục hồi schema 2, ConfigOwner kiểm lại admission lease
và các hàng rào reset/source maintenance ở ranh giới commit. Khi reset
được nhận sau lúc viết intent nhưng trước khi publish, binding đang active
giữ nguyên và thao tác ứng viên kết thúc với trạng thái hủy.

Worker gọi ConfigOwner save và apply cho đúng version. Với schema 1,
apply ứng viên có cửa sổ 14 giây và apply/readback phục hồi có cửa sổ
20 giây. Cả hai schema có thể đợi tối đa 14 giây để save bản phục hồi.
Receipt của site nội bộ và net-agent
phải được ConfigOwner chấp nhận trong cùng apply. Manager mới xác nhận
sau khi snapshot fresh cho thấy WAN và LAN dự kiến, cùng gateway và
resolver do net-agent xác minh. Với DHCP, readback cần lease còn hiệu lực.

Khi lỗi, net-agent hoàn tác tài nguyên đang thay đổi. Manager CAS trên
full version của ứng viên và lưu nhánh IPv4 WAN trước đó thành revision
mới, rồi apply và kiểm đọc lại. Nếu một lần ghi khác đã thay active,
rollback dừng và giữ `recovery_required`. Khi Manager khởi động lại,
worker tra commit bền vững của pending operation. Một ứng viên đã xác
nhận có thể được nhận diện qua confirmed version. Ứng viên lưu thành
công nhưng còn dang dở đi qua rollback. Deadline được tạo mới theo
monotonic clock của lần chạy và thao tác được đối chiếu với store,
binding, epoch và hardware profile.

```sh
ctest --test-dir <pl10-build> --output-on-failure -R 'ManagerConfigCodec|pl10-web-session-unit|manager-config-schema-contract'
ctest --test-dir <pl10-build> --output-on-failure -R 'pl10-network-wan-write-netns|pl10-network-observed-netns|net-agent-dhcp-netns|net-agent-netns'
ctest --test-dir <pl10-ipsec-build> --output-on-failure -R '^pl10-network-wan-schema2-'
```

Các ca namespace cần Linux, quyền tạo namespace và bộ công cụ
BusyBox/dnsmasq của NT02. Ca WAN dùng veth cho WAN/LAN và `tc` để relay
frame sang namespace của client HTTPS, cùng CA và resolver fixture.
Ca schema 2 cần build `SBK_EDGE_ENABLE_IPSEC_LAB=ON`, nftables 1.0.9,
XFRM và strongSwan/VICI. Cần quyền tạo namespace riêng, quản lý mạng
và bắt gói trong namespace fixture. Có thể cấu hình đường dẫn
`WAN2_CHARON` và `WAN2_SWANCTL` cho bộ công cụ cài riêng.
[Bằng chứng schema 1](../../build/evidence/network-wan-write-vmware-20261216-r1/report.md) ·
[Bằng chứng schema 2](../../build/evidence/network-wan-schema2-vmware-20261216-r1/report.md).
