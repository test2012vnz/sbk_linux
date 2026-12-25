# API nền cho Web UI v14

## Mạng

`GET /api/v1/network` đọc projection từ ConfigOwner qua Manager IPC
CURVE. Viewer, operator và admin được đọc bằng Web session. Restricted
nhận 403, máy khách chưa có session nhận 401. Request dùng GET với query
và body rỗng. Web dùng quota đọc hiện hành, deadline 500 ms tính cả
hàng đợi và IPC, cùng `Cache-Control: no-store`.

Bật route bằng object `network_read` trong cấu hình Manager Web.
Object gồm `endpoint_directory`, `secret_key_file`, `public_key_file`
và `server_key_file` là đường dẫn tuyệt đối. Ở ConfigOwner, cấu hình
`network_reader_public_key_file` trong `run-config` hoặc
`run-config-cow` để thêm public key tương ứng vào allowlist đã xác thực.
Cấp riêng key cho Web và giữ socket trong phạm vi hai service. Role
`network_reader` được gọi `GetDesired(network)` và đọc observation
khi hai bên đã thương lượng feature v2 bên dưới. Site, status và mở
network participant cần quyền khác. V1 hỗ trợ projection
v1 và phần Ethernet của projection v2, bỏ qua policy VPN và tham chiếu
credential trong response. [Contract IPC](../architecture/manager-config-ipc-contract.md).

Response có revision, generation, profile hash, apply phase và Ethernet
theo ID logic. `desired_ipv4` là cấu hình đã lưu. `apply_phase` do
ConfigOwner báo từ vòng đời participant và không có tuổi dữ liệu của
lease. Web lấy carrier, admin-up và tuổi mẫu từ snapshot Runtime v3/v4
khi có cùng hardware hash, ID, trạng thái usable và verified. Khi mất
Runtime, profile lệch hoặc cổng thiếu mẫu hợp lệ, `link.state` là
`unavailable` và các giá trị link là null. Khi chưa cấp nguồn hoặc
ConfigOwner không sẵn sàng, toàn snapshot là null với 503 hoặc 504 nếu
hết deadline. `observed_ipv4.state` luôn là `unavailable` ở v1.
Client đọc IPv4 và DNS đang chạy qua hợp đồng v2 bên dưới.

Ví dụ một phần tử `snapshot.ports` cho LAN đã lưu địa chỉ tĩnh khi
Runtime chưa có mẫu hợp lệ.

```json
{
  "id": "eth_lan",
  "role": "lan",
  "desired_ipv4": {
    "mode": "static",
    "address": "192.168.10.1",
    "prefix": 24,
    "gateway": null,
    "dns": null
  },
  "link": {"state": "unavailable", "age_ns": null, "admin_up": null, "carrier": null}
}
```

[OpenAPI Manager](../../schemas/api/manager-web-v1.openapi.json)
· [Schema response](../../schemas/api/network-v1.schema.json)
· [Schema cấu hình Web](../../schemas/manager-web-v1.schema.json).

## Mạng v2 và dữ liệu đang chạy

`GET /api/v2/network` dùng cùng listener HTTPS, Web session, quota và
`network_read` như v1. V2 thêm `snapshot.observed_ipv4` với địa chỉ
IPv4, prefix và default gateway theo port ID. `dns` là cấu hình
resolver do net-agent đọc lại, có danh sách server theo thứ tự và
`source_port_id` khi xác minh được cổng WAN. Client có thể dùng
`desired_ipv4` khi cần hiển thị cấu hình đã lưu. Trạng thái live
được trả riêng. DNS quan sát được là danh sách resolver đã đọc lại,
còn tình trạng truy vấn DNS thuộc phép kiểm health riêng.

- `current` mang các cổng đã xác minh và tuổi mẫu dạng chuỗi ns.
  Với cổng đã xác minh rỗng, `address`, `prefix` và `gateway` là
  null. Resolver đã xác minh rỗng trả `servers: []`.
- `stale` mang tuổi mẫu cũ. Các giá trị live và DNS bị che.
- `unavailable` dùng khi thiếu feature, owner, phiên, binding hoặc
  bằng chứng. Cổng hoặc resolver chưa xác minh trả null cho giá trị.
  Nếu đọc ConfigOwner vẫn thành công, HTTP 200 vẫn có desired.

Manager đọc desired và hỏi observation với đúng toàn bộ ConfigVersion.
Net-agent publish một bản ghi RAM định kiểu có hardware hash, sequence
và timestamp qua feature `manager.network.observed.v1`. HTTP kiểm lại
hardware hash, thời hạn mẫu 3 giây và lease DHCP theo BOOTTIME trước
khi render. V1 tiếp tục trả payload cũ. Không cần migration dữ liệu lưu.

Build thêm `sbk-edge-net-agent-lab` và chạy CTest
`pl10-network-observed-netns` với tool của [NT02](net-agent-lab.md).
Ca này kiểm trạng thái kernel và resolver qua HTTPS cùng quyền Web,
renew, mất lease và restart service.
[Schema Mạng v2](../../schemas/api/network-v2.schema.json)
· [Quyền và vòng đời IPC](../architecture/manager-config-ipc-contract.md#quan-sát-ipv4-từ-net-agent).

## Board và OTA

Dùng `GET /api/v4/hardware/capabilities` để lấy ID, revision, hash
profile, Ethernet, UART và chất lượng từng cổng. Danh sách trả về theo
inventory. Tuổi của mẫu và trạng thái unavailable đã có trong API v4.
Ứng dụng client dùng ID logic để nối cổng với bản ghi mạng.
[Schema board v4](../../schemas/api/hardware-capabilities-v4.schema.json).

OTA Horus dùng upload, status và install với cùng `X-OTA-Job`.
Client gửi file bằng `application/octet-stream` và giữ job ID để
truy vấn lại sau lỗi kết nối hoặc reboot. Dùng `state` từ owner để
phân biệt staged, verified, installing, installed, trial, confirmed
và rolled_back. [OpenAPI OTA Horus](../../schemas/api/horus-ota-v1.openapi.json)
· [Vận hành OTA](../boards/sbk-edge-horus/web-ota.md#quyền-và-trạng-thái).

## Kiểm thử

Build `tests/pl10` trên Linux với `BUILD_TESTING=ON` và
`SBK_EDGE_ENABLE_MANAGER_WEB=ON`. Target gồm
`sbk-edge-manager-web`, `sbk-edge-manager-config-lab`,
`sbk-edge-ipc-lab` và `sbk-edge-runtime-production`. Chạy CTest
`pl10-network-read-process`, `pl10-https-auth-process` và
`horus-ports-https`. Ca Horus cần veth và fixture UART trong namespace
cách ly theo runner của PL10. Có thể chạy `network_read_test.py` với
binary Runtime là đối số thứ năm trong cùng loại namespace để kiểm nối
profile và port ID, carrier và tuổi mẫu thực từ Runtime v4. Khi bật `SBK_EDGE_ENABLE_OTA_TRANSFER`,
build thêm `sbk-edge-ota-transfer` và chạy `rl10-ota-ingress-process`
để kiểm transport và receipt lab. Với `SBK_EDGE_ENABLE_HORUS_OTA_BENCH`,
build `sbk-edge-horus-web` và chạy `horus_ota_http_test.py` trong
namespace mạng và mount cách ly có trang HTML fixture, LAN veth và
socket owner thử tại `/run/horus/web-ota/`. Ca này kiểm đúng binary
Horus, giới hạn 50 MiB, quyền và ba route. Chữ ký, boot trial, confirm
và rollback qua reboot thuộc bài nghiệm thu QEMU riêng.
