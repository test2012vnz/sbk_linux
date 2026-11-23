# Workflow CI

`native.yml` chạy configure/build/CTest Debug/Release/ASan và job TSan Clang 19 riêng trên Ubuntu 24.04; checkout pin bằng SHA, contents read và không lưu credential. TSan chọn 159 concurrency tests ở snapshot T1–T8; ba native preset có 280 mục CTest. [Evidence local](../../docs/releases/g0.2-third-review-native.md) và [hosted CI bee60bf](../../docs/releases/g0.2-review3-github.md) được ghi riêng; run 45175546186 đã pass cả bốn job.

[Checkpoint kiểm thử](../../docs/development/testing-checkpoints.md) giảm test ở vòng local nhỏ. Workflow hiện vẫn chạy đầy đủ trên mỗi push/PR; tự động phân mức CI là kế hoạch riêng cần duyệt trước sửa workflow. Commit chỉ Markdown ghi kết quả có thể dùng `[skip ci]`; source/build/schema/test không dùng cách này để bỏ gate. Chưa có QEMU/target job.
