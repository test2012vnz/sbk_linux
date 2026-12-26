# Cây thư mục dự án

::: tip Sau khi đọc
Bạn sẽ tìm được entrypoint và tài liệu đi kèm theo loại thay đổi. Hãy bắt đầu từ cây này trước khi mở kết quả tìm kiếm toàn repo.
:::

| Đường dẫn | Nội dung |
| --- | --- |
| `apps/` | Composition thực thi và các owner theo tiến trình. |
| `libs/` | Domain, control, protocol, config, storage và các thư viện dùng chung trong dự án. |
| `platform/` | Hợp đồng với hệ điều hành và adapter Linux/mock. |
| `board_profiles/`, `configs/`, `schemas/` | Dữ liệu board, cấu hình mẫu và schema. |
| `web_ui/` | Ứng dụng vận hành Vue, tài nguyên và test frontend. |
| `tests/` | Unit, fixture tích hợp và kiểm root CMake. |
| `packaging/` | File mẫu và staging theo profile được duyệt. |
| `docs/` | Đặc tả, hướng dẫn và báo cáo có provenance. |
| `docs-site/` | Hướng dẫn đọc theo thứ tự dành cho người mới, build bằng Node riêng. |

Backend dùng C++20, CMake và namespace `sbk::edge`. Header công khai của module nằm dưới `include/sbk_edge/<module>/`. Ví dụ định nghĩa snapshot nằm ở `libs/domain/include/sbk_edge/domain/device_snapshot.hpp` và được include bằng `<sbk_edge/domain/device_snapshot.hpp>`.

Đọc target trong `CMakeLists.txt` của component rồi kiểm điều kiện ở root `CMakeLists.txt` và `CMakePresets.json`. Đối chiếu thêm `SESSION.md` và tài liệu component để biết checkpoint nào đã chạy trên môi trường nào.

## Đọc tiếp

Xem [các tiến trình](./apps.md) để nối tên target với file chạy đầu tiên.
