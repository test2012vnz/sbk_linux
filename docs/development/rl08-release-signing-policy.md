# RL08 · Release manifest, compatibility và signing policy

Tài liệu kỹ thuật cho hạng mục **`RL08`** (`5 SP` · Story back-end trong `libs/update`), hoàn thiện chính sách ký, xoay khóa và version policy trên nền `release_manifest.{hpp,cpp}` và `LinuxReleaseVerifier`.

## 1. Thành phần và tệp nguồn

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| Release manifest & compatibility | `schemas/release-manifest-v1.schema.json`, `libs/update/include/sbk_edge/update/release_manifest.hpp`, `libs/update/src/release_manifest.cpp` | Parse strict có giới hạn dung lượng/độ sâu, đánh giá board `compatible`, `abi`, `libc`, `instruction`, `bootloader_profile`, `layout` digest, `hardware_schema`, `data_owners`, `allowed_sources`/`allowed_fallbacks` và `trial`. |
| Signing, key rotation & version policy | `libs/update/include/sbk_edge/update/signing_policy.hpp`, `libs/update/src/signing_policy.cpp` | Tách kênh `dev`/`lab`/`release`, kiểm keyring chỉ chứa public key SPKI, xoay khóa có overlap/retiring/revoked, xác minh OpenSSL EVP (ECDSA P-256/P-384, RSA-PSS SHA-256/384/512) có domain prefix, kiểm `VersionPolicy` anti-downgrade và cổng admission thống nhất `evaluate_release_admission`. |
| Kiểm thử | `tests/unit/update/signing_policy_test.cpp`, `tests/unit/update/release_manifest_test.cpp`, `tests/unit/update/deployment_catalog_test.cpp` | Các target CTest `sbk-edge-release-signing-policy-tests` (`rl08`), `sbk-edge-ota-release-tests` (`ota_release`) và `sbk-edge-deployment-catalog-tests` (`ota_deployment`). |

## 2. Chính sách khóa & tách kênh (`dev` / `lab` / `release`)

- **Cấm private key trên gateway:** `verify_release_signature` kiểm toàn bộ `SigningKeyring::keys` trước khi xác minh; mọi mục chứa PEM `PRIVATE KEY` hoặc PKCS#8 DER đều bị chặn fail-closed với `SigningVerifyError::private_key_material_forbidden`.
- **Cô lập kênh cứng:** cả `envelope.declared_channel` lẫn `matched_key.channel` phải khớp chính xác `keyring.device_channel`. Thiết bị `release` (production) từ chối mọi chữ ký tạo từ khóa `dev` hoặc `lab` (`channel_mismatch`), không có fallback ngầm.
- **Xoay khóa (Key Rotation) & thu hồi:**
  - Hỗ trợ đồng thời nhiều khóa (`active`, `overlap`, `retiring`, `revoked`) tối đa 32 khóa/keyring.
  - Trong giai đoạn chuyển tiếp, khóa cũ chuyển sang `retiring` và khóa mới đặt `overlap`/`active`; khi kết thúc chuyển tiếp, đặt `allow_retiring_keys = false` để cắt khóa cũ không cần sửa code.
  - Thu hồi có độ ưu tiên cao nhất qua trạng thái `revoked`, `revoked_key_ids` hoặc `revoked_spki_digests` (SHA-256 của SPKI DER).
- **Thời hạn & mật mã:** yêu cầu `trusted_utc_seconds` hợp lệ (`not_before_utc <= utc < not_after_utc`); kiểm khớp SHA-256 SPKI DER; xác minh chữ ký OpenSSL trên payload gắn domain prefix `sbk-edge-release-manifest-v1\n`.

## 3. Version policy & cổng admission thống nhất

`evaluate_release_admission(...)` thực thi tuần tự 4 cổng fail-closed (không thể bỏ qua xác minh chữ ký):
1. `verify_release_signature` → lỗi trả `rejected_signature`.
2. `parse_release_manifest` → lỗi trả `rejected_manifest`.
3. `check_version_policy` → kiểm `security_version > 0`, `>= security_floor`, chống hạ `security_version < current_security_version`, `version >= minimum_version`, chặn reinstall cùng version (`allow_same_version_reinstall = false`) và chặn hạ semver (`allow_semver_downgrade = false`) → lỗi trả `rejected_version_policy`.
4. `assess_release` → kiểm tương thích board/ABI/layout/hardware_schema/data_owners/trial → trả `admitted` / `admitted_with_migration` hoặc `rejected_compatibility`.

## 4. Build và kiểm thử

```bash
cmake --build build/linux-debug --target sbk-edge-release-signing-policy-tests sbk-edge-ota-release-tests sbk-edge-deployment-catalog-tests
ctest --test-dir build/linux-debug --output-on-failure -L rl08
ctest --test-dir build/linux-debug --output-on-failure -L '^(ota_release|ota_deployment)$'
```

Đã kiểm chứng 4 biến thể trên Ubuntu VMware (25/12/2026): **Debug**, **ASan/UBSan**, **TSan** (`setarch x86_64 -R`), **Release** đều đạt **3/3** `rl08` và **30/30** `ota_release` + `ota_deployment`. Chi tiết tại [bằng chứng chốt RL08](../../build/evidence/rl08-signing-policy-vmware/report.md).
