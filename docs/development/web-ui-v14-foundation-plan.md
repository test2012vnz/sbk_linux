# Kế hoạch API nền cho Web UI v14

Ngày 16/12/2026. Đợt này ưu tiên API quản trị cho Mạng, OTA và cấu hình
board. Ba màn hình LAN, Cập nhật firmware và RS485 trong draft v14
là đầu vào để xác định dữ liệu, quyền và thao tác API. Việc tích hợp
giao diện, dựng lại Web và rà lựa chọn công nghệ frontend thuộc đợt
sau. Kế hoạch tổng hiện ghi Vue 3, TypeScript và Vite làm phương án
tham chiếu cho Web. [Draft v14](../../web_ui/HelioGate-Smart-Datalogger-v14.html)
· [Công nghệ trong kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## Đợt API đầu tiên

| Nhóm | Đã có | Đầu ra cần hoàn thành |
| --- | --- | --- |
| **Mạng** | Manager có ConfigOwner và revision. Net-agent đã kiểm DHCPv4, IPv4 tĩnh, DNS, readback và rollback ở lab. | Chốt OpenAPI cho API đọc mạng version 1. Trả cấu hình mong muốn từ Manager và trạng thái quan sát có tuổi dữ liệu từ chủ policy mạng. Dùng port ID và role WAN/LAN. Trả unavailable khi owner hoặc quan sát chưa sẵn sàng. [ConfigOwner](../architecture/config-owner-contract.md) · [Net-agent](net-agent-lab.md) |
| **OTA** | Web OTA Horus có upload/status/install, kiểm admin và Origin phía server, đọc trạng thái theo job ID qua reboot. | Rà đường API đã có, chuẩn hóa tài liệu client và bổ sung ca hồi quy còn thiếu. Kiểm upload lỗi, giới hạn dung lượng và đọc lại trạng thái theo job. Tái dùng quyền ghi slot của Root và kết quả confirm/rollback của owner. [API Web OTA Horus](../boards/sbk-edge-horus/web-ota.md#quyền-và-trạng-thái) |
| **Board** | `GET /api/v4/hardware/capabilities` đọc trạng thái Ethernet và metadata UART theo ID và revision từ Runtime. | Kiểm lại API v4 với các profile khác nhau. Chỉ bổ sung API đọc thông tin board nếu thiếu model/revision hoặc định danh profile mà đã có nguồn chính thức. Khi dữ liệu cũ hoặc Runtime mất, API phải biểu diễn rõ trạng thái đó. [Schema v4](../../schemas/api/hardware-capabilities-v4.schema.json) · [Kết quả Horus](../boards/sbk-edge-horus/compact-ab.md#pl10-trên-cùng-board) |

CP0 xác định request, response, quyền, version và ca lỗi của từng
route. Với mạng, API đọc tách revision đã lưu và giá trị Linux quan
sát được. Với board, số lượng Ethernet/RS485 lấy từ profile. Với
OTA, giữ ba route hiện hành và dùng cùng job ID khi truy vấn lại.
Hợp đồng mới dùng schema riêng theo version. Các đọc API loại
credential, token và đường dẫn nội bộ.

## API ghi ở đợt tiếp theo

Sau khi nhóm đọc và hồi quy OTA đạt, chốt riêng lưu và áp cấu hình
Ethernet. Bắt đầu với WAN DHCP hoặc tĩnh theo capability. Manager
kiểm quyền, dữ liệu và revision kỳ vọng. Chủ policy mạng áp cấu
hình, đọc lại kernel và phát receipt. API phân biệt đã lưu, đang
áp, đã xác nhận và thất bại. Mở đổi IP LAN sau khi đã kiểm listener,
IP SAN, firewall, đường kết nối lại và rollback có thời hạn.
[Contract cấu hình](../architecture/manager-config-ipc-contract.md#4-operations-và-projection)
· [HTTPS LAN](pl10-manager-https.md#truy-cập-bằng-ip-lan-của-board)
· [Kế hoạch API ghi WAN](network-wan-write-plan.md).

Thay topology board đi theo xem trước profile, kiểm schema/binding
và diff theo port ID. Một đợt sau mới mở lưu candidate, maintenance,
restart Runtime và khôi phục generation trước. Tham số polling thuộc
cấu hình công trình. [Hardware config v1](hardware-config-v1.md).

## Phạm vi file và checkpoint

Các thay đổi dự kiến tập trung tại `apps/manager/web/`, OpenAPI và
schema trong `schemas/api/`, cùng fixture trong `tests/pl10/`.
Dùng `ConfigOwner` và adapter mạng hiện có. Nếu cần API ghi hoặc
adapter mới trong `apps/manager/` hay `apps/net-agent/`, chốt phạm
vi ở checkpoint tương ứng. API v4, các route OTA đã phát hành và
schema persistent tiếp tục là đầu vào tương thích cho đợt đầu.
Draft HTML dùng để đối chiếu yêu cầu. Các fixture API dùng trang thử
tối thiểu khi launcher phụ thuộc vào HTML. Hành vi của đợt đã triển
khai được mô tả trong [contract API](web-ui-v14-foundation-api.md).

| Mốc | Điều kiện đạt |
| --- | --- |
| **CP0 · Contract** | Chốt route dùng lại, route cần thêm, nguồn authoritative và quyền. Có OpenAPI, payload mẫu và ma trận trạng thái lỗi. |
| **CP1 · API đọc trên Ubuntu VMware** | Gọi HTTPS bằng client test và CA đã xác minh. Kiểm quyền, cấu hình mạng đã lưu và trạng thái quan sát, board với profile 1/2 cổng và Runtime mất hoặc dữ liệu cũ. |
| **CP2 · Tích hợp OTA** | Gọi route hiện hành trong môi trường cách ly. Kiểm upload ngắt, sai hash/chữ ký, quota, quyền, truy vấn lại job, confirm và rollback theo bằng chứng backend. Dùng lại kết quả khi đầu vào khớp. |
| **CP3 · Bàn giao API** | Hồi quy API và kiểm hợp đồng để đợt frontend sau có thể dùng trực tiếp. Nếu xuất ảnh firmware, kiểm trần flash 256.000.000 byte và QEMU 256 MiB RAM, ghi `MemAvailable`, OOM và provenance. |

Sau mỗi checkpoint lưu bằng chứng, dọn khóa thử, dữ liệu tạm và
build hết tham chiếu. Nghiệm thu trên Horus thuộc đợt riêng. Phần sửa
source, test và schema chờ duyệt theo AGENTS.md.
[Quy tắc checkpoint](testing-checkpoints.md).
