# Nghiên cứu cài đặt cho gateway HelioGate

Ngày 01/12/2026. Phạm vi là giao diện cấu hình cục bộ của logger và gateway điện mặt trời. Đối chiếu trực tiếp với prototype [web.html](../web.html). Ưu tiên **Mạng**, **Hệ thống** và cách xem lại thay đổi trước khi áp dụng.

## Đối chiếu các logger điện mặt trời

| Logger | Cách hãng tổ chức cài đặt | Điểm áp dụng cho HelioGate |
| --- | --- | --- |
| [Huawei SmartLogger3000, mục 6.3](https://info.support.huawei.com/Energy/info/en_US/solar/docView/EDOC1100108365) | Cấu hình Ethernet theo vai trò và model. Nguồn giờ/múi giờ nằm riêng, thông số trung tâm cấu hình sau khi có đường truyền. | Trên mỗi cổng, hiển thị vai trò, đường quản trị, IP hiện hành và cấu hình dự kiến. Tách nguồn giờ đang dùng khỏi múi giờ hiển thị. |
| [Sungrow Logger1000A/B, mục 7 và 17](https://info-support.sungrowpower.com/product-materials/cc49b033-91dd-4ae9-87e8-f3886485ae36.pdf) và [Logger1000A-EU, mục 8](https://info-support.sungrowpower.com/product-materials/5f60d78d-4f81-4999-89fb-deb6a2b3a323.pdf#page=61) | Wizard thiết lập mạng, giờ, thiết bị. Ethernet, modem, WLAN và RS485 có cấu hình riêng. Bảo trì có cập nhật, reboot và nhật ký thao tác. | Wizard lấy tiến độ từ kết quả kiểm tra. Danh sách cổng và lựa chọn đường truyền đi theo inventory. Kỹ thuật viên quay lại đúng bước cấu hình sau khi xem lỗi. |
| [SMA Data Manager M, phân vùng mạng và địa chỉ truy cập](https://manuals.sma.de/EDMM-20/en-US/12014485387.html) | Mạng nội bộ và mạng ngoài có vai trò khác nhau. DHCP server chỉ có ở phía nội bộ. Tài liệu chỉ rõ cách tìm địa chỉ truy cập sau commissioning. | Gắn địa chỉ quản trị với đúng cổng và zone. Tách **Cách nhận IP** của gateway khỏi **Cấp IP cho thiết bị LAN**. Khi đổi IP, cho người dùng biết địa chỉ cần truy cập lại. |
| [Solar-Log Base, mục 15.6–15.7 và 20](https://www.solar-log.com/fileadmin/user_upload/documents/Handbuecher_und_Inlet/en_GB/SolarLog_Base_Manual_6.x_EN.pdf) | Tách Network, Internet, Devices, Data và System. System chứa kiểm soát truy cập, HTTPS và thiết lập hệ thống. | Để WAN/LAN và VPN trong Mạng. Đưa MQTT, IEC 104 và Modbus TCP Server vào Cloud & SCADA. |
| [Fronius Datamanager 2.0, Settings – Network và Passwords](https://manuals.fronius.com/html/4204260191/en-US.html) | Phân biệt LAN/WLAN đi Internet với AP chỉ dùng truy cập cục bộ. Có quyền dành cho người dùng, kỹ thuật viên và quản trị. | Tách Wi-Fi uplink khỏi Wi-Fi cài đặt. Đặt vai trò và vùng được truy cập cạnh thao tác tương ứng, giữ kiểm quyền ở backend. |
| [meteocontrol blue’Log XM/XC, Settings](https://help-center.meteocontrol.com/en/blue-log-xm-xc/latest/settings) và [Backup and restore](https://help-center.meteocontrol.com/en/blue-log-xm-xc/latest/backup-and-restore) | Ethernet, VLAN, firewall, VPN, người dùng và chứng thư có chỗ riêng. Tài liệu sao lưu ghi nhóm không thuộc bản sao và điều kiện tương thích khi khôi phục. | Bản sao lưu cần có manifest và xem trước nhóm được khôi phục. Hiển thị khác biệt firmware/profile/schema và quyền cần thiết trước apply. |
| [GoodWe EzLogger Pro, mục 5.3.1](https://en.goodwe.com/Ftp/EN/Downloads/User%20Manual/GW_Ezlogger%20Pro_User%20Manual-EN.pdf#page=25) | Công cụ ProMate hiển thị cấu hình DHCP/IP tĩnh và yêu cầu kết nối lại bằng địa chỉ vừa đổi. | Mẫu đối chiếu cho phản hồi sau đổi IP và truy cập lại tại hiện trường. |

## Đề xuất cấu trúc Cài đặt gateway

Dùng chung một bố cục cho các trang cấu hình. Phần đầu cho biết gateway nào đang được sửa, IP quản trị, thời điểm snapshot gần nhất và revision liên quan. Khối trái trình bày **Đang hoạt động**. Khối phải chỉ mở khi chọn **Chỉnh sửa**, sau đó tiến tới **Xem lại thay đổi**. Trên điện thoại, ảnh hưởng tới phiên quản trị và nút xác nhận xuất hiện trước phần chi tiết nâng cao.

| Mục | Nội dung lớp cơ bản | Chi tiết mở rộng hoặc theo quyền |
| --- | --- | --- |
| **Mạng → Ethernet** | Cổng vật lý, vai trò WAN/LAN, trạng thái link, cấu hình IPv4 hiện hành và IP quản trị. Chọn DHCP hoặc IP tĩnh theo capability. | Route/gateway, DNS, MTU, DHCP server ở LAN nếu hỗ trợ. Thể hiện IP được DHCP cấp riêng với giá trị trong cấu hình. |
| **Mạng → Đường truyền** | Đường đang dùng, đường dự phòng, lý do chuyển và lần chuyển gần nhất. | Wi-Fi client, AP cài đặt, 4G, signal/APN, thứ tự ưu tiên và kiểm tra kết nối khi có capability và contract. |
| **Mạng → IPsec** | Tunnel, đường ra vật lý, peer, lần kết nối, trạng thái dịch vụ phụ thuộc. | Selector, nhận dạng chứng thư, dấu vân tay, hạn dùng và kiểm tra đường được bảo vệ theo quyền. Khi tunnel mất, dịch vụ bị policy chặn cần ghi rõ lý do. |
| **Hệ thống → Thông tin** | Tên công trình, model, serial, firmware, uptime, trạng thái dịch vụ và phần cứng. | Build/ABI/profile, schema/revision và các khả năng hỗ trợ. Cấu hình công trình có form riêng với thông tin nhận dạng phần cứng. |
| **Hệ thống → Ngày & giờ** | Giờ thiết bị nếu hợp lệ, múi giờ hiển thị, nguồn NTP/RTC, trạng thái đồng bộ, lần tham chiếu cuối và độ cũ. | Trạng thái policy đã lưu/chờ restart/đang áp dụng. Khi thiếu timestamp hợp lệ, hiển thị nguyên nhân. Chỉnh giờ tay và nguồn SCADA chờ contract tương ứng. |
| **Bảo mật** | Người dùng, quyền, phiên đang hoạt động, phạm vi được truy cập quản trị, HTTPS và thời hạn chứng thư. | Quản lý chứng thư theo quyền, nhật ký thay đổi, chính sách dịch vụ theo zone. Trường nhập bí mật chỉ nhận giá trị mới. Ô chi tiết hiển thị metadata và trạng thái đã cấu hình. |
| **Bảo trì** | Trạng thái firmware, sao lưu/khôi phục, chẩn đoán và nhật ký; hành động có nhãn ảnh hưởng. | OTA có xác minh, slot hiện tại, boot thử và kết quả health/rollback. Restore có metadata, xem khác biệt và kiểm tương thích. Reboot và factory reset có luồng xác nhận riêng. |

### Hai luồng cần chốt đầu tiên

1. **Đổi IP quản trị.** Hiển thị IP cũ/mới, zone qua đó người dùng đang truy cập, revision gốc và phần dịch vụ bị ảnh hưởng. Sau khi backend hoặc fixture chấp nhận, hiển thị hướng dẫn mở địa chỉ mới và thời hạn xác nhận. Phục hồi, xung đột revision, lỗi validation và mất kết nối giữa chừng có kết quả riêng. Hành vi rollback đi theo contract Mạng/IPsec của dự án, gồm cả bảo toàn policy đang bảo vệ lưu lượng.
2. **Kiểm tra ngày giờ trước khi mở báo cáo.** Hiển thị giờ cục bộ kèm múi giờ, nguồn đang được chấp nhận và lần tham chiếu cuối. Phân biệt đang tìm nguồn, đã đồng bộ, giữ giờ tạm trong giới hạn, RTC có hiệu lực theo policy, gián đoạn hoặc không khả dụng. Giờ lịch và timestamp trình bày nhất quán. Web đọc trạng thái do time service cung cấp, còn `chronyd` là owner của đồng hồ hệ thống.

## Đối chiếu với prototype hiện tại

| Quan sát trong `web.html` | Thay đổi thiết kế đề xuất |
| --- | --- |
| `GW.net` có Ethernet, LTE và Wi-Fi. Shortcut/trang con dùng alias. Mục IPsec chưa có trong menu mạng mẫu. | Thêm mục IPsec và trạng thái thực theo hai lớp link/tunnel. Giữ `#gw-net-*` và các alias cũ khi triển khai lại. |
| `gwSaveBtn` xóa trạng thái dirty và báo đã lưu bằng toast. | Cho xem lại khác biệt trước khi áp dụng. Với ghi mạng, tách nháp, saved, applied, confirmed và rollback. |
| `GW.sys.time` có giờ lấy từ mô phỏng và tùy chọn NTP, SCADA, giờ tay. `openWizard()` báo hoàn tất theo dữ liệu cố định. | Dùng fixture có các trạng thái giờ hợp lệ và mất nguồn. Wizard chỉ báo đạt khi có kết quả cho bước đó. Khi nối backend, policy hiện tại được lưu với trạng thái chờ restart bảo trì. |
| Tài khoản/bảo mật và cập nhật/sao lưu đã có màn hình minh họa. Các thao tác chưa có receipt/backend thật. | Giữ luồng riêng theo quyền, bổ sung xem trước ảnh hưởng và hiển thị lifecycle theo owner. Loại giá trị mẫu trông như credential thật khỏi trạng thái mặc định của form khi chuyển thiết kế sang HTML. |

Làm **Mạng & IPsec** và **Hệ thống → Thông tin, Ngày & giờ** trước. Duyệt ba kịch bản đầu tiên: hai Ethernet WAN/LAN; đổi IP quản trị tới lúc xác nhận hoặc phục hồi; mất NTP trong lúc mạng và dịch vụ khác vẫn khỏe. Bảo mật và bảo trì tiếp theo khi các mẫu trạng thái và quyền đã nhất quán. Đợt này là nghiên cứu và đặc tả. Việc sửa HTML theo thứ tự này thuộc kế hoạch chờ duyệt ở [phương án gateway](README.md).

Contract nội bộ dùng để kiểm tra phạm vi: [Mạng/IPsec](../../docs/development/vp02-ipsec-integration-plan.md), [Time service](../../docs/development/time-service.md), [OTA và tiến hóa dịch vụ](../../docs/architecture/service-evolution-ota.md), [Factory reset](../../docs/architecture/factory-reset-contract.md) và [kế hoạch phát triển](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).
