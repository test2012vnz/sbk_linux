# Kế hoạch API lưu và áp cấu hình WAN

Phạm vi NT02 và PL10. Thiết lập IPv4 cho cổng đã có vai trò WAN, với
DHCP hoặc địa chỉ tĩnh. Manager sở hữu cấu hình và vòng đời thao tác.
Net-agent áp chính sách rồi đọc lại kernel và resolver. Đợt này kiểm
native trên Ubuntu VMware. Giao diện, đổi địa chỉ LAN, Wi-Fi, 4G,
đóng gói firmware và Horus thật thuộc đợt sau.
[API Mạng hiện có](web-ui-v14-foundation-api.md)
· [Net-agent](net-agent-lab.md).

## Hợp đồng HTTP dự kiến

| API | Hành vi |
| --- | --- |
| `GET /api/v2/network/wan` | Trả cổng WAN, IPv4 đã lưu và revision. Trả `ETag` cho chính biểu diễn cấu hình này, ổn định khi chỉ link hoặc lease đổi. |
| `POST /api/v2/network/wan` | Nhận một `port_id` và nhánh IPv4. DHCP chỉ nhận `mode: dhcp`. Tĩnh nhận `mode: static`, `address`, `prefix`, `gateway` tùy chọn và danh sách `dns` theo schema. Bắt buộc `If-Match` và `Idempotency-Key`. Sau khi Manager lưu ý định thao tác bền vững, trả `202` với operation ID và `Location`. |
| `GET /api/v2/network/wan/operations/{id}` | Đọc kết quả theo cùng ID khi request bị ngắt hoặc service khởi động lại. Trả các phase lưu, apply, xác minh và rollback, cùng revision ứng viên hoặc revision phục hồi nếu đã có. |

Đọc cấu hình dùng quyền Web đọc hiện có. Gửi thay đổi và đọc
operation dùng quyền admin. Kiểm HTTPS, cookie, Origin đúng địa chỉ
quản trị, body JSON có giới hạn, quota và deadline, kiểm lại session
khi lấy việc khỏi hàng đợi. Backend quản lý thao tác bằng CURVE key
chuyên biệt, role `network_writer` và nhóm RPC opt-in chỉ cho WAN.
Manager ghi actor từ Web session và trace ID do service xác định.
Giữ endpoint quản trị trên LAN hoặc loopback và dùng `no-store`.

