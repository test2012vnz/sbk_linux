# Thiết kế quản lý gateway HelioGate

Bản thiết kế ngày 01/12/2026 dựa trên [web.html](../web.html). Phạm vi trước mắt là giao diện quản lý cục bộ một gateway và luồng chuyển qua lại với khu vực vận hành EMS. [Bộ bản vẽ PDF](helio-gateway.pdf) gồm [Tổng quan gateway](tong-quan.png) và [Mạng & IPsec](mang-ipsec.png). Hai màn hình desktop 1440 × 990 dùng dữ liệu mẫu.

[Nghiên cứu cài đặt của các hãng logger](logger-settings-research.md) bổ sung đối chiếu cho Mạng, Hệ thống, Bảo mật và Bảo trì. Mạng & IPsec và Hệ thống → Ngày & giờ là ưu tiên đầu khi chốt phần cài đặt.

## Những gì rút ra từ tài liệu hãng

| Nguồn | Quyết định cho HelioGate |
| --- | --- |
| [Moxa MGate MB3000-G2, mục System Dashboard và Diagnostics](https://www.moxa.com/getmedia/de1ce91a-2293-4964-88fb-3d6820867f40/moxa-mgate-mb3170-g2-mb3270-g2-mb3470-g2-series-manual-v1.0.pdf) | Phân biệt tổng quan thiết bị, topology giao tiếp và chẩn đoán theo cổng. Một cảnh báo trên tổng quan mở đúng cổng hoặc dịch vụ phát sinh lỗi. |
| [Digi IX10, Local Web UI](https://docs.digi.com/resources/documentation/digidocs/90002399/os/webui-using-the-web-interface-c.htm) | Hiển thị riêng trạng thái cổng mạng, serial và dịch vụ trung tâm. Đặt đường dẫn tới cấu hình và trạng thái gần thông tin đang xem. |
| [Teltonika RUT956, Setup Wizard](https://wiki.teltonika-networks.com/view/RUT956_Setup_Wizard) | Tách hướng dẫn cài đặt ban đầu khỏi điều hướng hằng ngày. Các mục quan trọng như giờ, WAN/LAN và dịch vụ trung tâm có bước kiểm tra trước khi kết thúc. |
| [meteocontrol blue’Log, Cockpit](https://help-center.meteocontrol.com/en/blue-log-xm-xc/latest/cockpit) | Giữ màn hình dòng điện và sản lượng trong khu vực EMS. Vẫn liên kết được công tơ PCC và thiết bị liên quan từ màn hình gateway. |
| [OpenWrt LuCI, Apply và Confirm](https://git.openwrt.org/project/luci/tree/docs/api/modules/luci.model.uci.html) | Dùng luồng xem lại → áp dụng thử → xác nhận truy cập lại. Hành vi hết hạn và phục hồi lấy từ contract của dự án. |

## Cấu trúc và trạng thái trên UI

`web.html` đã có các nhóm cài đặt `sys`, `net`, `north`, `ports`, `maint`, trang Thiết bị, cảnh báo, drawer và liên kết hash. Prototype hiện dùng `PORTS` làm fixture, mô phỏng thao tác lưu bằng toast và lấy font/biểu đồ từ CDN. Màn Tổng quan gateway là lối vào riêng, dùng chung danh tính trạm và có nút **Vận hành EMS** đưa người dùng về tổng quan năng lượng.

| Mục | Nội dung và luồng chính |
| --- | --- |
| **Tổng quan** | Sức khỏe gateway, WAN/IPsec, cổng cần kiểm tra và revision hiệu lực. Sơ đồ thiết bị → gateway → trung tâm, bảng cổng/dịch vụ và thẻ sự kiện ưu tiên. |
| **Mạng & IPsec** | Xem link, IP, vai trò WAN/LAN và trạng thái tunnel riêng. Cấu hình hiển thị diff, revision, thời hạn xác nhận và kết quả rollback khi owner trả về. Wi-Fi/4G theo khả năng thiết bị. |
| **Cổng & thiết bị** | Inventory theo port ID, protocol, trạng thái, tỷ lệ phản hồi và lần đọc cuối. Mở chi tiết thiết bị từ cổng, xem point và quality. Wizard kiểm thiết bị/công tơ theo fixture. |
| **Cloud & SCADA** | Các kết nối MQTT, IEC 104 và Modbus TCP theo khả năng hỗ trợ. Hiển thị trạng thái phiên, lần trao đổi cuối, zone, profile và mapping version. Tách IEC 104 legacy và EVN 2026 theo contract. |
| **Chẩn đoán** | Bộ lọc sự kiện, lỗi timeout/CRC nếu có số liệu, thống kê liên kết, lịch sử lỗi và trạng thái đồng hồ. Mở từ cảnh báo đến đúng bộ lọc. |
| **Bảo mật, Hệ thống, Bảo trì** | Người dùng và quyền, thời gian/NTP, thông tin gateway, revision, sao lưu và trạng thái cập nhật. Tính năng cần quyền hoặc dịch vụ riêng có nhãn và lý do. |

Thanh trái dành cho chức năng quản trị. Thanh trên giữ tên trạm, danh tính người dùng và dấu **Dữ liệu mẫu**. Màn hình dưới 1024 px dùng hai hàng chỉ số và thu gọn điều hướng. Ở 390 px, đưa sự kiện ưu tiên lên trước sơ đồ, xếp nội dung một cột và hiển thị từng cổng dưới dạng dòng có nhãn. Phiên bản tablet và điện thoại là quy tắc thiết kế đề xuất.

Phân biệt **mất liên kết**, **có liên kết nhưng dịch vụ không sẵn sàng**, **dữ liệu cũ** và **không có phần cứng**. Khi IPsec mất, trạng thái SCADA phải phản ánh policy chặn lưu lượng theo contract. Khi một cổng chậm, UI vẫn trình bày những cổng đang khỏe như COM2 trong bản vẽ. Hành động cấu hình có trạng thái bản nháp, đã lưu, đang áp dụng, chờ xác nhận, đã xác nhận, lỗi hoặc đã hoàn tác. Backend quyết định quyền, trạng thái và thời hạn xác nhận khi tích hợp thật.

## Phạm vi đề xuất để chuyển thiết kế vào prototype HTML

| Bước | Tệp dự kiến | Hoàn thành khi |
| --- | --- | --- |
| G1 · Khung và Tổng quan gateway | [`web_ui/web.html`](../web.html) | Thêm nơi vào Tổng quan gateway, phân khu điều hướng EMS/gateway và snapshot giả lập nhất quán. Nút COM3 mở đúng cổng. Nút Vận hành EMS quay lại tổng quan năng lượng. |
| G2 · Luồng quản trị | `web_ui/web.html` | Tổ chức lại các mục hiện có theo bảng ở trên. Dùng lại các form và route hợp lệ. Minh họa xem lại cấu hình Mạng & IPsec, hết hạn, xung đột revision, vai trò chỉ xem và trạng thái thiếu cổng. |
| G3 · Kiểm thử và bàn giao | `web_ui/web.html`, `web_ui/README.md`, tài liệu này và [`SESSION.md`](../../SESSION.md) tại checkpoint | Smoke test ở 1440, 1024 và 390 px. Kiểm liên kết cũ, back/forward, bàn phím, drawer, biểu đồ hiển thị offline và luồng apply mô phỏng. Ghi lại cách mở, ca đã chạy và giới hạn. |

Các hash `#gw-*`, `#dk-*`, `#thiet-bi*` và điểm vào chính được giữ bằng route hoặc alias. Với bản xem trước mở từ file, dùng font hệ thống và đồ thị tĩnh SVG cho những biểu đồ đang phụ thuộc CDN để tránh màn hình trống khi mất Internet. Dữ liệu mẫu giữ trong trang, không tạo cấu hình runtime, không migration và không thêm dependency. Phạm vi thiết kế này không cần chỉnh C++, schema, API hay packaging. Tích hợp thật theo [kế hoạch phát triển](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md), [HTTP API](../../schemas/api/README.md) và [kế hoạch Mạng/IPsec](../../docs/development/vp02-ipsec-integration-plan.md).

Đã dựng và kiểm tra hai bản vẽ desktop bằng PDF/PNG. Các thao tác trong bản vẽ là minh họa. G1–G3 là phạm vi đề xuất, chờ duyệt trước khi chỉnh HTML.
