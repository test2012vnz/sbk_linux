# MX05 CP2b · Cảnh báo trong Web PL10

CP2b xây trên [lõi Runtime → Manager trong RAM](mx05-ram-alarm-lab.md)
và [HTTPS PL10](../development/pl10-manager-https.md). Manager là owner
cảnh báo. Web PL10 chạy process riêng, hiển thị một view hiện tại trong
trang **Sự kiện** và chuyển ACK từng occurrence. Runtime tiếp tục là
owner của RS485 và công bố telemetry.

## Cấu hình LAB

- Bật `SBK_EDGE_ENABLE_MANAGER_WEB` và `SBK_EDGE_ENABLE_MX05_LAB` khi build.
  Dùng HTTPS loopback và CA đã cấp cho fixture PL10.
- Tạo cặp key LAB bằng `sbk-edge-manager-config-lab mx05-web-key DIR`.
  Cấp `mx05-web.public` vào thư mục key Manager. Giữ private key cho
  process Web theo đúng policy file/key hiện có. Trong Manager
  `run-config`, bật IPC cảnh báo bằng `mx05.web_actors`, là object có tối
  đa 16 account đã provision ánh xạ tới actor số dương, duy nhất. Giá trị
  `actor` của CP2a vẫn dành riêng cho pipe fixture.
- Trong config PL10, `mx05` gồm `endpoint_directory`, `secret_key_file`,
  `public_key_file`, `server_key_file`, trỏ tới endpoint Manager và cặp key
  Web. Route trả 404 khi không có extension. Manager và Web thương lượng
  `manager.alarms.mx05.v1` trên IPC. Layout tài khoản Web và các cặp peer
  config cũ tiếp tục chạy với schema hiện hành.

## API và vòng đời

| Route | Hành vi |
| --- | --- |
| `GET /api/v1/alarms/current` | Viewer, operator và admin đọc được. Kết quả gồm epoch Manager, occurrence hiện tại nếu có, quyền ACK của phiên Web và chất lượng nguồn. Công suất/tuổi mẫu là `null` khi nguồn unavailable. Manager mất kết nối được báo lỗi riêng. |
| `POST /api/v1/alarms/ack` | Operator hoặc admin, exact Origin, JSON tối đa 512 byte. Body gồm epoch Manager, rule ID và occurrence ID. Manager đối chiếu account từ peer Web với actor provision. ACK lặp giữ actor và thời điểm của lần ghi đầu tiên. Epoch cũ hoặc occurrence đã hết trả 409. |

Hai đường dùng phiên PL10, `no-store` và deadline tối đa 500 ms gồm cả
hàng đợi. Lệnh ACK còn bị chặn bởi hạn phiên. Web recheck quyền trong
executor trước khi cấp lệnh sang IPC. Logout hoặc đăng nhập thay phiên
trước lúc bàn giao IPC làm lệnh đang đợi mất quyền. Manager enqueue một
lần cho request IPC đang pending, kiểm lại actor và bộ ID trong worker.
Worker kết thúc ACK còn trong hàng đợi với `stopped` khi bắt đầu dừng,
hoặc với `deadline_expired` nếu tới hạn trước khi xử lý. Nếu kết quả POST
bị mất, UI đọc lại GET. Browser chuyển occurrence ID 64 bit dưới dạng
chuỗi thập phân. Chi tiết response và status ở [OpenAPI](../../schemas/api/manager-web-v1.openapi.json).

- Runtime restart làm mất số đo tạm thời. Manager giữ cảnh báo và ACK,
  rồi xử lý các mẫu mới theo delay CP2a khi Runtime trở lại.
- Manager restart tạo epoch mới. Chế độ RAM bắt đầu view rỗng. Khi
  bật `mx05.store`, Manager phục hồi cùng occurrence và ACK đã commit.
  Token từ epoch cũ vẫn trả `409`. Phiên Web vẫn thuộc process PL10.
- Khi kho từ chối ghi, Web trả `503 manager_unavailable` hiện có. Khi
  mất phản hồi hoặc hết deadline sau bàn giao ACK, Web đọc lại `GET`.
  Actor được xác minh qua trạng thái Manager trong fixture, cùng hợp đồng
  `acknowledged` hiện dùng cho Web.
- PL10 restart xóa phiên Web. Sau đăng nhập lại, view đến từ Manager cùng
  occurrence và ACK đang còn trong RAM.

Ca thực tế dùng Manager, Runtime, SG33CX PTY và PL10 HTTPS native. Fixture
`tests/pl10/mx05_web_test.py` dùng HTTP client có CA riêng và Firefox
headless bật xác minh certificate. Ma trận và trạng thái nghiệm thu ở
[checkpoint CP2b](../development/mx05-cp2b-pl10-web-plan.md).
Các ca hàng đợi, burst và TSan được theo dõi ở
[CP3 LAB](../development/mx05-cp3-ram-lab-plan.md).

Profile cài đặt x86_64 có thể bật cùng adapter Web khi dùng
[launcher production MX05](mx05-production-launcher.md).

Fixture nhận `--durable-directory` để mở kho SQLite LAB, cùng
`--web-page` để dùng trang đã có mục cảnh báo. Ca API dùng volume
thử tối đa 8 MiB được mount riêng. Fixture mở lại Manager trước ca làm đầy
để SQLite cần chỗ cho rollback journal. Dữ liệu cấu hình và khóa LAB nằm
ngoài volume thử.
