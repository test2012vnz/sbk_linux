# Codec kế hoạch fork kho cấu hình

Triển khai model trong `storage/config_branch.hpp` và `config_branch.cpp`, theo
[contract COW](../architecture/config-branch-contract.md). Đây là metadata plan;
chưa có physical copy/reservation, branch registry hoặc activation/boot selection.

`sbk.config.branch-plan` v1 dùng JSON tối đa16KiB, depth8, tối đa8 binding.
Decoder chặn duplicate/unknown key, BOM/NUL, sai type/version/UTF-8 và revision
overflow. Revision là chuỗi decimal uint64 canonical, không nhận số JSON, dấu
hoặc leading zero. Encoder sort binding theo ID và xuất newline cuối. Golden
bytes ở `tests/fixtures/storage/config-branch-plan-v1.json`.

Plan pin operation/job/owner/migration/release, source branch/full version/
inventory/store-format và reset evidence; target branch/store/epoch phải mới.
Binding dùng grammar store hiện hành: tối đa64 ký tự a-z/0-9/_/-, ký tự đầu
a-z/0-9. Owner/migration token cho phép thêm dấu chấm. Target generation không
được trùng nhau hoặc trùng bất kỳ source active generation trong plan. Nếu hai
binding cùng trỏ source generation, revision/hardware/content phải giống nhau.
Source active version phải khớp đúng một row. Target version suy theo binding
ID, revision1 trong store/epoch mới; không sửa nghĩa ConfigVersion cũ.

Source format3 bắt buộc anchor reset protocol1, format1/2 không được mang anchor.
Codec chỉ kiểm shape và consistency; Manager còn phải kiểm reset thật đã hoàn
tất, source lease, đầy đủ binding thực, inventory/hash thực, converter đăng ký,
reservation và actual target bytes. Unknown migration token không cấp quyền
chạy converter. Plan không phải receipt hoặc quyền install; không có filesystem
path, document body, secret hay control ledger trong format.

Checkpoint CP0: incremental target `sbk-edge-config-branch-tests` trên Linux
Debug rồi `ctest -L config_branch`. Kiểm golden, binding identity/capacity,
namespace/revision fence, shared generation, reset anchor và malformed input.
Chưa nhận model pass là stale CAS ở physical owner, COW/rollback/reset branches
hoặc reader rollout đã hoạt động. Không đổi Manager/IPC/root reader/guest image.

## Kết quả CP0 ngày03/12/2026

Debug incremental đạt, **13/13 test**, CTest3,068s; lần build cuối7,931s.
Lần đầu compiler chặn hai range-loop copy JSON trong fixture theo `-Werror`;
đã chuyển sang const reference rồi chạy lại target/test đạt. Codec compile
đạt ngay lần đầu. Evidence và SHA source ở
`build/evidence/config-branch/cp0/` (compile failure) và `cp0-retry1/` (pass).
Không chạy full Debug/Release/ASan/ARM cho model chưa nối guest; R9 dùng nguồn
đóng băng riêng nên không nhận model này là code trong cohort đó.
