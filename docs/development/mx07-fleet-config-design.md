# MX07 · Thiết kế Fleet Desired/Reported, Template và Config Job (GAP08 / MKT-T07)

Ngày chốt spike: 25/12/2026. Tài liệu này chốt hợp đồng Gateway ↔ Backend
cho quản lý cấu hình đội gateway (`reported`/`desired`), ghép template và
per-site override, phát hiện drift, kiểm CAS chống ghi đè sửa đổi local, loại
trừ danh tính/bí mật (`identity & secret exclusion`), state machine config job
tách khỏi OTA hệ thống và ước lượng triển khai GAP08 P1, kèm PoC thuần C++20
trong `libs/config/` (`sbk::edge::fleet_config`).

## 1 Ranh giới kiến trúc và quyền sở hữu

- **Manager / `ConfigOwner` vẫn là writer duy nhất** của cấu hình persistent
  trên gateway. `FleetJobCoordinator` không tự ghi tệp cấu hình; nó thực hiện
  preflight, kiểm CAS/drift/idempotency và ủy quyền thao tác ghi nguyên tử qua
  `ApplyCallback` (`ConfigOwner` transaction).
- **Tách biệt với OTA hệ thống (`update-agent`):** config job chỉ cập nhật cấu
  hình nghiệp vụ theo allowlist, không đổi rootfs/slot/bootloader hoặc
  `hardware.json`.
- **Tách biệt với cấu hình mạng nhạy cảm:** mặc định `network` nằm ngoài
  allowlist của template fleet chung; đổi mạng từ xa đi qua luồng áp dụng có
  xác nhận thời hạn (`confirm`/`rollback`) riêng.

## 2 Hợp đồng `Reported` ↔ `Desired` và loại trừ danh tính/bí mật

Public header: [fleet_config.hpp](../../libs/config/include/sbk_edge/config/fleet_config.hpp).

1. **Trạng thái `FleetReportedState` (Gateway → Backend):**
   - Gồm `software_version`, `bsp_version`, `board_model`,
     `hardware_profile_id`, `hardware_profile_sha256`, `config_schema_version`,
     `config_revision`, `config_sha256` (SHA-256 trên canonical JSON sắp xếp
     khóa) và danh sách `FleetCertificateMetadata` (chỉ gồm tên, fingerprint
     SHA-256, hạn `not_after_utc_ms`, trạng thái hợp lệ — không chứa private key).
2. **Template + Per-site Override (`compose_desired_config`):**
   - Kiểm preflight tương thích: `board_model` thuộc `allowed_board_models`,
     `required_schema_version == config_schema_version`, và (nếu chỉ định)
     `hardware_profile_id` thuộc `allowed_hardware_profiles`.
   - Giới hạn cứng tài liệu: tối đa `64 KiB`, độ sâu JSON tối đa `12`, từ chối
     khóa trùng lặp trong cùng object.
   - **Allowlist section cấp 1:** chỉ cho phép `site`, `storage`, `polling`,
     `alerts`, `control_policy`. Mọi section khác (như `network`) bị từ chối
     với `disallowed_section`.
   - **Denylist cứng ở mọi độ sâu JSON (`forbidden_identity_or_secret`):**
     từ chối mọi khóa chứa từ khóa nhạy cảm hoặc danh tính board (`board_id`,
     `board`, `hardware`, `hardware_profile`, `hardware_sha256`,
     `update_platform`, `identity`, `cloud_identity`, `device_identity`,
     `private_key`, `secret`, `token`, `password`, `passphrase`, `psk`,
     `vpn_credential`, `ca_private`, `signing_key`, `store_id`, `config_epoch`,
     `ssh_key`, `client_key`). Quét độc lập cả `template` lẫn `site_override`
     trước khi merge đệ quy.
