# Protocol adapters

Các thư mục `modbus`, `iec104`, `mqtt` bọc thư viện upstream và chuyển dữ liệu sang contract/domain của dự án. Lifecycle và ownership phiên thực tế do Runtime/Connector quyết định. Không lưu bản canonical state mutable thứ hai trong protocol adapter.
