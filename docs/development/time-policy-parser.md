# Typed time-policy v1

Triển khai T1 ngày 01/12/2026 theo [plan](ota-time-policy-catalog-plan.md#t1-trước-source-typed-parser-và-timeowner-dùng-chung). Đây là nền parser dùng chung cho TimeOwner và persistent owner sau này; **chưa có time-policy store/revision/enrollment/catalog hoặc install authority**. [Time service](time-service.md) tiếp tục cùng clock/coordinator/IPC contract.

## API và ownership

`config::parse_time_policy(bytes, domain::Environment)` là hàm memory-only/noexcept, không đọc/ghi file hoặc clock. Thành công trả shared immutable `TimePolicyDocument`: typed `TimePolicySettings`, original bytes và SHA256 của **đúng raw bytes**. Whitespace khác có digest khác dù giá trị policy giống nhau. Document tự giữ bytes/settings, không mượn buffer caller; schema label `sbk.config.time`/version1 là loại document, không tự tạo persisted identity hoặc chứng minh reader-floor.

Settings có backend linux_clock/fixture, time::Policy, absolute chronyc path, monitor port và fixture UTC. Không có Linux syscall/SDK trong model. Target riêng `sbk::edge::time_config` PUBLIC domain/time và PRIVATE existing config hash helper/JSON, không thêm parser dependency cho common config target hoặc header JSON vào public API.

File tối đa8192byte, depth≤8/events≤256 kiểm trong parse callback trước DOM growth; reject duplicate key kể cả escape tương đương. Top-level chỉ schema_version/backend/policy/chronyc/monitor_port/fixture_utc_ms, policy chỉ tám số cùng trust_rtc. Giữ default/range v1 và `time::valid_policy`; số không coerce từ boolean/string/fraction, port1..65535. Chronyc dùng absolute/lexically-normal/no-NUL theo semantics filesystem Linux hiện có. Fixture chỉ lab, `utc_min_ms <= fixture_utc_ms < utc_max_ms - 86400000` theo schema, linux backend không nhận fixture_utc_ms. Không canonicalize/rewrite file khi validate.

Closed error codes: size_limit, malformed, duplicate_key, complexity, invalid, unsupported_version, fixture_forbidden, hash_failed, capacity. Lỗi không trả partial document hoặc input/provider exception text. Overload ProfileHasher là trusted test/adapter seam; default OpenSSL SHA256 helper có sẵn. Validation thất bại không gọi hasher; hasher trả thiếu/sai digest hoặc ném lỗi không được tạo document. Digest không phải chữ ký hoặc migration/admission proof.

## TimeOwner composition và tương thích

TimeOwner vẫn đọc bounded regular file lúc startup và chọn RTC từ hardware inventory. Nó giữ document đã validate, lấy settings để tạo coordinator/LinuxTimeSource; worker, observation, deadline, UTC projection, health, IPC tags/roles và fallback clock behavior giữ nguyên. Bỏ parser JSON riêng và Policy copy thừa trong TimeOwner. Không có source config thứ hai hoặc revision persistent ở T1; thay file vẫn cần restart maintenance như trước.

File v1 hợp lệ/default không cần migrate. Input duplicate trước đây bị nlohmann last-wins nay bị từ chối trước listening; đó là hardening input mơ hồ, không phải schema/data migration. Legacy raw-file mode chưa được công bố là persisted owner catalog. C3B3 guest evidence thuộc binary trước T1, không tự là bằng chứng guest cho Manager mới.

## Kiểm chứng

CP0 Debug parser15/15 và actual archive-catalog process3/3 đạt. Thêm startup regression cho duplicate backend/trust_rtc; frozen Manager ASan C3B3 có SHA từ evidence cũ tái hiện **accept/exit0**, test kỳ vọng reject/exit3 nên fail đúng `0 != 3`. Bản mới đang chạy process4 cùng time core/gateway. Wrapper thu kết quả pre-fix gặp lỗi shell quoting khi kiểm exit status; log assertion đúng đã giữ và xác minh, không rerun pre-fix hoặc đổi app vì lỗi wrapper.

CP1 planned/running: native time core/gateway, ASan/UBSan parser, ARM64 Manager/parser build + user-mode. Chưa ghi pass cho job chưa terminal, không full matrix/QEMU/TSan mới cho refactor component không đổi concurrency. Kết quả và source/flags/binary hashes lưu tại `build/evidence/ota-u3c3b4-time-config/`; tiếp theo T2 persistent store/enrollment/live binding, không bỏ time-policy khỏi required completeness để làm OTA xanh.

Chốt CP1: Debug parser15/15 và time core9/9, actual process4/4 gồm duplicate startup regression, native gateway-time-service1/1 đạt; strict ASan/UBSan parser15/15 và ARM64 user-mode Cortex-A53 parser15/15 đạt. Manager ARM64 Release compile/link và ELF AArch64 đã kiểm, chưa có full-system guest của binary này. Mọi build/test/collector terminal/reaped, source freeze nhả. [Verification](../../build/evidence/ota-u3c3b4-time-config/verification.json) xác nhận539 source inputs SHA776d6eab44978299078c88275406e836099cd27067e56b804e42f8ce51fe6a69 cùng compile flags/binary hashes; frozen old Manager pre-fix được pin theo native source C3B3 riêng. Không test lại vì Markdown/evidence metadata, không commit/push/CI mới hoặc claim whole repository matrix cho T1.
