# Config

`sbk::edge::polling_config` bổ sung logical polling v1 và catalog pin profile theo ID/revision. Config canonical trước khi Manager lưu, physical binding riêng theo deployment. [Schema, giới hạn và ownership](../../docs/development/manager-runtime-polling.md).

Kiểu cấu hình, loader, JSON Schema validation và semantic validation dùng chung. Đợt G0.1 tập trung hardware config/inventory, giới hạn đầu vào và diagnostic. Manager vẫn là owner cấu hình persistent; thư viện không tự mở database hay thay cấu hình OS.

Đã có `HardwareConfigLoader::load_file` và `validate_text`, schema v1 nhúng từ nguồn lúc build, duplicate-key/depth/size guards và diagnostic bounded. Domain/public API không lộ kiểu nlohmann/json. Xem [format/giới hạn](../../docs/development/hardware-config-v1.md) và [nghiệm thu native](../../docs/releases/g0.1-native.md).

G0.2 thêm immutable HardwareProfile/hash trên cùng byte buffer; config dùng OpenSSL EVP và private-link platform file-input adapter. Review R1–R3 thay pathname check/open bằng descriptor-pinned regular-file input, reject trailing selector slash và giữ hash failure là lỗi nội bộ. Xem [registry/hash](../../docs/development/hardware-registry.md) và [file input/error contract](../../docs/development/file-input-and-review-fixes.md). Không đổi hardware schema v1 hoặc tạo persistent config owner mới.
