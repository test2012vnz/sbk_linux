# Checkpoint C2B2A: original-scope writer và v4 journal

Ngày02/12/2026, theo [plan](ota-scoped-rauc-confirmation-plan.md), CP1.
Phần triển khai là private LAB writer/record API và native requester checks;
Root engine/coordinator chưa gọi API mới. Không đóng toàn C2B2/3 hoặc OTA/P0.

## Source và thay đổi

Evidence cuối `build/evidence/ota-u3d5c2b2a-scoped-rauc/r5/` khóa658 inputs,
source manifest SHA256 `c271300a565465b79f7691cab923ae21fe1a544acbc83551350c7849a9684855`.
Code thêm mark_scoped cho healthy_a/b, giữ issued/deadline từ main và clamp health,
cấm begin/mark legacy cho scoped path. Callback native/health và original updater
pidfd bắt buộc; kiểm lại sau intent fsync trước grant. Giữ BOOT_ORDER/counter slot
kia. V4 context gắn canonical request/admission, native proof digest, requester
identity và health scope; same_operation/reconcile giữ exact context.

Không đổi wire guard3, channel1 hoặc record2/3. Không ghi format4 vào persistent
volume ở checkpoint này; cặp reader/rollback cho deployment thật còn mở.
Xem [contract và giới hạn](ota-scoped-rauc-confirmation.md).

## Kiểm chứng đã chạy

| Kiểm tra | Kết quả |
| --- | --- |
| Native focused unit |25 legacy +8 scope =33 cases đạt, không skip/disabled |
| Helper host contracts |1 install-role +3 peer/effect cases trong2 CTest groups đạt |
| ASan/UBSan scope subset |8 cases đạt; compile_commands xác nhận instrumentation thật |
| ARM64 helpers |6 executables incremental compile/link đạt |
| R5 final guard edit |Native13,304s/ARM20,170s; contracts0,521s driver |

Unit cases kiểm closed v4, A/B binding/boot/operation/policy, không renew window,
health TTL, privilege/birth fields, receipt context mismatch và giữ counter/order.
Sáu vòng counter trong unit là mô hình thuần, không sáu boot QEMU.
Kernel fixture dùng actual child UID/GID21005, cap0/NNP1 và pidfd: đúng birth sống
được chấp nhận; sai birth/UID/pidfd hoặc tiến trình đã chết bị từ chối.
Scope thiếu native callback bị chặn trước device/journal access.

R4 grouped native build30,296s/ARM10,656s đạt; ASan target riêng23,894s, test0,319s.
Target mới có build_options/sanitizer flags riêng, không lấy tên preset làm bằng
chứng instrumentation. Lỗi dependency include của target test và fixture reap
SIGKILL đã sửa trước kết quả cuối; không thay guard để bỏ kiểm requester chết.

R5 chỉ đổi rauc_effect_instance.hpp để khóa legacy begin/null-context misuse.
Đã kiểm actual ninja object dependency lists của cả hai native test executables
và ASan scope executable: không phụ thuộc header đó. Binary SHA trước/sau giữ
nguyên, nên reuse33 unit và8 ASan từ R4; không chạy lại test không bị ảnh hưởng.
R5 rebuild đúng hai helper source bị ảnh hưởng trong sáu target, rồi rerun
contracts với executables mới. Không full Debug/Release/TSan/QEMU matrix.

Source/binary/reference reuse nằm trong verification.json, R4 asan-verification.json
và logs/status; mọi jobs terminal/reaped. Không CI/commit/push, board, tunnel hoặc
host block device writes. C2A r8 images/package và diagnostic r6 vẫn giữ.

## Chưa được chứng minh

actual_scoped_rauc_dispatch=false và actual_main_rauc_health_grant=false.
Chưa có Root native admission/health assembler, kênh main→RAUC chạy trong image,
actual v4 receipt/crash/reply-loss, healthy reset mỗi A/B boot, QEMU RAM/timing mới
hoặc repeated boot/fallback. Host contracts chỉ chứng minh từ chối ngoài LAB;
native requester/record test không thay actual MTD effect.

Tiếp theo nối Root engine/relay và owner handoff theo plan, bootstrap main mới từ
actual sources, rồi package/test QEMU256MiB/hai WAN/LAN. Cancellation sau grant,
first image-write gate, v4 pending reconciliation/retention, reciprocal update,
shared-data reader/rollback compatibility và C3 vẫn còn trong mục tiêu đầy đủ.
