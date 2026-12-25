# Kế hoạch API cấu hình WAN với network schema 2

Phạm vi NT02, NT03, VP02 và PL10. Mở rộng API WAN hiện có để
đổi DHCP/IP tĩnh trên cổng đã được gán vai trò WAN khi cấu hình
persistent là `network.json` schema 2. Manager tiếp tục sở hữu revision,
journal và giao dịch cấu hình. Net-agent sở hữu thay đổi kernel,
resolver, nftables và IPsec. Đợt này kiểm native trên Ubuntu VMware.
Giao diện, firmware và board thật thuộc đợt sau.
[API WAN schema 1](network-wan-write.md) ·
[Kiến trúc IPsec VP02](vp02-ipsec-integration-plan.md).

## Giữ hợp đồng API và chính sách đã lưu

- Giữ `GET/POST /api/v2/network/wan`, route tra cứu operation, quyền
  admin khi ghi, exact Origin, `If-Match` và `Idempotency-Key`. Client
  Web chỉ gửi `port_id` và `ipv4`. Ghi schema 2 là tùy chọn triển khai,
  cần đủ capability của Manager và net-agent. Client schema 1 và
  các API đọc Mạng v1/v2 vẫn dùng contract hiện tại.
- ETag và CAS bám toàn bộ store, binding, epoch, revision, generation
  và hardware profile. Cập nhật firewall/IPsec song song làm ETag cũ
  thất bại với `412` ở bước nhận. Nếu xung đột đến sau `202`, ConfigOwner
  dừng job trước commit và trả `conflict` qua operation. Các đường ghi
  vẫn đi qua hàng đợi của ConfigOwner.
- Ghép đúng `ethernet[port_id=wan].ipv4` vào document đang active,
  validate lại cả bundle rồi mới ghi. So sánh các phần còn lại của
  document theo cấu trúc, giữ nguyên LAN, vai trò và ánh xạ cổng,
  NAT, forwarding, ACL, protected prefix, cấu hình tunnel và credential
  reference. Kiểm lại topology hiệu lực khi DHCP nhận lease. Giữ
  schema 2 hiện hành và khả năng đọc journal WAN v1. Nếu cần metadata
  mới trong journal, dùng format có version và khả năng đọc record cũ.
  Không tự chuyển schema hoặc di trú dữ liệu.

## Điều kiện xác nhận và rollback

`WanWorkflow` hiện chặn ghi schema 2. `recover_network` hiện phục hồi
cả document mạng từ confirmed generation và kiểm phạm vi protected.
Đường WAN sẽ dùng cùng nguyên tắc xác minh store và CAS, với bản sao
nhánh IPv4 WAN và dấu băm policy của baseline. Bản sao được ghi bền
trước khi lưu ứng viên. Baseline phải có full version, đúng hardware
profile và đã được xác nhận với bằng chứng vận hành đúng policy.
[Workflow WAN](../../apps/manager/wan_workflow.cpp) ·
[ConfigOwner recovery](../../apps/manager/config_owner.cpp).

1. **Áp ứng viên.** Net-agent chuẩn bị guard và kiểm lại quyền sở hữu
   tài nguyên trước khi đổi địa chỉ. Protected traffic giữ trạng thái
   fail-closed xuyên suốt apply, reconnect và rollback. Chỉ mở lại VPN
   theo policy hiện hành sau khi xác minh đường underlay, nftables,
   XFRM và trạng thái IKE/CHILD SA. Giữ quyền quản trị LAN theo ACL
   và trạng thái binding đã xác minh.
2. **Xác nhận sau ACK.** Receipt `applied` có thể đã đến Manager trong
   khi ACK còn trên đường về net-agent. Quan sát IPv4/gateway/DNS
   hiện có cũng chưa xác nhận firewall và tunnel. Dùng proof nội bộ
   có thương lượng capability từ net-agent sau khi nó nhận ACK đúng
   delivery, commit backend và đọc lại trạng thái. Ràng buộc proof với
   apply ID, full version, hardware profile, participant session/epoch,
   sequence và hạn hiệu lực. Xác minh WAN/LAN, route và resolver;
   xác minh nftables khớp policy. Với IPsec bật, yêu cầu đúng đường
   XFRM và tunnel đang hoạt động. Với IPsec tắt theo cấu hình, yêu cầu
   guard chặn các luồng protected theo policy. Chỉ khi đủ proof mới
   cho phép ghi `confirmed`. Proof cũ, ACK mất hoặc tunnel chưa sẵn
   sàng không đủ điều kiện. Không đưa thông tin key hoặc credential
   vào API và log. [Ca mất ACK của VP02](vp02-ipsec-integration-plan.md).
