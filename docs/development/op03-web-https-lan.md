# OP03 qua HTTPS LAN trên Ubuntu VMware

Mục **Bảo trì → Sao lưu & khôi phục** trong Web PL10 chuyển sang OP03 khi
Manager Web được bật mục `op03`. Quản trị đăng nhập, tải bản sao JSON,
chọn tệp và xem thay đổi site/storage trước khi xác nhận. Trang hiển thị
mã thao tác để tra lại kết quả. Dữ liệu upload và preview nằm trong RAM.
Chế độ mô phỏng hiện có tiếp tục dùng màn hình mô phỏng của PL10.

## Contract

Web nhận `op03.socket` và `op03.manager_uid` từ cấu hình cục bộ. Tùy chọn
yêu cầu HTTPS LAN cổng 443. Web bind theo IP và interface đã provision,
đồng thời kiểm chứng thư có IP SAN tương ứng. Các API OP03 chỉ cho admin.
POST yêu cầu Origin HTTPS LAN khớp chính xác. Cả GET cũng kiểm nếu client
gửi Origin. Web kiểm lại phiên ở lúc thực thi. JSON preview có trần
446.464 byte, `Content-Length` bắt buộc, một upload đồng thời và hạn đọc
10 giây. Route JSON thường giữ trần 4 KiB. Export trả file attachment và
no-store. Cấu hình API tại [OpenAPI PL10](../../schemas/api/manager-web-v1.openapi.json).

Web nối tới `ConfigBackupServer` qua Unix socket riêng. Cả hai đầu đối
chiếu `SO_PEERCRED` với UID đã cấp. Manager giữ lock và kiểm quyền thư mục
socket trước bind. IPC mang handle phiên nội bộ và account do Web xác thực.
Cookie trình duyệt nằm ở Web. Manager giữ tối đa bốn ticket, mỗi phiên có
một preview chưa gửi, với hạn tối đa hai phút và theo hạn phiên. Logout
thu hồi handle. Sau restart Manager, tra operation bền vững theo actor
đã xác thực. Một receipt `operation_unknown` trước commit cho phép preview
lại rồi tạo thao tác mới. UI dùng cùng mã operation nếu POST mất phản hồi.

ConfigOwner vẫn là writer duy nhất. Sau preview, `restore` dùng store,
binding, epoch, revision và generation trong CAS. File mạng trùng byte
và metadata, kể cả khi đến worker. `saved` là generation đã lưu và giữ
confirmed cũ. Apply hoặc restart consumer theo luồng hiện có.

## Cách kiểm

Fixture `tests/pl10/config_backup_https_test.py` chạy binary Manager Web
và probe với `ConfigOwner` cùng `FileConfigStore` thật trên ext4 VMware.
Gateway và peer WAN có namespace riêng. Kịch bản dùng HTTPS 443, CA thử
riêng và IP SAN. Tùy chọn biến `OP03_FIREFOX`, `OP03_GECKODRIVER`,
`OP03_CERTUTIL` chạy Firefox headless với xác minh chứng thư. Tham số script
theo thứ tự là đường dẫn Web binary trong sandbox, Owner probe trong sandbox,
source snapshot host, wrapper bwrap và thư mục ext4 đã tạo riêng.

Đợt này tích hợp vào Web PL10 và composition ConfigOwner của fixture VMware.
Việc cấp UID và board ID qua launcher production là checkpoint riêng. Không
thay đổi firmware Horus.

[Plan đã duyệt](op03-web-https-lan-plan.md) ·
[Contract ConfigOwner](config-owner.md#sao-lưu-và-phục-hồi-cấu-hình-op03-trên-vmware)
