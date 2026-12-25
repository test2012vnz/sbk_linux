# OP01 CP2 · Tích hợp history và volume dữ liệu

## Luồng Runtime → Manager

Build với `SBK_EDGE_ENABLE_HISTORY_STORAGE=ON`. Khi deployment khai báo
`history_socket`, `sbk-edge-runtime-service` chuyển snapshot đã tạo cho
Manager qua Unix datagram nội bộ. Lần gửi dùng `MSG_DONTWAIT`. Hàng đợi
kernel hữu hạn, Runtime đếm frame bị từ chối và tiếp tục polling. Frame v1
giữ Runtime epoch, config revision, identity generation, device, sequence,
PointId, kênh, quality và thời điểm monotonic riêng của từng điểm. Mỗi
frame tối đa 128 điểm. Manager kiểm UID của Runtime qua `SCM_CREDENTIALS`
và quản lý socket bằng lock trong thư mục IPC riêng.

Manager đọc policy theo view của ConfigOwner ở startup. Worker lưu trữ
nhận snapshot ngoài luồng ConfigOwner và lấy mốc UTC từ đồng hồ Linux khi
kernel báo đồng bộ. Worker loại mẫu quá tuổi, lặp hoặc đến sau khi cửa sổ
đã chốt. Bước nhảy đồng hồ làm bỏ cửa sổ còn trong RAM. Worker giữ tối đa
192 chuỗi-đoạn đang mở, 1.202 mẫu mỗi cửa sổ và batch tối đa 512 dòng.
History ghi theo phút, có giá trị rỗng theo quality và ghi khoảng thiếu
khi có mốc bắt đầu/kết thúc của lần volume unavailable. Khi gắn lại volume,
worker kiểm định danh thiết bị và mount ID trước khi mở lại. SQLite history
vẫn dùng schema v1 của OP01.1.

Status `history_storage` báo online, accepted, dropped, committed và gaps.
Status health của Runtime, Manager và Connector cho OTA dùng contract
hiện có. Journal event trên eMMC ghi chuyển trạng thái volume và
projection revision sau khi ConfigOwner confirm. Mailbox audit có một
slot và không chặn ConfigOwner. Các event cần UTC hợp lệ. Khi p8 còn dưới
8 MiB trống, worker ngừng thêm journal. Journal commit của ConfigOwner
vẫn là file thuộc config store.

## Vị trí và vòng đời

| Kho | Owner | Đường dẫn với policy mặc định |
| --- | --- | --- |
| History | Manager | `/run/horus/sd/history/history.db` |
| Outbox baseline | Connector | `/run/horus/sd/outbox/delivery.db` |
| Event/audit journal | Manager | `/data/journal/events.db` |

Hồ sơ Horus có tùy chọn `configure --storage-sd-partuuid <uuid>`. Rule
udev yêu cầu mount chỉ khi đúng PARTUUID và thiết bị MMC báo loại SD.
Luồng provision Horus tạo thư mục IPC và journal theo UID 1101 sau khi xác
minh p8 hiện đang mount từ eMMC. SD ext4 cần chuẩn bị sẵn hai thư mục riêng
quyền 0700. `history` thuộc UID/GID 1101 và `outbox` thuộc 1103.
Worker kiểm block device thực, mount ID, filesystem và quyền trước mở
DB. Mount rỗng, sai thiết bị, chỉ đọc hoặc thiếu đều làm kho phụ thuộc
unavailable. Các DB phụ thuộc SD không tạo ở userdata khi thiếu SD.

History đặt trần 30.208 page 4 KiB, yêu cầu checkpoint WAL từ 4 MiB và
retention mục tiêu 7 ngày. Outbox SQLite có trần 14.848 page 4 KiB, WAL
checkpoint và một luồng riêng mỗi đích. Record tối đa 64 KiB. Khóa capture
tăng theo luồng, lặp cùng capture khi còn pending chỉ được nhận với cùng
payload. ACK chỉ tiến qua đầu hàng đợi của đích tương ứng. Outbox nằm ở
backend dùng trong fixture hai đích. Việc nối adapter MQTT/đích thật vào
backend này thuộc phần tích hợp NB02 còn mở. Archive IEC104 phục vụ proof
OTA hiện vẫn ở vị trí r21 và có contract replay riêng.

Thay policy volume yêu cầu khởi động lại Manager để đọc lại view. CP2
không tự chuyển DB cũ. Cả hai slot cần đọc được generation có
`storage.json` trước khi lưu file đó trên Horus. Build fixture không tạo
ảnh RKFW mới hoặc kết luận đạt ngân sách của toàn firmware.

## Kiểm thử

Native build fixture riêng với các dependency đã khóa.

```sh
cmake -S tests/storage_cp2 -B build/storage-cp2 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/storage-cp2
ctest --test-dir build/storage-cp2 --output-on-failure
```

Fixture guest chạy ELF ARM64 trong initramfs với disk userdata ext4 đúng
256.000.000 byte. Runner khởi động QEMU với 256 MiB và tắt mạng, chờ báo
thiếu SD rồi hot-plug đĩa thứ hai qua QMP. Guest kiểm mount chỉ đọc,
mount ghi được, tháo mount có handle đang mở và gắn lại. Oracle đọc
aggregate, gap, journal và hai ACK độc lập từ SQLite. Bằng chứng này
đo RAM của guest fixture. Đo toàn firmware Horus và chạy OTA/B8 trên cùng
ảnh tích hợp là gate riêng.

## Nghiệm thu lưu trữ bench trên Horus A2 r29

History SQLite và MQTT outbox dùng SD ext4 theo PARTUUID, event journal
dùng eMMC p8. Trên Horus thật, history giữ đủ 37 aggregate cũ qua
unmount/mount, `quick_check=ok` và worker tiếp tục ghi. Outbox giữ dữ
liệu pending và gửi bù đủ cả hai đích trong ca mất broker qua LAN và ca
mount lại. Manager giữ journal eMMC mở xuyên suốt. Tháo/gắn thẻ vật lý
chờ người tại hiện trường. [Biên bản và tiêu chí HIL](../../build/evidence/horus-r29-sd-board/report.md#ca-rút-và-cắm-lại-thẻ-vật-lý-tại-hiện-trường).
