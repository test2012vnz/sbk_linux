# MX10 · Phiên support chỉ đọc API có TTL qua VPN (GAP09)

Tài liệu kỹ thuật cho phần back-end của hạng mục **`MX10`** (`5 SP`, GAP09) trong `apps/manager/web/session_authority.{hpp,cpp}` (`sbk::edge::web_auth`), đã xác minh 4 biến thể trên Ubuntu VMware.

## 1. Mục tiêu và bất biến bảo mật

- **Tách quyền tạo phiên:** chỉ tài khoản `admin` đã xác thực trên **`AccessZone::local_lan`** mới được phát hành hoặc thu hồi phiên support. Tài khoản `viewer`/`operator` hoặc request đến từ `vpn`/`wan_public` đều bị chặn (`403`).
- **Chỉ đọc tuyệt đối:** phiên support chỉ được cấp tập con của `{SessionAccess::read, SessionAccess::alarm_read}`. Mọi quyền ghi (`ota_upload`, `alarm_ack`, `wan_write`, `config_backup`) bị từ chối ở cả lúc tạo phiên lẫn lúc kiểm quyền (`write_forbidden`).
- **Ràng buộc zone VPN:** token support chỉ có hiệu lực trên **`AccessZone::vpn`**; sử dụng từ `wan_public` hoặc `local_lan` bị chặn fail-closed (`non_vpn_zone`) và ghi audit.
- **TTL cứng không gia hạn:** `requested_ttl` phải nằm trong `[min_ttl, max_ttl]` (mặc định `60 s .. 14400 s`). Phiên đang mở và đang gửi request vẫn chấm dứt ngay lập tức khi `now >= expires_at` (`unauthenticated`) kèm bản ghi audit `expired`.
- **Thu hồi tức thời & bảo toàn local access:** hỗ trợ `revoke_support_session(session_id)` và `revoke_all_support_sessions()` cắt quyền ngay lập tức (`unauthenticated`). Bảng phiên support tách hoàn toàn khỏi bảng phiên cục bộ, đảm bảo quyền quản trị `local_lan` luôn hoạt động độc lập.
- **Audit bounded & redaction:** lưu SHA-256 digest của bearer token 256-bit (không lưu token gốc); danh sách phiên và ring buffer audit (`max_audit_entries`, mặc định 128) dùng `session_id` công khai (`sup-<hex>`) và không bao giờ xuất token/mật khẩu ra JSON hay log.

## 2. Thành phần và mã nguồn

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| Authority & JSON formatter | `apps/manager/web/include/sbk_edge/manager/web/session_authority.hpp`, `apps/manager/web/session_authority.cpp` | Target `sbk::edge::web_auth`: giữ nguyên API cũ `login`/`grant`/`authorize`/`logout`, bổ sung `AccessZone`, `SupportSessionPolicy`, `create_support_session`, `grant_in_zone`, `revoke_support_session`, `revoke_all_support_sessions`, `list_support_sessions`, `support_audit_log` và `format_support_sessions_json`. |
| Bộ kiểm thử | `tests/unit/manager/mx10_support_session_test.cpp` | Target CTest `sbk-edge-mx10-support-session-tests` (label `mx10;concurrency`). |

## 3. Cách build và kiểm thử

```bash
cmake --build build/linux-debug --target sbk-edge-mx10-support-session-tests
ctest --test-dir build/linux-debug --output-on-failure -L mx10
```

Kết quả đã xác minh trên Ubuntu VMware (25/12/2026): **Debug** (`4/4`, `1,28 s`), **ASan/UBSan** (`4/4`, `7,78 s`), **TSan** (`4/4`, `4,47 s`, 0 race), **Release** (`4/4`, `1,28 s`). Chi tiết checksum và bằng chứng xem tại [bằng chứng kiểm thử MX10](../../build/evidence/mx10-support-session-vmware/report.md).

## 4. Phần còn lại để đóng toàn Story full-stack `MX10`

- Nối HTTP endpoints và màn hình Web (FE) trong `apps/manager/web/https_main.cpp` để admin tại chỗ tạo/xem/revoke phiên support và xác định `AccessZone` theo interface nhận kết nối (LAN vs VPN).
- Kiểm thử đầu cuối qua tunnel IPsec VPN thật trên target Horus.
