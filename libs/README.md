# Thư viện dùng chung

Các module dự kiến: `domain`, `config`, `profiles`, `control`, `transport`, `protocols`, `ipc`, `storage`, `observability` và `security`. Mỗi module có target CMake riêng khi được triển khai; khai báo dependency tường minh.

Module C++ có public header tại `include/sbk_edge/<module>/` và implementation tại `src/`; chỉ tạo các thư mục này khi có nội dung đã được duyệt. Public header giữ dependency tối thiểu. Không tạo module `common` chứa chức năng không rõ owner.
