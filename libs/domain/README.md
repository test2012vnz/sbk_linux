# Domain

Kiểu dữ liệu nghiệp vụ thuần C++: ID logic, canonical point, đơn vị/dấu, quality, snapshot, revision và command state. Không phụ thuộc Drogon, ZeroMQ, Protobuf, SQLite, JSON parser hoặc SDK board. Dữ liệu ở các boundary được chuyển sang domain types.

Phần đã triển khai G0.1: kiểu `HardwareInventory`, port/peripheral/resource declaration và `Diagnostic`. Target `sbk_edge_domain` là INTERFACE, public header tại `include/sbk_edge/domain/`. Point catalog và control types chưa được port trong đợt này.
