# Protocol adapters

Các thư mục `modbus`, `iec104`, `mqtt` bọc thư viện upstream và chuyển dữ liệu sang contract/domain của dự án. Lifecycle và ownership phiên thực tế do Runtime/Connector quyết định. Không lưu bản canonical state mutable thứ hai trong protocol adapter.

`northbound` có projection EVN dùng chung từ snapshot canonical. `modbus` có encoder EVN legacy và EVN 2026, cùng đường đọc ADU độc lập socket. [Technical EVN northbound](../../docs/architecture/evn-northbound.md).