3. **Rollback thành revision mới.** Khi apply hoặc xác minh thất bại,
   để net-agent giữ guard và hoàn tác tài nguyên thuộc quyền của nó.
   Manager chỉ phục hồi IPv4 WAN nếu full version ứng viên còn active
   và policy hiện tại vẫn khớp dấu băm đã ghi. Giữ firewall/IPsec
   và toàn bộ phần ngoài WAN ở revision đang active. Áp lại cấu hình
   phục hồi và đợi proof mới cùng chuẩn với ứng viên. Chỉ trả
   `rolled_back` khi cả cấu hình và trạng thái chạy đã được xác minh.
   Nếu một đường ghi khác đã thắng, journal/store bất định, mất quyền
   sở hữu kernel hoặc không phục hồi đủ proof, trả `recovery_required`
   và giữ containment.
4. **Restart và deadline.** Đối chiếu journal với store audited và
   confirmed generation. Sau restart, chỉ dùng proof của phiên mới
   cho một operation đang dở. Không suy kết quả vận hành từ marker
   persistent hay receipt cũ. Giới hạn riêng thời gian apply, chờ
   tunnel và rollback, tính theo monotonic clock. CP0 chốt ngân sách
   từ deadline hiện có của DHCP và VP02, không kéo dài deadline HTTP
   để chờ tunnel.

## Checkpoint trên Ubuntu VMware

| Mốc | Thành phần dự kiến | Điều kiện qua mốc |
| --- | --- | --- |
| CP0 · Contract và môi trường | `apps/manager/wan_workflow.*`, projection/authority hiện có, contract Manager-config IPC và OpenAPI. | Chốt phân biệt HTTP API v2 với persistent schema 2. Xác minh nftables, Netlink/XFRM, strongSwan/VICI, BusyBox/dnsmasq, capture và quyền namespace trong VM. Chốt proof sau ACK cùng giới hạn wire/deadline. Kiểm code và fixture hiện có trước khi bật đường ghi. |
| CP1 · Giao dịch và proof | `apps/manager/wan_workflow.*`, `config_ipc_adapter.cpp`, composition `config_ipc_lab.cpp`, phần cần thiết của `config_owner.cpp`; `apps/net-agent/network_participant.cpp`, backend Linux/firewall/IPsec; Manager-config IPC schema/codec nếu cần capability mới. | Kiểm sai full version, retry đúng key, no-change, peer cũ, chặn commit/rollback khi policy hoặc generation đổi, và xác minh vùng thay đổi đúng nhánh IPv4. Fault injection cho proof cũ, sai apply ID/epoch, ACK rơi, timeout và restart giữa lưu/apply/confirm/rollback. |
| CP2 · HTTPS và dataplane | `tests/pl10/`, `tests/integration/` và fixture lab VP02. | DHCP ↔ tĩnh qua HTTPS từ client LAN, kiểm IP/default route/DNS và LAN. Chạy hai profile schema 2, firewall với IPsec tắt và tunnel IPsec bật với peer strongSwan thật. Kiểm ACL, NAT, traffic được phép qua ESP, và 0 gói protected plaintext ở WAN trong apply, lỗi và rollback. Có đối chứng traffic/capture để kiểm đường đo. Cắt DHCP, chặn ACK, ngắt Manager/net-agent, làm tunnel hoặc VICI mất sẵn sàng. Đối chiếu revision phục hồi, firewall/IPsec và quyền truy cập LAN. Nếu VM thiếu XFRM/VICI, ghi rõ phần IPsec chưa đạt gate thay vì thay bằng mock. |
| CP3 · Hồi quy và bằng chứng | Build Debug/Release theo phạm vi, ASan/UBSan cho codec/journal, TSan cho queue/stop và proof delivery. OpenAPI, technical docs, `SESSION.md` và evidence. | Chạy lại WAN schema 1, Mạng v1/v2 và các ca net-agent DHCP/firewall liên quan. Lưu log, checksum source/build, trace revision/apply và PCAP đã lọc fixture. Ghi rõ phạm vi sanitizer, môi trường VMware và các gate còn chờ board/HIL. |

Chạy build riêng của PL10 với `SBK_EDGE_ENABLE_MANAGER_WEB=ON`.
Bật thêm `SBK_EDGE_ENABLE_IPSEC_LAB=ON` ở nhóm IPsec. Giữ
`pl10-network-wan-write-netns`, `pl10-network-observed-netns`,
`net-agent-dhcp-netns` và `net-agent-firewall-netns` để hồi quy.
Bổ sung nhóm CTest WAN schema 2 và dùng `sbk-edge-ipsec-vp02-lab`
cùng fixture VP02 làm nền cho ca strongSwan/dhcp/recovery.
[Quy trình checkpoint](testing-checkpoints.md).

Sau mỗi mốc, lưu evidence rồi kết thúc tiến trình fixture và dọn
namespace, veth, key/CA lab, file transfer, PCAP nháp và build hết
tham chiếu do mốc đó tạo. Giữ bằng chứng cùng cache còn dùng cho
checkpoint kế tiếp. Chỉ cập nhật tiến độ trong chat hiện tại.
