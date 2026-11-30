# Workflow CI

`native.yml` chạy configure/build/CTest Debug/Release/ASan và job TSan Clang 19 riêng trên Ubuntu 24.04; checkout pin bằng SHA, contents read và không lưu credential. TSan chọn 159 concurrency tests ở snapshot T1–T8; ba native preset có 280 mục CTest. [Evidence local](../../docs/releases/g0.2-third-review-native.md) và [hosted CI bee60bf](../../docs/releases/g0.2-review3-github.md) được ghi riêng; run 45175546186 đã pass cả bốn job.

[Checkpoint kiểm thử](../../docs/development/testing-checkpoints.md) giảm test ở vòng local nhỏ. Workflow hiện vẫn chạy đầy đủ trên mỗi push/PR; tự động phân mức CI là kế hoạch riêng cần duyệt trước sửa workflow. Commit chỉ Markdown ghi kết quả có thể dùng `[skip ci]`; source/build/schema/test không dùng cách này để bỏ gate. Chưa có QEMU/target job.

Job `gateway-startup-reset` bật RTU/TCP/IEC104/archive và build các executable của composition, chạy label `manager_polling` gồm owner, supervisor và Manager/Runtime/Connector process. `tools/ci/prepare-gateway-dependencies.sh` build libmodbus 3.1.10 từ source có SHA-256 trong dependency lock, install vào work directory mới qua DESTDIR; không cài thư viện vào host. Cần Linux x86_64, Python 3.12+, autoconf/automake/libtool/make và C compiler. Gate này là native integration; QEMU 256 MiB/hai Ethernet được kiểm riêng. [Checkpoint Git/CI](../../docs/development/startup-polling-reset-git-ci-2026-11-30.md).

TSan giữ preset concurrency và chạy thêm label `manager_polling` với `halt_on_error=1`, bao gồm reset worker và supervisor ở cấu hình mặc định. Job gateway riêng mới bật đầy đủ các transport của process integration.
