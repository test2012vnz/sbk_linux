# Workflow CI

`native.yml` chạy configure/build/CTest Debug/Release/ASan và job TSan Clang 19 riêng trên Ubuntu 24.04; checkout pin bằng SHA, contents read và không lưu credential. TSan chọn 159 concurrency tests ở snapshot T1–T8; ba native preset có 280 mục CTest. [Evidence local](../../docs/releases/g0.2-third-review-native.md) và [hosted CI bee60bf](../../docs/releases/g0.2-review3-github.md) được ghi riêng; run 45175546186 đã pass cả bốn job.

[Checkpoint kiểm thử](../../docs/development/testing-checkpoints.md) giảm test ở vòng local nhỏ. Workflow hiện vẫn chạy đầy đủ trên mỗi push/PR; tự động phân mức CI là kế hoạch riêng cần duyệt trước sửa workflow. Commit chỉ Markdown ghi kết quả có thể dùng `[skip ci]`; source/build/schema/test không dùng cách này để bỏ gate. Chưa có QEMU/target job.

Job `gateway-startup-reset` bật RTU/TCP/IEC104/archive và build các executable của composition, chạy label `manager_polling` gồm owner, supervisor và Manager/Runtime/Connector process. `tools/ci/prepare-gateway-dependencies.sh` build libmodbus 3.1.10 từ source có SHA-256 trong dependency lock, install vào work directory mới qua DESTDIR; không cài thư viện vào host. Cần Linux x86_64, Python 3.12+, autoconf/automake/libtool/make và C compiler. Gate này là native integration; QEMU 256 MiB/hai Ethernet được kiểm riêng. [Checkpoint Git/CI](../../docs/development/startup-polling-reset-git-ci-2026-11-30.md).

TSan giữ preset concurrency và chạy thêm label `manager_polling` với `halt_on_error=1`, bao gồm reset worker và supervisor ở cấu hình mặc định. Job gateway riêng mới bật đầy đủ các transport của process integration.

Gateway job còn chạy label `service_permissions` bằng root trong runner cách ly, để kiểm UID/GID kernel và provisioning vào thư mục tạm. Preset native không có root sẽ skip 77 các ca này; không giả định mock là kiểm quyền thật. Capability mạng và init-namespace FD của net-agent được kiểm riêng trên QEMU, chưa có QEMU hosted job.

Gateway job chạy thêm gateway-time-service-process bằng root với key time_reader riêng, virtual time faults, history pause và health binding. Core time/parser/role tests nằm trong native builds thường. Native local/sanitizer/QEMU evidence ở [time service](../../docs/development/time-service.md); workflow mới chưa là hosted CI pass cho đến khi có commit/run tương ứng.

Gateway job build thêm sbk-edge-update-lab và chạy gateway-update-process bằng root: updater UID21005/cap rỗng, actual health, lost ACK/restart và file receipt độc lập. [Model/giới hạn](../../docs/development/ota-file-backend.md). Native preset thường còn chạy Backend/parser/synthetic process; file model không là RAUC/boot A/B. Định nghĩa mới chưa có hosted result khi source local chưa push.
