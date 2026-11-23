# Security

Contract và adapter xác thực/phân quyền, redaction và credential handling dùng chung khi cần. Dùng OpenSSL/libsodium theo kế hoạch; không tự viết thuật toán mật mã. Policy quyền vẫn được kiểm tại service boundary, không chỉ ở Web UI.
