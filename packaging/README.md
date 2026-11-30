# Image và deployment packaging

Recipe, template và policy đóng gói theo image/backend; tách khỏi business logic. Các vùng dự kiến gồm Buildroot, systemd/lifecycle, mạng, IPsec và OTA. Không lưu image/bundle lớn, signing private key hoặc credential thật trong Git.

[Kế hoạch build production](../docs/development/production-build-plan.md) mô tả app payload, toolchain/ABI, staging allowlist, dependency/SBOM, debug package riêng và quan hệ với image/OTA. Đây là thiết kế chưa triển khai recipe hoặc release workflow; packaging hiện chưa tạo image production.

## Connector ARM64 cho QEMU

Component CMake `Connector` cài executable và cấu hình mẫu. Runner QEMU lấy executable từ component đã cài, tạo tarball và SHA-256, rồi kiểm ELF/ABI của binary cùng sysroot. Khóa CURVE, dữ liệu SQLite và config thiết bị được provision riêng. [Lệnh build và nghiệm thu](../tools/qemu/README.md#connector-iec104-trên-qemu-arm64).

## Foreground service phát triển

Deployment đã có optional `requires`, `network_ready` và maintenance marker bền vững để gate startup LAN/reset. Manager và supervisor phải trỏ cùng `maintenance_file` private trên data volume. [Startup/reset và giới hạn](../docs/development/startup-polling-reset.md).

Component `RuntimeService` cài Runtime foreground, supervisor và config mẫu. `GatewayDevelopment` cài Manager lab có polling owner. Runner `--manager-runtime-polling` tạo `gateway-development-arm64.tar.gz` và checksum rồi stage binary từ gói. Cấu hình/keys/store provision riêng, PTY binding cấp lại mỗi boot. Production guard vẫn giữ. [Contract, build và giới hạn](../docs/development/manager-runtime-polling.md).
