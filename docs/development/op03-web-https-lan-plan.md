# OP03 qua Web UI trên HTTPS LAN

Phương án đã duyệt, chỉ chạy trên Ubuntu VMware. Điểm xuất phát là adapter
OP03 qua ConfigOwner đã đạt 14/14 ca ở Debug, Release và ASan/UBSan. Lượt này
nối đường đi từ trình duyệt đến cùng ConfigOwner. Phạm vi phục hồi gồm
`site.json` và chính sách `storage.json`. Giữ từng byte `network.json`, giữ
generation confirmed và dùng luồng apply hiện hành sau khi lưu.

## Giao diện và API đề xuất

Nối mục **Bảo trì → Sao lưu & khôi phục** của PL10 vào cùng origin HTTPS.
Quản trị viên tải bản sao hoặc chọn một tệp JSON để xem preview. Preview
hiển thị nhóm site/storage thay đổi, phiên bản đích, trạng thái mạng và lý do
bị chặn. Chỉ bật **Phục hồi** khi preview hợp lệ và người dùng xác nhận.
Hiển thị `saved` là đã lưu, cùng yêu cầu apply hoặc restart consumer nếu có.
Trong chế độ gateway live, mục này dùng OP03 thay luồng bản nháp mô phỏng.
Giữ dữ liệu trong RAM của phiên và xóa preview khi đổi tệp, đăng xuất hoặc
hết hạn. Dùng text khi hiển thị tên tệp/lỗi. Không đưa gói vào localStorage
hoặc ghi payload, cookie và ticket vào log.

| API cùng origin | Hành vi |
| --- | --- |
| `GET /api/v1/config-backup/export` | Xuất file JSON từ generation active đã confirmed. Tải dưới dạng attachment, `Cache-Control: no-store`. |
| `POST /api/v1/config-backup/preview` | Nhận body là gói JSON. ConfigOwner kiểm board, store, epoch, schema và hash. Trả summary, version đích, ID preview và ID operation khi hợp lệ. Preview có network khác chặn cả gói. |
| `POST /api/v1/config-backup/restore` | Nhận ID preview. Kiểm lại quyền và CAS rồi giao việc cho ConfigOwner. Trả trạng thái đã nhận cùng ID operation để UI theo dõi. |
| `GET /api/v1/config-backup/operations/{id}` | Trả trạng thái của operation thuộc tài khoản quản trị đã gửi. Sau mất phản hồi hoặc restart, đăng nhập lại nếu cần rồi tra cùng ID. |

## Quyền và ranh giới ghi

- Thêm quyền `config_backup` chỉ cho `admin` trong `SessionAuthority`. Áp dụng
  cho export, preview, restore và tra operation ở backend. Kiểm cookie phiên
  ở lúc nhận và trước khi chuyển vào Manager. Cả hai POST phải có `Origin`
  đúng HTTPS LAN. Nếu GET có Origin thì cũng đối chiếu. Dùng listener HTTPS
  LAN cổng 443, bind theo IP/interface, chứng thư LAB có IP SAN và CA được
  tin cậy.
- Web chỉ chuyển lệnh OP03. Đề nghị kênh `AF_UNIX` riêng có frame giới hạn và
  kiểm `SO_PEERCRED` hai đầu theo UID Web/Manager được provision. Pin thư mục
  socket theo cấu hình launcher và kiểm quyền bằng fixture tách UID.
  Manager ánh xạ session handle nội bộ và actor từ Web đã xác thực. ID board
  lấy từ fixture startup bảo vệ quyền. Cookie HTTP và account do browser
  khai không đi vào IPC. ConfigOwner vẫn là nơi duy nhất ghi store.
- Giữ ticket trong RAM Manager, gắn với phiên, actor, payload, version đích
  và instance Manager. Một preview còn hiệu lực mỗi phiên và giới hạn tổng
  trong cấu hình LAB. TTL tối đa hai phút và không vượt hạn phiên. Đăng xuất,
  đổi phiên hoặc restart làm ticket cũ không dùng được. Deadline và admission
  được kiểm trước lúc dispatch và ở ranh giới ghi. Operation đã commit tra
  lại theo actor bằng `query_operation`. Retry cùng operation không tạo
  revision thứ hai. Nếu version thay đổi, báo conflict và yêu cầu preview lại.
