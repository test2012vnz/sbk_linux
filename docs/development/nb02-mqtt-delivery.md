# NB01/NB02 · MQTT/TLS từ outbox trên SD

`sbk-edge-connector` có chế độ MQTT opt-in qua
`SBK_EDGE_ENABLE_MQTT_DELIVERY=ON`. Target dùng libmosquitto khóa trong
`dependencies.lock.json` và OpenSSL đang dùng trong firmware. Broker
Mosquitto chạy ngoài firmware trong môi trường VMware. Connector đọc
projection EVN hiện hành từ Runtime qua IPC và kỳ UTC từ nguồn thời gian
hiện có. Payload bench là `sbk.evn.telemetry.v1` theo điểm EVN, có quality
và giá trị null khi điểm chưa có hoặc hết hạn. Contract này dành cho
Mosquitto bench. Hợp đồng SolarBK về toàn bộ thiết bị và xác nhận ứng
dụng vẫn cần đối chiếu với backend.

## Cấu hình và xác nhận

Trong `connector.json`, mục `mqtt_delivery` nhận `sd_data` với
`mount`, `device` và danh sách `destinations` từ một đến bốn mục. Mỗi
mục có `id`, `host`, `port`, `topic`, `client_id`, `ca_file`,
`certificate_file`, `key_file` và `period_seconds` từ 1 tới 3.600.
Profile Horus bench dùng chu kỳ 120 giây. Khi tạo profile, truyền
`configure --storage-sd-partuuid <uuid> --mqtt-destinations <json>`.
File JSON chứa danh sách trên, dùng đường dẫn dưới
`/data/horus-ota/mqtt/` cho CA và danh tính MQTT đã provision. File key
thuộc Connector (`1103:1103` trên Horus bench), quyền `0600`. Adapter
xác minh server theo CA và hostname hoặc IP trong SAN, dùng chứng chỉ
client để kết nối TLS. Cấp ba file CA, chứng chỉ và private key cho
từng thiết bị trên userdata sau khi cài. Export firmware chỉ tham chiếu
đường dẫn cấu hình. CA OTA dùng để kiểm chữ ký gói là chứng thư riêng.

Profile tham chiếu phân vùng ext4 của SD qua PARTUUID. Mount tại
`/run/horus/sd` phải khớp đúng thiết bị. Thư mục `history` và `outbox`
trên SD thuộc Manager (`1101:1101`) và Connector (`1103:1103`), lần lượt,
với quyền `0700`. Thiếu SD hoặc volume chỉ đọc khiến các kho SD tạm
không nhận dữ liệu mới. Event journal của Manager nằm trên eMMC.

SQLite `delivery.db` chỉ mở ở thư mục `outbox` trên mount SD đã đối
chiếu block device và mount ID. Worker giữ tối đa một snapshot chờ và
một gói đang gửi mỗi đích. I/O SD và mạng chạy ngoài vòng polling.
Connector ghi gói bằng WAL và `synchronous=FULL` trước khi gọi
`mosquitto_publish`. Dùng MQTT 3.1.1 QoS 1. PUBACK khớp packet ID
mới cho phép commit ACK của đầu stream. Nếu SD bị tháo sau publish, ACK
cũ không được xóa hàng ở một mount khác. Retry hoặc restart đọc lại
đúng ID và byte đã commit. Subscriber có thể nhận lại cùng ID khi mất
ACK. Thay routing hoặc client ID tạo stream khác và giữ backlog cũ ở
stream ban đầu.

## Quota

Trần outbox là 14.848 page × 4 KiB, tổng 58 MiB cho DB. Mỗi stream có
trần 24 MiB payload pending và 4.096 gói. Kích thước gói tối đa 64 KiB.
Worker yêu cầu checkpoint khi WAL vượt 4 MiB và từ chối append mới khi
volume còn dưới 1 MiB cộng kích thước gói. Kho giữ các gói pending khi
chạm quota và trả `full`. Checkpoint đo tổng DB, WAL, SHM, kiểm ACK
giải phóng chỗ và tiếp tục gửi sau khi SD có dung lượng. History và event
journal dùng kho do Manager sở hữu. Archive IEC104 tiếp tục dùng
contract replay và proof OTA đã có.

## Kiểm trên VMware

Fixture `tests/storage_cp2` build native và ARM64 với
`SBK_EDGE_ENABLE_MQTT_DELIVERY=ON`. Dùng Mosquitto có TLS trên loopback
của VMware cùng hai topic và client ID riêng. ARM64 guest giới hạn 256
MiB, boot khi thiếu SD rồi hot-plug disk ext4, chuyển mạng xuống/lên và
mở lại worker để kiểm replay. Fixture quota ghi đủ đến giới hạn stream,
ép đĩa ext4 còn dưới ngưỡng admission, rồi kiểm ACK của gói đã commit
vẫn tiến độc lập. Tải đối chứng đưa 3.000 điểm/giây vào worker history
cùng MQTT chạy. Ảnh Horus compact r22 được kiểm riêng trong guest 256 MiB
với cùng model eMMC và gói ký cho ca tải/quota, B1 confirm, rollback và
A2 đóng rồi replay B8. Guest giữ đúng hash các phân vùng p3–p7 và registry
sau replay. Cấu hình MQTT của ảnh r22 dùng broker VMware, PARTUUID SD thử
và danh tính TLS cấp riêng khi chạy phép đo.
[Bằng chứng và RAM theo pha](../../build/evidence/nb02-horus-compact-vmware/report.md)

Fixture ARM64 cũng hỗ trợ `run_guest.py --mqtt --sd-partuuid <uuid>
--wrong-sd <image>`. Runner gắn thẻ GPT ext4 sai PARTUUID trước và chỉ
gắn thẻ đúng sau khi guest từ chối thẻ sai. Guest xác minh ext4, tạo
đường dẫn by-partuuid, ghi outbox khi ngắt mạng rồi unmount SD. Khi
mount lại và mở worker, cả hai đích gửi bù qua TLS/QoS 1 mà không chờ
mẫu mới. Lượt tải song song kiểm giao dịch history cùng DB outbox trên
volume đã xác minh. Fixture chạy với UID 0. Trên Horus, thư mục dùng
UID của Manager và Connector theo cấu hình ở trên.
[Hồ sơ kiểm PARTUUID](../../build/evidence/horus-r28-sd-quota-vmware/report.md).
