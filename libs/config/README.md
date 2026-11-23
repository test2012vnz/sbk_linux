# Config

Kiểu cấu hình, loader, JSON Schema validation và semantic validation dùng chung. Đợt G0.1 tập trung hardware config/inventory, giới hạn đầu vào và diagnostic. Manager vẫn là owner cấu hình persistent; thư viện không tự mở database hay thay cấu hình OS.

Đã có `HardwareConfigLoader::load_file` và `validate_text`, schema v1 nhúng từ nguồn lúc build, duplicate-key/depth/size guards và diagnostic bounded. Domain/public API không lộ kiểu nlohmann/json. Xem [format/giới hạn](../../docs/development/hardware-config-v1.md) và [nghiệm thu native](../../docs/releases/g0.1-native.md).
