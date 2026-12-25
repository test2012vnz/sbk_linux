# Kế hoạch đưa IPv4 đang chạy lên API Mạng

Phạm vi NT02 và PL10 đã được duyệt ngày 16/12/2026.
[API Mạng v1](web-ui-v14-foundation-api.md#mạng)
đã có cấu hình mong muốn và trạng thái cổng Ethernet. Đợt tới bổ sung
địa chỉ IPv4/prefix, gateway và danh sách DNS đang hiệu lực do net-agent
xác minh. Đầu ra là API chỉ đọc và bằng chứng native trên Ubuntu VMware.
Giao diện, firmware và nghiệm thu Horus thật thuộc đợt sau.

## Luồng dữ liệu và quyền

1. **Net-agent** lấy địa chỉ/prefix và default route từ Netlink trên
   cổng nó đang quản lý, ghép bằng port ID của inventory và binding đã
   xác minh. Gateway là next hop của default route thuộc cổng đó.
   Khi route thuộc owner khác, link bị thay thế hoặc bằng chứng mâu
   thuẫn, đánh dấu phần dữ liệu bị ảnh hưởng là unavailable.
   [Readback Netlink](../../platform/linux/include/sbk_edge/platform/linux/netlink_ipv4.hpp)
   · [Backend Linux](../../apps/net-agent/linux_network_backend.cpp).
2. **DNS** lấy từ lần đọc lại resolver hiệu lực do backend sở hữu.
   Resolver của fixture hiện là cấp gateway. API công bố danh sách ở
   cấp gateway, kèm port ID nguồn khi đã xác minh. Lease DHCP và
   cấu hình static là đầu vào đối chiếu. Phân biệt DNS đã xác minh
   rỗng với resolver chưa xác minh. [Resolver của NT02](net-agent-lab.md).
3. **Manager IPC** tái dùng Unix socket, CURVE và Protobuf. Đề xuất
   capability opt-in `manager.network.observed.v1` và RPC riêng để
   publish snapshot, trả ACK, đọc snapshot. Net-agent publish bằng
   key của network owner và phiên participant còn hiệu lực. Key Web
   `network_reader` được đọc snapshot và desired. ACK của snapshot
   không tham gia vòng apply receipt. Publish/đọc snapshot không kéo
   dài participant lease. Peer cũ tiếp tục thương lượng feature cũ.
   [Contract Manager IPC](../architecture/manager-config-ipc-contract.md).
4. **Snapshot** ở RAM, bất biến, một bản gần nhất cho phiên đang chạy.
   Mang owner/participant epoch, sequence, hardware hash, version
   cấu hình, thời điểm lấy mẫu và thời hạn. Manager đối chiếu version
   đầy đủ và hardware hash với ConfigOwner trong cùng lượt đọc.
   Kiểm monotonic/boot identity và deadline của lease DHCP theo
   `CLOCK_BOOTTIME`. Tách mẫu `current`, `stale`, `unavailable`.
   Xóa các giá trị live khi quá hạn, phiên bị fence, đổi profile
   hoặc mất quyền sở hữu. Giữ độ mới riêng cho DNS khi nguồn quan sát
   không cùng thời điểm. Mốc khởi đầu đề xuất lấy mẫu tối đa 1 lần/giây,
   TTL tối đa 3 giây và bị chặn bởi thời hạn lease. Đo lại trên VM.
   Đọc lại backend trên worker sở hữu tài nguyên, có ngân sách riêng
   và nhường lượt apply. Handler IPC chỉ đọc bản đã công bố.
5. **HTTP** thêm `GET /api/v2/network` và schema mới vì schema v1
   giới hạn `observed_ipv4` ở `unavailable`. V2 giữ cấu hình đã lưu,
   `apply_phase` và link theo ID. Phần live có tuổi mẫu cùng địa chỉ
   và gateway theo cổng, DNS theo resolver gateway. Mẫu chưa có hoặc
   quá hạn vẫn trả cấu hình đã lưu nếu ConfigOwner trả được. Giá trị
   quan sát chưa biết dùng null. V1 tiếp tục tương thích nguyên payload.
   V2 dùng quyền đọc viewer/operator/admin, HTTPS, `no-store` và
   ngân sách chung 500 ms. Không cần migration dữ liệu lưu.

## File và checkpoint

| Mốc | Thay đổi dự kiến | Điều kiện đạt trên Ubuntu VMware |
| --- | --- | --- |
| CP0 · Contract | `schemas/ipc/manager_config/v1/manager_config.proto`, codec và descriptor baseline, schema v2 HTTP/OpenAPI. Chốt giới hạn frame, số cổng/DNS và mã lỗi. | Build incremental. Kiểm encoder/decoder, payload lỗi, giới hạn, capability opt-in và peer cũ. Chạy `manager-config-schema-contract` và bộ `sbk-edge-manager-config-tests`. |
| CP1 · Nguồn quan sát | `apps/net-agent/linux_network_backend.cpp`, contract backend và `network_participant.cpp`; fixture tại `tests/unit/net_agent/` và `tests/integration/`. | Kiểm static LAN/WAN cùng DHCP với namespace veth, BusyBox/dnsmasq và resolver fixture. Đối chiếu IPv4/prefix và default route bằng `ip -j`, DNS bằng resolver readback và truy vấn qua DNS fixture. Kiểm renew, thu hồi khi DNS đổi theo policy NT02, apply lại, hết/hủy lease, drift và mất quyền sở hữu. Chạy `net-agent-netns` và `net-agent-dhcp-netns`. |
| CP2 · IPC → HTTPS | `libs/ipc/manager_config/`, `apps/manager/config_ipc_adapter.cpp` và `apps/manager/web/`; thêm ca process trong `tests/pl10/`. | Dùng net-agent, ConfigOwner và Manager Web thật với chứng thư thử đã xác minh. Kiểm static, DHCP, đổi lease, stale, restart từng service, version/profile lệch, key sai và peer thiếu quyền. V1, network apply/rollback và quyền Web cũ đi qua regression. |
| CP3 · Bàn giao | Cập nhật contract IPC, hướng dẫn net-agent và tài liệu API Mạng. | Chốt hồi quy native theo ma trận checkpoint của phạm vi, lưu log và SHA-256 nguồn/công cụ. Tách kết quả namespace VMware khỏi các gate phát hành và board thật. |

Mỗi mốc dùng thư mục build/fixture riêng. Lưu bằng chứng rồi dừng
process fixture, hủy namespace, dọn key/chứng thư/tệp chuyển nguồn
và đầu ra hết tham chiếu. Giữ cache đang dùng.
[Kết quả triển khai và kiểm thử](../../build/evidence/network-observed-ipv4-vmware-20261216-r1/report.md).
