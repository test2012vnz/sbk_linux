# OP04 · Account/session/role, ma trận quyền ghi, đổi credential và xác minh TLS keypair (back-end)

Tài liệu kỹ thuật cho phần **back-end** của `OP04` (`8 SP`) trong `apps/manager/web/` (target `sbk::edge::web_auth`, độc lập với Drogon). Đã xác minh 4 biến thể trên Ubuntu VMware. Phần Web UI, route Drogon mới trong `https_main.cpp` và kiểm thử trên Horus thật thuộc mốc riêng, nên roadmap **chưa gạch ngang `OP04`**.

## 1. Thành phần

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| `SessionAuthority` | `apps/manager/web/include/sbk_edge/manager/web/session_authority.hpp`, `apps/manager/web/session_authority.cpp` | Account, session, ma trận quyền, đổi credential, audit tài khoản; giữ API cũ (`login`, `authorize`, `grant`, `logout`, `grant_in_zone` và MX10). |
| `validate_tls_keypair_pem` | `apps/manager/web/include/sbk_edge/manager/web/tls_credential_check.hpp`, `apps/manager/web/tls_credential_check.cpp` | Kiểm cặp chứng chỉ/private key PEM trước khi xoay credential HTTPS. |
| Bộ nghiệm thu | `tests/unit/manager/op04_auth_matrix_test.cpp` | Target `sbk-edge-op04-auth-tests`, nhãn `op04`, `web_auth`, `concurrency`. |

`tls_credential_check.cpp` được thêm vào cả hai khai báo target `sbk_edge_web_auth` (`apps/manager/CMakeLists.txt` là bản được dùng ở build thường, `apps/manager/web/CMakeLists.txt` là bản dự phòng khi target chưa tồn tại).

## 2. Ma trận quyền `4 role × 10 SessionAccess`

`SessionAccess` giữ nguyên 6 giá trị cũ và thêm `config_write`, `control_write`, `account_admin`, `password_change`. `to_string` phủ đủ 10 giá trị. `is_write_access` đúng cho 8 quyền ghi; `is_readonly_support_access` vẫn chỉ đúng cho `read` và `alarm_read`.

`role_allows_access(role, access)` fail-closed (role rỗng/lạ hoặc sai chữ hoa → `false`):

| Quyền | `restricted` | `viewer` | `operator` | `admin` |
| --- | :-: | :-: | :-: | :-: |
| `read` | ✗ | ✓ | ✓ | ✓ |
| `alarm_read` | ✗ | ✓ | ✓ | ✓ |
| `password_change` | ✗ | ✓ | ✓ | ✓ |
| `alarm_ack` | ✗ | ✗ | ✓ | ✓ |
| `control_write` | ✗ | ✗ | ✓ | ✓ |
| `config_write` | ✗ | ✗ | ✗ | ✓ |
| `wan_write` | ✗ | ✗ | ✗ | ✓ |
| `ota_upload` | ✗ | ✗ | ✗ | ✓ |
| `config_backup` | ✗ | ✗ | ✗ | ✓ (cần `backup_session`) |
| `account_admin` | ✗ | ✗ | ✗ | ✓ |

Ràng buộc kèm theo:

- Phiên lưu `role` thay cho ba cờ boolean cũ; `grant`/`authorize`/`grant_in_zone` đều kiểm qua `role_allows_access`. Hành vi của 6 quyền cũ không đổi (đã chạy lại `tests/pl10/session_authority_test.cpp` và bộ MX10).
- Quyền của phiên cục bộ chỉ dùng được trên `AccessZone::local_lan`; từ `vpn`/`wan_public` trả `forbidden`.
- Phiên support MX10 (VPN) vẫn chỉ `read` và `alarm_read`. Không thể cấp scope ghi: cả 8 quyền ghi bị `create_support_session` từ chối với `write_scope_forbidden`.
- Với quyền ghi, `Grant::account` trả tên user để caller ghi audit nhất quán.

## 3. Đổi credential và vòng đời tài khoản

Mọi thao tác chạy PBKDF2-HMAC-SHA256 600.000 vòng **ngoài `mutex`** (AGENTS.md §4). Mỗi tài khoản có `credential_version` tăng khi đổi mật khẩu, role hoặc khóa/mở khóa. Trình tự chung: chụp snapshot dưới lock → băm ngoài lock → khóa lại, kiểm `credential_version`, role và phiên vẫn còn → commit hoặc trả `409 concurrent_update`.

