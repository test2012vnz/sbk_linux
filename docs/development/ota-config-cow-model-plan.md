# COW CP0 — codec kế hoạch fork trước physical import

Triển khai theo ủy quyền tự động và
[contract đã chọn](../architecture/config-branch-contract.md). Mục tiêu là một
representation/codec bounded cho plan mà Manager sẽ persist trước reserve/copy;
không tạo receipt giả hoặc cấp install từ dữ liệu caller gửi.

## Phạm vi

- `libs/storage/include/sbk_edge/storage/config_branch.hpp` và
  `libs/storage/src/config_branch.cpp`: DTO immutable-by-value, validate/encode/
  decode canonical plan format `sbk.config.branch-plan` v1; target version được
  suy từ common target store/epoch + binding ID + fresh generation, revision1.
- `libs/storage/CMakeLists.txt`, test target và
  `tests/unit/storage/config_branch_test.cpp`, golden fixture JSON. Không đổi
  FileConfigStore API, directory namespace, ConfigVersion layout, Manager/IPC,
  native OTA reader floor hoặc durable file adapter trong CP0.
- Technical component và SESSION cùng đợt. R9 dùng frozen tree391file và không
  thay source/runtime/image của nó bởi các sửa đổi này.

Plan chứa operation/job/owner/migration/release, source BranchId/expected full
ConfigVersion/inventory SHA/store-format/reset anchor, target BranchId/store/
epoch mới và tối đa8binding forks. Source active binding phải có trong tập;
binding ID là identity, encoder canonical sort theo ID. Mỗi row pin parent
revision/generation/hardware/content và target generation mới. Không có count
trùng, filesystem path, document body, credential hoặc script từ bundle.

Source store-format3 bắt buộc reset anchor protocol1 (completed record hash/ID),
format1/2 không có anchor. Đây chỉ là shape/binding; physical owner sau này
phải kiểm reset thật đã complete và source lease còn giữ. New target store và
epoch phải khác source; target generation không trùng các parent active ref.
Không carry operation/control ledger sang destination.

Byte cap16KiB,8binding, depth JSON tối đa8; closed keys, duplicate/type/version/
overflow/zero-ID/unsafe token bị reject trước sử dụng. Revision JSON là chuỗi
decimal canonical uint64 như store hiện có. Unknown migration ID có thể đúng
shape nhưng vẫn phải lookup converter đã đăng ký tại owner; codec không cấp
business admission hoặc đọc được file nào trên disk.

## Checkpoint

Gom header/codec/golden/tests/technical rồi incremental một target Debug. Kiểm
round-trip/golden/canonical order, boundary/cross-field/reset/source-active,
deep/large/duplicate/bool/overflow và caller có old target namespace. Chỉ nâng
ASan khi có memory/UB concern thực tế; không full matrix hay ARM rebuild cho
model chưa nối guest. Sau CP0 mới physical source lease/reservation/stream/import
và Manager/update integration, stale-CAS test thật tại boundary owner/store.
Không nhận model pass là COW migration/rollback/reset branches đã hoạt động.

Kết quả03/12: Debug incremental và **13/13** trực tiếp đạt. Binding grammar khớp
store hiện hữu; shared source generation kiểm consistency revision/hardware/
content. Chi tiết compile correction/evidence tại [technical](config-branch-codec.md).
Phạm vi CP0 hoàn tất; physical import/owner/selection/reset/reader rollout còn mở.
