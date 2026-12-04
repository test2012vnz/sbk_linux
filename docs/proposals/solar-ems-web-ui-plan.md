# Đề xuất Web UI cho EMS điện mặt trời

Ngày 26/11/2026 · Đề xuất thiết kế và bản xem trước tĩnh.

Giao diện mới phục vụ vận hành một công trình PV hoặc PV kết hợp pin lưu trữ trên gateway `sbk-edge-linux`. Màn hình đầu tiên cho biết năng lượng đang đi đâu, cảnh báo nào cần xử lý và chiến lược nào đang chi phối công suất. Bản xem trước là trang HTML/CSS mở trực tiếp trong trình duyệt. JavaScript chạy tại chỗ để đổi kịch bản mẫu, chuyển màn hình và thử các bước thao tác. Giao diện và luồng vận hành được thiết kế mới theo yêu cầu bỏ phương án mockup cũ.

## Cơ sở thiết kế

Số trang dưới đây tính theo thứ tự trang trong PDF.

| Tài liệu | Hành vi tham khảo | Áp dụng cho sbk-edge |
| --- | --- | --- |
| [Sungrow EMS300CP](../user%20manual/EMS300CP%20User%20Manual.pdf), tr. 60–75, 80–109, 122–147, 154–176 | Tổng quan theo topology, template và lịch TOU, điều độ P/Q, zero export, demand, bảo vệ SOC, audit và quyền dispatch. | Tách chiến lược năng lượng khỏi giới hạn tại lưới. Đặt nguồn lệnh, setpoint, trạng thái và hiệu ứng đo tại PCC cùng một màn hình. |
| [SolaX EMS1000 PRO](../user%20manual/ems1000-pro-user-manual-en.pdf), tr. 29–40, 41–70, 79–99 | Dòng năng lượng theo hệ thống, dữ liệu meter/inverter/BMS theo cấp, alarm có lọc, cấu hình peak shaving và giới hạn nhập/xuất. | Cho phép mở chi tiết thiết bị từ sơ đồ hoặc cảnh báo. Cấu hình và biểu đồ chi tiết theo capability của từng thiết bị. |
| [Huawei SmartLogger3000](https://info.support.huawei.com/Energy/info/en_US/solar_installer/docView/EDOC1100108365), mục 6.2, 6.4, 6.9 | Commissioning wizard, điều khiển pin, thiết lập giới hạn xuất cần meter đấu nối và xác minh chiều đo. | Hiển thị preflight ở gần thao tác điều khiển. Chỉ rõ điều kiện thiếu, chất lượng dữ liệu và bước cần xử lý. |
| [SMA Data Manager M và ennexOS](https://manuals.sma.de/Business-Systeme-PL/en-US/15213608971.html) | Cân bằng năng lượng, dữ liệu lịch sử và hiện tại, sự kiện, so sánh inverter và báo cáo. | Cho phép lọc theo thiết bị, đổi kỳ báo cáo, xem các chuỗi tại cùng một thời điểm và xuất CSV từ kết quả đang lọc. |
| [Victron VRM Dashboard](https://www.victronenergy.com/media/pg/VRM_Portal_manual/en/dashboard.html) và [Event Logs](https://www.victronenergy.com/media/pg/VRM_Portal_manual/en/event-logs.html) | Sơ đồ thích ứng theo cấu hình, SOC đi cùng lịch sử, cảnh báo và sự kiện thao tác có timeline riêng. | Topology thay đổi theo thiết bị có mặt. Tách thông số tức thời, lịch sử và vết thao tác nhưng giữ đường dẫn qua lại. |
| [meteocontrol blue’Log XC](https://help-center.meteocontrol.com/en/blue-log-xm-xc/latest/power-control) | Tổng quan P/Q tại PCC và quy trình cấu hình, kích hoạt, báo cáo, xác minh. | Màn hình điều khiển hiển thị đích yêu cầu, số đo và nguyên nhân chênh lệch. Wizard có bước mô phỏng trước khi có khả năng điều khiển. |
| [SolarEdge ONE for C&I](https://knowledge-center.solaredge.com/sites/kc/files/se-user-roles-and-permissions-in-one-for-cni.pdf) | Phạm vi xem dashboard, phân tích và quyền vận hành phụ thuộc vai trò. | Thiết kế ba vai trò xem, vận hành và quản trị cho lab. Quyền cấu hình, xác nhận cảnh báo, gửi điều độ và bảo trì được định nghĩa theo hành động. |

## Màn hình và phạm vi bản đầu

| Màn hình | Nội dung và thao tác mẫu để duyệt thiết kế |
| --- | --- |
| **Tổng quan** | Dải trạng thái công trình, giờ dữ liệu, chế độ và nguồn điều độ. Sơ đồ tương tác PV → thanh cái AC → tải, lưới hai chiều, BESS sạc/xả khi có cấu hình. KPI PV/tải/lưới/BESS theo kW, SOC theo %, tổng ngày theo kWh. Biểu đồ trong ngày và danh sách cảnh báo ưu tiên. Bấm PV, lưới, tải hoặc pin để đi tới số đo tương ứng. |
| **Thiết bị** | Lọc inverter, meter PCC, PCS, BMS, tải và gateway. Chi tiết có online/offline, lần đọc cuối, thông số AC/DC/pha nếu hỗ trợ, SOC/SOH và nhiệt độ nếu có. Thêm/sửa cấu hình thiết bị lab theo profile, port ID, địa chỉ và vị trí đo. Wizard kiểm tra trùng địa chỉ, binding PCC và chiều/CT trước bước mô phỏng. |
| **Chiến lược năng lượng** | Tự tiêu thụ, sạc/xả theo lịch, TOU, peak shaving, dự phòng SOC và chế độ tay có thời hạn. Lịch tuần theo giờ công trình, có bảng nhập thao tác được bằng bàn phím, kiểm tra trùng khung giờ và xem trước chiến lược hiệu lực. Tùy chọn BESS chỉ hiện khi có lưu trữ. |
| **Điều khiển lưới** | Giới hạn xuất/nhập, zero export, giới hạn demand, giới hạn P và tùy chọn Q/PF theo capability. Hiển thị yêu cầu, đo tại PCC, setpoint hiệu lực, nguồn, TTL và lý do bị chặn. Tab nâng cao dành cho ramp, deadband, quá tải, fail-safe và nguồn điều độ. Hiển thị tách biệt từng giai đoạn lệnh mô phỏng. |
| **Cảnh báo** | Lọc theo mức độ, thiết bị, thời gian và trạng thái. Trạng thái đang xảy ra, đã xác nhận và đã hết lỗi được thể hiện riêng. Chi tiết có nguồn, thời điểm và đường dẫn tới thiết bị. Thử luồng xác nhận và xem dòng tương ứng trong nhật ký mẫu. |
| **Phân tích và nhật ký** | Chọn ngày/tuần/tháng và xem mẫu đồ thị PV, tải, nhập/xuất lưới và sạc/xả theo từng kỳ. Khoảng trống dữ liệu hiện rõ. Xem trước dữ liệu xuất CSV và bố cục nhật ký điều độ, audit thao tác và sự kiện thiết bị. PR, suất phát và so sánh inverter chỉ hiện khi bộ dữ liệu mẫu có đủ đầu vào. |
| **Hệ thống** | Thông tin công trình, múi giờ/NTP, inventory và cấu hình RS485 theo port ID. Tab mạng cho Ethernet, WAN/LAN, IP, route, Wi-Fi, cellular và IPsec theo capability. Tab tích hợp cho Modbus TCP, IEC 104, MQTT/Cloud và quyền điều độ theo profile. Tab bảo trì cho chẩn đoán, tài khoản/phiên, chứng thư, sao lưu/khôi phục, revision và OTA A/B. Những thao tác phụ thuộc dịch vụ thật hiện trạng thái và điều kiện cần để dùng. |

Off-grid/ATS, máy phát, sạc EV, VPP, FFR, tối ưu theo dự báo và điều khiển nhiều vùng là các mục mở rộng theo capability và roadmap. Bản đầu chỉ đưa chúng vào danh mục khả năng khi phù hợp với profile. Việc đóng cắt hoặc chuyển chế độ lưới thật cần contract và kiểm chứng trên target.

## Thiết kế màn hình tổng quan

Trên desktop, sơ đồ chiếm vùng chính ở bên trái. Bên phải là trạng thái PCC, mức dự phòng pin và cảnh báo cần xử lý. Dải KPI nằm ngay trên sơ đồ. Biểu đồ lịch sử ở dưới có cùng bộ màu với sơ đồ. Trên điện thoại, thứ tự đọc là trạng thái, KPI, sơ đồ, cảnh báo rồi biểu đồ. Các tùy chọn kỹ thuật nằm trong tab nâng cao để thao tác thường ngày có thể thực hiện trên một màn hình.

Nền sáng trung tính, chữ đậm rõ cấp bậc, màu riêng cho PV, tải, lưới và pin. Cảnh báo dùng cả nhãn và màu. Chiều luồng luôn có chữ nhập/xuất hoặc sạc/xả, kể cả khi giảm chuyển động. Sơ đồ ngừng hiển thị chiều khi không đủ dữ liệu. Bảng, form và menu hỗ trợ bàn phím, với focus rõ, nhãn đơn vị và nội dung tiếng Việt.

Trong kịch bản ban ngày, PV phát **128 kW**, trong đó tải dùng **84 kW**, pin sạc **24 kW** và **20 kW** xuất ra lưới. Khi đổi sang kịch bản mất dữ liệu meter PCC, nhánh lưới chuyển sang trạng thái chưa xác định và màn hình zero export chỉ rõ điều kiện đang thiếu. Kịch bản PV không pin bỏ nhánh BESS và các trường SOC khỏi màn hình vận hành.

## Cách dựng và duyệt bản xem trước

| Bước | File dự kiến | Điều kiện hoàn thành |
| --- | --- | --- |
| D1. Bố cục và tổng quan | `web_ui/design-preview/solar-ems/index.html`, `styles.css` cùng thư mục | Xác định màu, typography, cấu trúc điều hướng, sơ đồ, KPI và cảnh báo ưu tiên. Tổng quan có bố cục riêng cho desktop và điện thoại. |
| D2. Màn hình và luồng mẫu | Bổ sung màn hình trong `index.html`, trạng thái và dữ liệu trong `demo.js` cùng thư mục | Có đủ bảy màn hình. Bấm được từ tổng quan tới thiết bị và cảnh báo. Thử đổi kịch bản, xem lịch TOU và mở xác nhận giới hạn lưới. Nhãn **Dữ liệu mô phỏng** có mặt trên mọi màn hình. |
| D3. Bàn giao bản xem trước | `web_ui/design-preview/solar-ems/README.md`, `SESSION.md` | Kiểm tra mở trực tiếp `index.html` khi tắt Internet, bố cục ở 1440, 1024 và 390 px, điều hướng bàn phím, và các trạng thái dữ liệu. README nêu cách mở và các luồng mẫu để duyệt. |

Mở `index.html` trực tiếp từ thư mục là đủ. Trang nạp CSS và JavaScript từ cùng thư mục, dùng dữ liệu mẫu có sẵn và không cần máy chủ local hay bước build. Trong trình duyệt, kiểm tra các kịch bản PV-only, PV+BESS, meter PCC mất dữ liệu, lịch TOU trùng giờ và vai trò chỉ xem. Đây là các ca duyệt thiết kế và cách thể hiện trạng thái.

## Ranh giới của bản thiết kế

Kịch bản mẫu có topology, thiết bị, capability, thời điểm và chất lượng dữ liệu. Số đo mất dữ liệu hiển thị là không khả dụng. Số đo cũ có nhãn và thời điểm lấy mẫu. Công suất và điện năng có đơn vị riêng. Luồng điều độ minh họa riêng các bước `accepted`, `dispatched`, `readback-verified` và `effect-observed`.

Bản xem trước dùng dữ liệu cố định và trạng thái trong tab trình duyệt. Thao tác gửi lệnh, lưu cấu hình, xác nhận alarm và bảo trì chỉ minh họa kết quả trên màn hình. Bộ file tĩnh là tài liệu duyệt giao diện, tách khỏi build/runtime của gateway, nên không cần migration cấu hình hoặc dữ liệu.

Khi thiết kế được chốt, có thể dùng lại bố cục, cách đặt tên, bộ màu và các ca trạng thái để làm ứng dụng Vue theo [kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md). Kết nối thật có phạm vi triển khai riêng. Xem [định hướng HTTP API](../../schemas/api/README.md) và [Manager config IPC](../architecture/manager-config-ipc-contract.md). Việc duyệt bản tĩnh áp dụng cho D1–D3.
