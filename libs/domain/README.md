# Domain

Kiểu dữ liệu nghiệp vụ thuần C++: ID logic, canonical point, đơn vị/dấu, quality, snapshot, revision và command state. Không phụ thuộc Drogon, ZeroMQ, Protobuf, SQLite, JSON parser hoặc SDK board. Dữ liệu ở các boundary được chuyển sang domain types.

Phần đã triển khai G0.1: kiểu `HardwareInventory`, port/peripheral/resource declaration và `Diagnostic`. Public header tại `include/sbk_edge/domain/`. Point catalog và control types chưa được port trong đợt này.

Bước 3 G0.2 thêm `resource_resolution.hpp`; bước 4 thêm HardwareProfile/HardwareRegistry, status snapshot và version types. Target `sbk::edge::domain` hiện là STATIC cho implementation pure C++, không có JSON/OpenSSL/SDK dependency hoặc transport handle. `resolution_allowed()` và registry candidate pass chưa là runtime readiness; xem [backend mock](../../docs/development/mock-resource-backend.md) và [registry/status](../../docs/development/hardware-registry.md).