- Gói JSON có trần `config_backup_max_bytes` là 446.464 byte. Đề nghị dùng đọc
  streaming có giới hạn riêng cho route preview. Kiểm phương thức, quyền,
  Origin và `Content-Length` trước khi nhận body. Dùng JSON không nén và từ
  chối encoding ngoài contract như OTA hiện có. Đếm byte thực, chỉ cho một
  upload OP03 đang đọc mỗi Web LAB, đặt deadline và trả `413` nếu vượt. Commit và status
  đi qua request nhỏ. CP0 dùng lại cách OTA cấu hình trần listener cùng
  `registerSyncAdvice`, rồi kiểm quota 4 KiB vẫn áp trước khi giữ body của
  các route JSON hiện hành. Quota Manager Config IPC giữ nguyên. Đo RAM khi
  nhận gói sát trần. Không ghi upload ra đĩa. Nếu CP0 chưa giữ được quota ở
  đầu route, chốt lại cách tiếp nhận với PL10 trước khi triển khai.

## Kiểm trên Ubuntu VMware

| Mốc | Phạm vi và điều kiện đạt |
| --- | --- |
| CP0 · Contract và fixture | Chốt OpenAPI, quyền admin, kích thước body và ràng buộc Web–Manager. Dùng Firefox với CA/SAN chuẩn và `pl10-https-lan-process` có LAN/WAN namespace tách biệt. Dùng ext4 riêng cho ConfigOwner và fixture launcher tách UID đã có. |
| CP1 · Quyền và preview | LAN HTTPS hợp lệ hoạt động. WAN không vào được kể cả route tới IP LAN. Session thiếu/hết hạn trả `401`, viewer/operator/restricted và Origin sai trả `403`. Sai board/schema/store, network khác và gói quá cỡ bị chặn. So active/confirmed và hash trước/sau preview. |
| CP2 · Restore end-to-end | Firefox tải backup, preview đúng khác biệt rồi xác nhận. Chỉ đổi site/storage đúng một revision; SHA-256 `network.json`, IP/route/firewall và HTTPS LAN giữ nguyên. Kiểm đổi file, logout, ticket của phiên khác, stale CAS và bấm hai lần. Mất phản hồi hoặc dừng Manager trước/sau đổi binding vẫn tra được kết quả phù hợp và không ghi lần hai. |
| CP3 · Hồi quy và bàn giao | Chạy lại nhóm OP03 ConfigOwner, PL10 HTTPS LAN/browser và permission/launcher sử dụng. Kiểm route OTA, WAN và MX05 theo phần Web dùng chung bị chạm. Lưu log, hash, mức RAM tăng và receipt. |

PL10 phụ trách trang Web, session/Origin và fixture trình duyệt/LAN. Phần
Manager phụ trách adapter IPC, authority, trạng thái operation và đối chiếu
bằng chứng. File dự kiến gồm `apps/manager/web/https_main.cpp`,
`session_authority.*`, `web_ui/HelioGate-Smart-Datalogger-v14.html`, adapter
OP03 phía Manager, cấu hình launcher LAB, `schemas/api/manager-web-v1.openapi.json`
và fixture `tests/pl10/`. Xác nhận artifact HTML thực sự được Web nạp trước khi
chỉnh UI. Công tắc LAB bật riêng, giữ tương thích với cấu hình Web cũ và giữ
định dạng backup v1 cùng schema store. Horus nằm ngoài phạm vi đợt này.

[Kết quả kiểm Web](../../build/evidence/op03-web-vmware/receipt.md) ·
[Biên nhận OP03 VMware](../../build/evidence/op03-vmware/receipt.md) ·
[Contract ConfigOwner](config-owner.md#sao-lưu-và-phục-hồi-cấu-hình-op03-trên-vmware) ·
[Fixture LAN PL10](../../tests/pl10/https_lan_test.py)
