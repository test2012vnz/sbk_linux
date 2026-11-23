# Image và deployment packaging

Recipe, template và policy đóng gói theo image/backend; tách khỏi business logic. Các vùng dự kiến gồm Buildroot, systemd/lifecycle, mạng, IPsec và OTA. Không lưu image/bundle lớn, signing private key hoặc credential thật trong Git.

[Kế hoạch build production](../docs/development/production-build-plan.md) mô tả app payload, toolchain/ABI, staging allowlist, dependency/SBOM, debug package riêng và quan hệ với image/OTA. Đây là thiết kế chưa triển khai recipe hoặc release workflow; packaging hiện chưa tạo image production.