| API | Điều kiện | Mã trả về |
| --- | --- | --- |
| `login` | đọc snapshot account dưới lock; sau PBKDF2 kiểm lại account còn tồn tại, không bị khóa, cùng `credential_version` và role | `200`; `401` nếu đổi giữa chừng; `504` quá deadline; `429` đủ 16 phiên |
| `change_password(token, zone, current, new, now, deadline)` | phiên cục bộ trên `local_lan`; role có `password_change` | `200` + `rotated_token`; `401` token sai/hết hạn hoặc sai mật khẩu hiện tại (`credential_rejected`); `403` zone khác, phiên support hoặc `restricted`; `400` mật khẩu mới sai chuẩn hoặc trùng cũ; `504` quá deadline; `409` đổi đồng thời |
| `admin_reset_password(admin_token, zone, target, new, now, deadline)` | admin cục bộ trên `local_lan` | `200`; `403`; `404` target lạ; `400`; `504`; `409` |
| `admin_set_account_disabled(admin_token, zone, target, disabled, now)` | admin cục bộ | `200` (idempotent, `unchanged` nếu không đổi); `403`; `404`; `409 last_active_admin_protected` |
| `admin_set_account_role(admin_token, zone, target, new_role, now)` | admin cục bộ; role thuộc `viewer/operator/admin/restricted` | `200`; `400 invalid_role`; `403`; `404`; `409 last_active_admin_protected` |

Chi tiết:

- Mật khẩu mới: 12..128 byte, không ký tự điều khiển (`< 0x20` hoặc `0x7f`), khác mật khẩu hiện tại.
- Salt 16 byte ngẫu nhiên mới, kiểm không trùng salt của tài khoản nào (kiểm lại lúc commit).
- Đổi mật khẩu thành công **thu hồi mọi phiên cũ** của user và cấp `rotated_token` mới (admin có `backup_session` mới). Reset mật khẩu, khóa tài khoản và đổi role cũng thu hồi toàn bộ phiên của target, nên role mới chỉ có hiệu lực qua đăng nhập lại.
- **Chống mất admin cuối:** khóa hoặc hạ role một admin đang active mà là admin active duy nhất bị từ chối `409 last_active_admin_protected`.
- Buffer băm tạm được `OPENSSL_cleanse`. Mật khẩu do caller giữ nên thư viện không giữ bản sao nào (`string_view`).

### Export và redaction

- `export_accounts_v1_json()`: JSON đúng `schemas/web-users-v1.schema.json` (`schema_version`, `users[{id, role, disabled, salt_hex, password_hash_hex}]`) cho Manager lưu atomic. Chứa salt/hash nên **không bao giờ được dùng làm API response**; không có mật khẩu hay token. Nạp lại vào `SessionAuthority` mới dùng được ngay.
- `list_accounts(now)` và `format_accounts_json(accounts, audit)`: chỉ `{id, role, disabled, has_active_session}` và các sự kiện audit; không có salt, hash, mật khẩu, token hay `credential_version`.
- `account_audit_log()`: ring buffer (mặc định 128, `configure_account_policy` đặt 0..1024) với `sequence`, `kind`, `actor`, `target_user`, `zone`, `at`, `detail`. Các `kind`: `password_changed`, `credential_rejected`, `password_reset`, `account_disabled`, `account_enabled`, `role_changed` và `operation_denied` (403/409 nhận diện được danh tính). Request không xác thực không ghi audit để tránh bị làm tràn log.

## 4. `validate_tls_keypair_pem`

`TlsCredentialReport validate_tls_keypair_pem(cert_pem, key_pem, now_utc)` chỉ dùng OpenSSL (BIO bộ nhớ, `unique_ptr` cho `BIO`/`X509`/`EVP_PKEY`). Thứ tự kiểm tra và mã `reason`:

1. `pem_too_large`: một trong hai PEM rỗng hoặc quá 64 KiB.
2. `cert_parse_failed`: PEM chứng chỉ lỗi, hoặc thời gian hiệu lực của cert không đọc được (fail-closed).
3. `key_parse_failed`: PEM khóa lỗi. Khóa mã hóa passphrase được coi là không đọc được (callback trả 0, không bao giờ hỏi trên terminal).
4. `keypair_mismatch`: `X509_check_private_key` thất bại.
5. `weak_key`: RSA/RSA-PSS < 2048 bit, EC < 256 bit; Ed25519/Ed448 được chấp nhận; DSA/DH hoặc loại lạ bị từ chối.
6. `cert_not_yet_valid` / `cert_expired`: đối chiếu `notBefore`/`notAfter` với `now_utc` bằng `X509_cmp_time`.

Thành công trả `reason = "ok"`, `subject` (RFC 2253, ký tự điều khiển thay bằng `?`, tối đa 512 ký tự), `sha256_fingerprint_hex` (SHA-256 của DER, 64 hex thường), `not_before_epoch`, `not_after_epoch` (UTC) và `key_bits`. Báo cáo không chứa nội dung private key.