Thiếu `If-Match` nhận `428`. ETag cũ nhận `412` và máy khách đọc
lại WAN trước khi thử. ETag đại diện cho đầy đủ store, binding,
epoch, revision, generation và hardware profile. ConfigOwner kiểm
CAS lần cuối trong hàng đợi ghi. Nếu revision đổi sau khi HTTP đã
trả `202`, operation kết thúc `conflict` trước khi ghi hoặc apply
candidate. Cùng idempotency key, actor, ETag
và payload chuẩn hóa trả lại operation cũ. Cùng key với yêu cầu khác
hoặc có operation WAN khác đang xử lý trả `409`. Cấu hình không đổi
kết thúc `no_change` và giữ nguyên revision. Trạng thái sau sự cố
đọc theo operation ID.
[Save và retry của ConfigOwner](../architecture/config-owner-contract.md#62-save-và-retry).

## Lưu, apply và rollback

1. ConfigOwner xác minh cổng có vai trò WAN trong inventory, khả năng
   của net-agent và trạng thái sẵn sàng. Ghép đúng nhánh IPv4 WAN vào
   snapshot đầy đủ và validate lại cả bundle bằng loader hiện có.
   Kiểm địa chỉ host, prefix, gateway đúng subnet, DNS, trùng LAN,
   binding và sự tương thích với firewall/IPsec. Giữ trường site, LAN,
   vai trò cổng và policy từ cùng revision. Network schema v2 chỉ được
   bật khi cả nhánh apply và rollback đã chứng minh giữ policy.
2. Chọn một baseline WAN từ generation đã áp và được đọc lại hợp lệ
   trên profile hiện tại. Ghim generation trước khi lưu. Lưu operation
   có giới hạn trong vùng lưu trữ thuộc Manager và tái dùng operation
   journal, pin/GC của FileConfigStore. Record gắn actor, digest request,
   expected version, baseline, candidate và các ID apply/phục hồi. Bảo
   toàn thứ tự ghi để restart có thể đối chiếu intent và kết quả store.
   Chặn khởi tạo thử khi thiếu baseline hoặc store cần recovery.
3. Commit candidate với CAS, sau đó gọi `start_apply` cho đúng version.
   Một thao tác WAN đang mở trên mỗi binding. Các đường sửa khác cùng
   ConfigOwner phải tôn trọng fencing, hoặc CAS của thao tác WAN phải
   phát hiện và dừng nếu active đổi. Các phase dự kiến gồm
   `saved`, `applying`, `verifying`, `confirmed`,
   `rolling_back`, `rolled_back`, `recovery_required`. Receipt
   phải thuộc đúng apply ID, version và participant epoch. Sau receipt,
   chờ snapshot mới cùng revision, đối chiếu IPv4, gateway, resolver
   và điều kiện giữ đường quản trị LAN trong cửa sổ hữu hạn. Chỉ xác
   nhận theo bằng chứng đúng phạm vi của owner. Probe trong VMware
   dùng LAN và DNS fixture.
4. Nếu apply, readback hoặc thời hạn xác minh thất bại, net-agent hoàn
   tác tài nguyên đã thay đổi theo journal của nó. Manager CAS trên
   candidate còn active, khôi phục nhánh WAN từ baseline thành một
   revision mới, rồi yêu cầu apply và kiểm readback của revision phục
   hồi. Với baseline DHCP, kiểm lease còn hợp lệ hoặc cấp lease mới
   theo cùng policy. Chỉ trả `rolled_back` khi cấu hình lưu và trạng
   thái chạy đều được xác minh. Nếu active đã đổi, baseline không đủ,
   lease hết mà chưa khôi phục được hoặc mất quyền sở hữu tài nguyên,
   giữ outcome `recovery_required`. Khi restart, đối chiếu record,
   active version và receipt mới. Thời hạn monotonic gắn boot
   identity. Bản ghi từ boot trước qua nhánh reconcile/phục hồi có
   giới hạn trước khi có thể nhận thao tác mới.

Net-agent đã có hoàn tác IPv4, route và resolver trên Linux. Đường
`recover_network` hiện chỉ dùng confirmed network schema v2 trong lab.
CP0 chọn phần có thể dùng chung và CP1 bổ sung orchestration phục hồi
WAN cho phạm vi đã duyệt. Cần kiểm riêng từng lớp hoàn tác kernel và
phục hồi cấu hình bền vững qua restart.
[Contract ConfigOwner](config-owner.md)
· [Phục hồi v2 hiện có](vp02-ipsec-integration-plan.md).

## File và kiểm thử trên Ubuntu VMware

| Mốc | Dự kiến thay đổi | Điều kiện qua mốc |
| --- | --- | --- |
| CP0 · Contract | OpenAPI/schema dưới `schemas/api/`, feature và DTO dưới `schemas/ipc/manager_config/` và `libs/ipc/manager_config/`. Chốt enum trạng thái, deadline apply/xác minh/phục hồi, giới hạn lưu job và đường đọc proof. | Contract test cho DHCP/static, cookie session hiện có, role IPC, Origin, CAS đầy đủ, retry và các peer cũ. Kiểm API GET v1/v2 giữ tương thích. |
| CP1 · Manager | `apps/manager/config_owner.cpp`, adapter IPC và phần workflow WAN của Manager. Tái dùng loader, FileConfigStore và apply coordinator. Chạm `libs/storage/` nếu cần ghi/đọc durable record hoặc generation đã ghim trong cùng owner. | Kiểm save/CAS với hai client, sai generation cùng revision, retry đổi body, no-change, mất reply, pin/GC, stale receipt và restart giữa các lần ghi, apply, rollback. Kiểm không ghi đè revision mới. |
| CP2 · HTTPS và mạng thật trong VM | `apps/manager/web/`, kiểm thử `tests/pl10/` và `tests/integration/`; chỉ mở rộng fixture hoặc proof của net-agent ở `apps/net-agent/` khi cần. | DHCP ↔ static qua HTTPS xác minh CA, veth cho WAN và LAN, dnsmasq và resolver fixture. Đối chiếu kernel bằng `ip -j` và DNS bằng readback/truy vấn fixture. Cắt DHCP, gây lỗi sau đổi route/DNS, hủy lease hoặc restart owner/agent, kiểm LAN HTTPS ở client riêng giữ đường truy cập. Kiểm rollback đưa cả store và kernel về đúng kết quả. Chạy lại `net-agent-netns`, `net-agent-dhcp-netns`, `pl10-network-observed-netns`. |
| CP3 · Bàn giao | Đồng bộ tài liệu API, IPC, vận hành và `SESSION.md`. | Debug và Release theo phạm vi. ASan/UBSan cho parser và journal, TSan cho queue và shutdown. Lưu log và checksum, ghi riêng kết quả VMware với gate board/HIL. |

Giữ hợp đồng của GET v1/v2 và schema persistent `network.json` v1/v2.
Feature client và IPC ghi dùng opt-in. Nếu workflow cần định dạng
durable mới, CP0 chốt đường mở store cũ, khởi tạo có version, khả năng
rollback phần mềm và cách peer cũ từ chối an toàn. Không migration
phá hủy bundle. Sau mỗi mốc lưu bằng chứng, kết thúc tiến trình thử,
dọn namespace, veth, key/CA, tệp chuyển nguồn và build hết tham chiếu.
Giữ cache đang dùng cho vòng incremental.
[Quy tắc checkpoint](testing-checkpoints.md).
