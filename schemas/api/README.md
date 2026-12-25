# HTTP API contracts

Đặt OpenAPI và schema request/response của API khi được triển khai. Giữ rõ auth/role, conflict, revision, saved/applied và command state. Contract API không tự thay thế domain validation hoặc kiểm quyền backend.

PL10 đã có [OpenAPI Manager HTTPS v1](manager-web-v1.openapi.json) và
[response capabilities v1](hardware-capabilities-v1.schema.json).
Startup inputs: [config](../manager-web-v1.schema.json),
[account](../web-users-v1.schema.json). [Hướng dẫn kỹ thuật](../../docs/development/pl10-manager-https.md)
ghi giới hạn loopback/lab, quyền đọc, deadline và gate target chưa kiểm.

P3 dùng [response capabilities v2](hardware-capabilities-v2.schema.json)
với GET `/api/v2/hardware/capabilities` khi Manager chọn nguồn quan sát
Linux. Cùng quyền đọc và giới hạn HTTPS PL10. Xem
[cấu hình và vòng đời P3](../../docs/development/p3-linux-ports-vmware.md).

Nguồn production dùng GET `/api/v3/hardware/capabilities` và
[response capabilities v3](hardware-capabilities-v3.schema.json).
Manager chọn `production_runtime` tường minh, giữ quyền đọc và giới
hạn HTTPS. [Cấu hình Manager và tuổi dữ liệu](../../docs/development/pl10-manager-https.md).

Gói bench Horus chọn `production_uart` và GET
`/api/v4/hardware/capabilities`. [Schema v4](hardware-capabilities-v4.schema.json)
bổ sung `node_present` cho RS485 và giữ trạng thái carrier cho Ethernet.
Giá trị `true` là metadata node UART còn mới và đã xác minh.

API nền v14 bổ sung GET `/api/v1/network` trong OpenAPI Manager,
với [schema network v1](network-v1.schema.json). GET `/api/v2/network`
thêm [IPv4, gateway và DNS quan sát từ net-agent](network-v2.schema.json).
WAN dùng GET và POST `/api/v2/network/wan` cùng route truy vấn operation
trong [OpenAPI Manager](manager-web-v1.openapi.json).
[Phạm vi và cách vận hành WAN](../../docs/development/network-wan-write.md).
OTA Horus có
[OpenAPI riêng](horus-ota-v1.openapi.json) cho upload, status và install.
[Hành vi và kiểm thử](../../docs/development/web-ui-v14-foundation-api.md).