## 5. Sửa lỗi tiềm ẩn phát hiện khi viết test đồng thời

`expired()` coi `now < session.last` là phiên hết hạn, và nhánh rate-limit trả `unauthenticated` khi `now < session.rate`. Mỗi request tự đọc `Clock::now()` **trước** khi vào lock, nên hai request đồng thời của cùng một phiên có thể thấy `now` cũ hơn `last` do request kia vừa ghi. Hậu quả: phiên bị **xóa** (người dùng bị đăng xuất oan) hoặc bị `401`. Ca `Op04Concurrency` tái hiện được (lần chạy đầu thất bại, hơn 21.000 phản hồi sai). Đã sửa:

- `expired()` chỉ còn coi `now < issued` là bất thường; lệch so với `last` không còn hủy phiên.
- Rate-limit dùng `at = max(now, rate)`, và `last = max(last, now)`: request cũ hơn được xem là cùng thời điểm.

Đồng hồ `steady_clock` không chạy lùi nên không mất bảo vệ nào. Nhánh phiên support (MX10) giữ nguyên.

## 6. Build và kiểm thử

```bash
cmake --build build/linux-debug --target sbk-edge-op04-auth-tests sbk-edge-mx10-support-session-tests
ctest --test-dir build/linux-debug --output-on-failure -L op04
ctest --test-dir build/linux-debug --output-on-failure -L web_auth
ctest --test-dir build/linux-debug --output-on-failure -L mx10
```

`gtest_discover_tests(... LABELS "a;b")` làm phẳng danh sách và chỉ giữ nhãn đầu, nên `tests/CMakeLists.txt` gắn đủ ba nhãn `op04;web_auth;concurrency` cho từng ca bằng một file include riêng (cùng cách với `sbk-edge-commissioning-tests`).

| Ca kiểm thử | Phủ |
| --- | --- |
| `Op04Matrix.WritePermissionMatrixAllRoles` | `4 role × 10 quyền` bằng bảng độc lập, qua phiên thật; từ chối ngoài `local_lan`; role lạ; phiên support VPN chặn 8 quyền ghi và không cấp được scope ghi. |
| `Op04Session.SessionExpiryIdleAbsoluteAndMonotonic` | idle, TTL tuyệt đối, đồng hồ lùi, rate-limit, logout, xoay phiên khi đăng nhập lại. |
| `Op04Password.SelfPasswordChangeRotationAndPersistence` | đổi mật khẩu, thu hồi token cũ, `rotated_token`, export hợp lệ schema và nạp lại; mọi mã từ chối (400/401/403/504). |
| `Op04Password.AdminRotationKeepsBackupSessionAndRoles` | admin đổi mật khẩu vẫn giữ `backup_session` và quyền `account_admin`. |
| `Op04Admin.AdminResetDisableRoleAndLastAdminGuard` | reset/khóa/đổi role thu hồi phiên target; chặn admin cuối; `403` cho operator/viewer/support/zone sai. |
| `Op04Audit.SecretRedactionAndBoundedAudit` | JSON công khai và audit không rò mật khẩu/salt/hash/token; ring buffer đúng trần (4, 128, 0). |
| `Op04Tls.TlsKeypairValidation` | cặp ECDSA P-256 sinh trong test (không có key tĩnh trong repo) đúng fingerprint; RSA 2048 hợp lệ; lệch cặp, hết hạn, chưa hiệu lực, RSA 1024, PEM rác, quá lớn, khóa mã hóa. |
| `Op04Concurrency.ConcurrentLoginAuthorizePasswordChangeTSan` | `login` + `authorize`/`grant` + `change_password` + `admin_reset_password` + `list_accounts`/export đồng thời; 0 race dưới TSan, không deadlock. |

Kết quả 4 biến thể và đối chiếu SHA-256 xem [bằng chứng kiểm thử](../../build/evidence/op04-web-auth-vmware/report.md).

## 7. Phần ngoài phạm vi

- Web UI (FE), route Drogon mới (đổi mật khẩu, quản trị tài khoản, nạp cặp TLS) trong `https_main.cpp`, và việc Manager lưu atomic kết quả `export_accounts_v1_json()` xuống file.
- Quyền `config_write`/`control_write` mới có ma trận và test, chưa có route nào dùng chúng.
- `https_main.cpp` và `config_backup_web.cpp` chỉ build được khi bật `SBK_EDGE_ENABLE_MANAGER_WEB` (cần Drogon), nên chưa được biên dịch lại trong đợt này; chúng chỉ dùng các API cũ không đổi chữ ký.
- Kiểm thử trên board Horus thật.
