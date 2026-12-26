# HTTPS, phiên và Web API

::: tip Sau khi đọc
Bạn sẽ phân biệt request tải giao diện với request API, rồi tìm được nơi kiểm phiên và quyền ở backend. Luồng dưới đây mô tả composition có Web API được cấu hình.
:::

```mermaid
sequenceDiagram
    participant B as Trình duyệt Vue
    participant H as https_main Drogon TLS
    participant S as SpaAssetServer
    participant R as WebApiRouter
    participant A as SessionAuthority
    participant O as Owner nghiệp vụ
    B->>H: Yêu cầu trang giao diện
    H->>S: Phục vụ asset từ web_dist_dir
    S-->>B: HTML và bundle
    B->>H: Yêu cầu API
    H->>R: Chuyển đến route được cấu hình
    R->>A: Kiểm phiên, context và quyền theo route
    A-->>R: Kết quả quyền
    R->>O: Gọi dịch vụ khi đủ điều kiện
    O-->>R: Trạng thái hoặc receipt
    R-->>B: Phản hồi API
```

Trong `apps/manager/web/https_main.cpp`, Drogon phục vụ TLS và chọn handler, gồm đường phiên `/api/v1/auth/session` và các đường trực tiếp khác. `SpaAssetServer` lấy nội dung SPA từ thư mục đã cấu hình. Helper `match_path` của router trong `apps/manager/web/api_router.cpp` nhận diện **14 mẫu đường dẫn**. Con số gồm chín đường cố định đầu tiên, collection OTA, một đường chi tiết phiên hỗ trợ và ba đường OTA theo ID. Các handler đăng ký trực tiếp trong `https_main.cpp` có phạm vi riêng.

Ví dụ, mở `/api/v1/commissioning/status` thì tra nhóm commissioning và phần kiểm phương thức/quyền của router. `SessionAuthority` nằm trong `apps/manager/web/session_authority.cpp`. Luồng quản lý tài khoản OP04, phiên hỗ trợ MX10 và các route OTA có điều kiện quyền riêng. Điều hướng phía Vue chỉ giúp trình bày chức năng theo phiên.

Tài liệu nền là `docs/development/web-api-router-v1.md` và `docs/development/mx10-support-session.md`. Để đánh giá một triển khai, kiểm tra cả điều kiện build, đường mạng bind và phiên bản firmware đang chạy.

## Đọc tiếp

Theo [luồng dò tìm thiết bị](./commissioning-scan.md) để thấy Web và bus owner phối hợp thế nào.
