# Board profiles

Mỗi `<profile-id>/` dự kiến chứa hardware config và update-platform config tương ứng với một inventory/layout được xác minh. Không lưu board identity, credential hoặc private key. Folder/profile name không thay thế kiểm tra compatible/ABI/layout khi OTA.

Mẫu lab thay đổi số cổng ở `configs/lab/`. Một lần khởi động chọn một hardware config active; không merge ngầm các bản profile.
