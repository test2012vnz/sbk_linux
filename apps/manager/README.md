# sbk-edge-manager

Sở hữu cấu hình persistent, tài khoản, REST/HTTPS, lịch sử và diagnostic. Drogon nằm ở boundary HTTP của dịch vụ này. API gửi command qua IPC tới Runtime; không mở bus hay ghi thiết bị trong HTTP handler.
