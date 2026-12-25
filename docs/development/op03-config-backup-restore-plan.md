# OP03 · Phương án sao lưu và phục hồi cấu hình

Phạm vi đã duyệt là CP0–CP3 trên Ubuntu VMware. Mục tiêu là export,
preview và restore qua một ConfigOwner, giữ hành vi commit và recovery
của cấu hình hiện có. Phương án chỉ dùng file/volume fixture trên VMware.

## Phạm vi v1

- Export JSON version 1 khi active và confirmed cùng trỏ một generation
  authoritative của binding hiện tại. Ghim một snapshot cho cả gói.
  Bản sao mang `site.json`, `network.json` và
  `storage.json` nếu có. Metadata ghi định danh board đã provision,
  profile/hash phần cứng, store, binding, epoch/revision nguồn và
  schema/hash từng tài liệu. Đối chiếu với danh tính đích do ConfigOwner
  nhận từ bootstrap đã xác thực. Kiểm cùng board, store, binding, epoch
  và profile. Từ chối bản từ board hoặc store khác kể cả dùng cùng
  profile, bản từ trước khi reset, và đích chưa xác minh được danh tính.
  CP0 chốt nguồn định danh cụ thể trước khi bật restore. Đây là phục
  hồi trong cùng board, store và epoch.
- Restore v1 khôi phục `site.json` và chính sách `storage.json` trong cùng
  generation. `network.json` có mặt để kiểm tương thích. Nếu nội dung mạng
  đã normalize khác hiện hành, preview hiển thị nhóm có khác biệt và
  chặn commit cả gói. Thay đổi mạng cần quy trình apply/readback/rollback
  WAN riêng. Lưu policy storage có thể yêu cầu restart consumer. Báo đúng
  trạng thái và yêu cầu kiểm volume đích theo policy hiện hành. Nếu
  active có `storage.json` mà bản sao cũ thiếu file này, preview chặn
  theo chính sách save hiện tại. Không chuyển DB giữa các volume.
- Gói chỉ chứa tài liệu cấu hình theo allowlist. Tiếp tục giữ riêng
  credential, account/session, khóa/cert, firmware, profile phần cứng,
  COW registry, boot state, OTA/B8, SQLite history/outbox/journal và kho
  MX05. Logical reference có sẵn đi theo schema, phải resolve hợp lệ khi
  cần. SHA-256 dùng để so tính toàn vẹn từng tài liệu, còn quyền nhập và
  ghi đến từ phiên quản trị. Không lấy đường dẫn, ID đích hoặc quyền ghi
  từ gói import.

## Preview và commit

1. Đọc gói JSON có giới hạn, tái dùng validator site/network/storage.
   Kiểm schema gói/tài liệu, tên trùng, cấu hình sai topology, SHA không
   khớp và giới hạn parser. Preview trả phiên bản hiện tại, nhóm thay
   đổi, nhóm vắng/mặc định, cảnh báo apply/restart và lý do chặn. Dùng
   đồng thời snapshot immutable và token phiên bản đầy đủ. Preview không
   ghi generation, đổi active/confirmed hoặc khởi động apply.
2. Xác nhận restore ràng buộc phiên quản trị, digest payload, thời hạn và
   `expected` gồm store/binding/epoch/revision/generation. Kiểm lại quyền,
   danh tính, schema, reader floor và trạng thái trước khi ghi. Yêu cầu
   preview lại nếu phiên bản đã đổi. Từ chối nếu apply, reset hay OTA
   source-hold đang giữ owner. Dùng `save` audited và operation ID qua một
   giao dịch ConfigOwner. Owner sinh generation/revision mới. Chính sách
   association của `site_id` và các kiểm tương thích COW/schema giữ nguyên.
3. Dùng `query_operation` và reconcile hiện có khi mất phản hồi hoặc
   kết quả ghi bất định. Retry cùng operation và payload nhận lại kết
   quả. Cùng operation khác nội dung trả conflict. Phân biệt `saved`
   với `applied`/`confirmed`, chỉ xác nhận khi receipt của participant
   hiện hành đạt. Giữ generation confirmed cũ trước khi apply xác nhận.
   Nội dung trùng sau normalize trả `no_change`.

## Checkpoint Ubuntu VMware

| Mốc | Công việc và điều kiện hoàn thành |
| --- | --- |
| CP0 · Contract | Chốt schema gói, nguồn định danh đã provision, hạng mục export/restore, lỗi preview và quyền. Chọn fixture có hai revision, sai profile, hai board cùng profile và cùng board nhưng khác store. |
| CP1 · ConfigOwner | Kiểm export/preview/restore round trip, so byte normalized và token trước/sau. Từ chối sai board/store/epoch/schema, file sửa hoặc vượt giới hạn, thiếu reference, stale preview, quyền sai, network khác hoặc owner đang bận. Preview và các ca từ chối phải giữ active/confirmed và hash tài liệu. |
| CP2 · Gián đoạn | Dùng FileConfigStore thật trên ext4 VMware. Dừng Manager khi ghi document, sau publish generation và quanh lúc thay binding/sync hoặc chốt journal. Sau restart chỉ đọc được một generation trọn vẹn, cũ hoặc mới theo mốc ghi. Không chọn candidate mồ côi, không tăng revision hai lần. Kiểm query/retry sau mất phản hồi và ENOSPC. |
| CP3 · Nghiệm thu | Kiểm quyền và trạng thái qua fixture CLI/IPC và HTTPS LAB khi route OP03 được bật. Chạy hồi quy ConfigOwner, FileConfigStore, factory reset và COW/WAN tại các ranh giới bị chạm. Giữ ngân sách hiện hành, lưu hash, log và receipt, rồi dọn fixture. |

Phạm vi source dự kiến gồm adapter OP03, `apps/manager/config_owner.cpp`
và quyền/IPC liên quan, schema gói mới trong `schemas/`, fixture Manager
trong `tests/integration/` và fixture quyền/HTTPS của PL10. Dùng lại
`SiteConfigLoader`, `FileConfigStore::commit_audited` và fault hooks hiện
có. `FileConfigStore` và định dạng generation chỉ đổi nếu phát hiện thiếu
contract rồi được duyệt bổ sung. Phần triển khai sẽ cập nhật tài liệu kỹ
thuật, OpenAPI nếu thêm route và `SESSION.md`.

[Contract ConfigOwner](config-owner.md) ·
[Tiêu chí OP03](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#11-danh-sách-công-việc) ·
[Fixture gián đoạn FileConfigStore](../../tests/integration/file_config_store_test.py).
