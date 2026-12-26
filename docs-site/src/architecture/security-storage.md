# Mạng, phân quyền và lưu trữ

::: tip Sau khi đọc
Bạn sẽ biết kiểm vùng kết nối, quyền của phiên Web và thời điểm một thay đổi được coi đã ghi bền. Các cổng/giao thức có policy riêng dựa trên deployment.
:::

| Ranh giới | Hành vi cần kiểm |
| --- | --- |
| WAN/LAN | Bind dịch vụ vào zone được phép. Luồng bắt buộc IPsec bị chặn khi tunnel mất. TLS xác minh chứng chỉ theo policy. |
| Web RBAC | Backend `SessionAuthority` kiểm quyền viewer/operator/admin theo route và context. Quyền Modbus/IEC104 theo policy của kết nối/profile/zone. |
| Hỗ trợ MX10 | Phiên hỗ trợ chỉ đọc, có giới hạn và kiểm quyền ở backend. Đọc chi tiết tại `docs/development/mx10-support-session.md`. |
| Secret | Dùng nguồn credential đã cấp và lưu giữ ngoài log, export, nội dung GET hay gói chẩn đoán. |

Trong `platform/include/sbk_edge/platform/durable_files.hpp`, `DurableFiles::write_new` tạo file mới, ghi đầy đủ, sync file và kiểm close. `replace_file` đổi tên nguyên tử, rồi caller dùng `sync_directory` để chốt metadata thư mục. Ví dụ `OtaJobService` dùng chuỗi này khi lưu trạng thái job trước khi trả kết quả thành công.

```mermaid
flowchart LR
    R["Thay đổi đã validate"] --> W["write_new và sync file"]
    W --> N["replace_file"]
    N --> S["sync_directory"]
    S --> A["Cập nhật view và trả kết quả"]
    W --> E["Owner xử lý lỗi lưu"]
    N --> E
    S --> E
```

Đọc trạng thái lưu riêng với trạng thái Runtime đã áp dụng. Sau lỗi ghi hoặc mất nguồn, tra contract phục hồi của owner để biết thao tác nào đã commit. Độ bền vật lý cần bằng chứng power-cut trên storage đích.

## Đọc tiếp

Mở [cây thư mục](../code-map/repo-layout.md) để tìm code triển khai từng ranh giới.