3. **Phát hiện lệch cấu hình (`detect_config_drift`):**
   - So sánh canonical JSON giữa `reported` và `desired`, trả `in_sync`,
     `reported_sha256`, `desired_sha256` và danh sách tối đa `256` mục
     `DriftEntry` chỉ gồm đường dẫn RFC 6901 JSON Pointer và loại
     (`added`/`removed`/`changed`), không xuất giá trị nhạy cảm.

## 3 Vòng đời Config Job và chống lỗi (`MKT-T07`)

`FleetJobCoordinator::process_job(...)` thực thi tuần tự 7 cổng chặn:

1. **Duplicate `job_id` (idempotent):** tra trong lịch sử có giới hạn
   (`max_fleet_receipt_history = 64`), trả `duplicate_idempotent` cùng kết quả
   trước đó, không apply lần hai.
2. **Hết hạn sau offline (`rejected_expired`):** yêu cầu `utc_trusted == true`
   và `now_utc_ms <= expires_at_utc_ms`; job quá hạn không bao giờ tự phát lại
   khi gateway online trở lại.
3. **Lệch thứ tự (`rejected_reordered`):** yêu cầu `fleet_generation` lớn hơn
   ngặt `high_water_generation_`; chặn gói cũ đến muộn sau gói mới.
4. **Preflight tương thích & bảo mật (`rejected_incompatible` /
   `rejected_forbidden_field`):** gọi `compose_desired_config` trước mọi thao
   tác ghi.
5. **Chống ghi đè sửa đổi local (`conflict_cas`):** đối chiếu
   `expected_config_revision == reported_.config_revision` và (khi có)
   `expected_config_sha256 == reported_.config_sha256`. Nếu kỹ thuật viên tại
   công trình đã sửa local lên revision mới hơn, job bị từ chối và giữ nguyên
   cấu hình local.
6. **Không có drift (`already_in_sync`):** bỏ qua commit thừa khi
   `desired_sha256 == reported_.config_sha256`.
7. **Apply nguyên tử & rollback (`applied` / `rolled_back`):** gọi
   `ApplyCallback`; nếu `ConfigOwner` thất bại, giữ nguyên revision/hash/nội
   dung cũ và không nâng `high_water_generation_`. Mọi receipt được đưa vào
   hàng đợi hữu hạn `pending_reports_` (`max_fleet_pending_reports = 64`) để
   gửi lại idempotent và xóa sau khi backend gọi `acknowledge_report(job_id)`.

## 4 Ước lượng triển khai GAP08 P1

| Hạng mục triển khai P1 | Phạm vi | Ước lượng |
| --- | --- | --- |
| Nối `FleetJobCoordinator` với `ConfigOwner` & lưu bền receipt/high-water | Tích hợp vào Manager (file JSON atomic), giữ qua restart/reboot | 3 ngày công |
| Kênh truyền `reported` / `config job` / `receipt` trên `Connector` (MQTT/HTTPS) | Payload schema v1, retry có backoff, tách biệt hoàn toàn với telemetry outbox & OTA | 3–4 ngày công |
| Kiểm soát canary rollout & stop condition phía Backend / CLI quản trị | Nhóm canary, tỷ lệ lỗi dừng rollout, hiển thị drift diff và xung đột CAS | 3–4 ngày công |
| Kiểm thử tích hợp đa tiến trình (offline/reconnect, reboot giữa apply, CAS race) | Chạy trên Ubuntu VMware + ARM64 QEMU | 2–3 ngày công |
| **Tổng ước lượng GAP08 P1** | | **11–14 ngày công** |

## 5 Bằng chứng kiểm chứng PoC

Xem kết quả Debug, ASan/UBSan và Release trên Ubuntu VMware tại
[report.md](../../build/evidence/mx07-fleet-config-vmware/report.md).
Spike chỉ chứng minh contract và PoC thuần C++20 trong `libs/config/`; kênh
vận chuyển backend thật, lưu bền qua reboot và canary rollout thuộc triển khai
GAP08 P1.
