# sbk-edge-net-agent

Áp dụng policy WAN/LAN, Wi-Fi/4G, firewall, route và IPsec bằng các backend đã chọn. Dịch vụ có quyền giới hạn, phối hợp ownership với NetworkManager/ModemManager và strongSwan; không tạo nguồn cấu hình desired cạnh tranh với Manager.

NT02 dùng ID cổng và participant Manager IPC qua ZeroMQ + CURVE. N1 kiểm apply và khôi phục với backend RAM. N2 áp IPv4 tĩnh và route WAN trên veth lab. N3 bổ sung DHCPv4 cho WAN, DNS lab, gia hạn và thu hồi lease. [Thiết kế và lệnh kiểm NT02](../../docs/development/net-agent-lab.md).

NT03 nối policy firewall JSON vào vòng apply và hoàn tác của net-agent lab. Fixture F3 dùng Manager, nftables và packet capture ở LAN/WAN để kiểm TCP, NAT, luồng IPv4 route trực tiếp, chặn đích bắt buộc qua VPN và xử lý thay đổi lease. [Chạy ma trận packet NT03](../../docs/development/net-agent-lab.md#nt03-f3-ma-trận-packet-lanwan).

Chế độ production `wan_physical_probe` xác minh danh tính Ethernet từ
profile do ConfigOwner sở hữu và bằng chứng launcher cấp qua memfd đã
seal. Net-agent đọc lại Netlink và báo `physical_ports_verified` trong
trạng thái launcher. Mode này giữ boot guard đóng và chỉ xác minh cấu
hình chạy. [Contract và ca kiểm](../../docs/development/network-wan-cow-production-plan.md#xác-minh-ethernet-vật-lý-ở-chế-độ-đọc).

`wan_backend.physical_roles` bật backend ghi cho hai cổng đã được
provision trong namespace riêng. DHCP và VICI dùng cùng danh tính cổng
đã ghim. Quyền ghi cấu hình vẫn đi qua ConfigOwner và lease Root của
nhánh COW. [Cấu hình và ca kiểm](../../docs/development/network-wan-cow-production-plan.md#backend-ghi-trên-ethernet-vật-lý).
