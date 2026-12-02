# C3B — terminal outcome khi NOR giữ nguyên

Ngày02/12/2026, tiếp tục quyền tự lập kế hoạch/sửa code/test P0 đã được duyệt.
Kế hoạch ghi trước source, sau [C3A](ota-writer-commit-checkpoint.md). Chỉ Linux
host/QEMU ARM64 256MiB/hai Ethernet; không board/tunnel/host block write, không
commit/push tự động. Mục tiêu chung OTA/P0 không thu hẹp thành primitive pass.

## Contract cần đạt

Root có fresh owner lease sau writer cũ đã quiesce, đọc toàn erase sector cùng
boot. Nếu bằng exact before hash của intent4 và khác proposed hash, ghi outcome
`unchanged_observed` durable, không success receipt và không cấp lại grant của
attempt đó. Đây không là bằng chứng chưa gọi erase, không suy trạng thái từ ACK,
exit code hoặc một marker riêng lẻ. Sector khác before/after, boot khác, writer
còn giữ lease hoặc metadata conflict đều không được coi terminal an toàn.

Outcome file có format/version riêng, op/boot/raw-intent SHA/observed-sector SHA,
quiesced/no-regrant và production_admission=false, closed fields. Intent4 và
success receipt4 giữ nguyên. Tạo staging O_EXCL→write→fsync→rename NOREPLACE→fsync
dir; recovery staging chỉ khi intent/native boot/raw preimage/fresh lease đã
kiểm chứng. Không xóa intent để giải pending. Published outcome phải khớp intent
và mutual-exclusive với success receipt. Unknown/conflict fail closed.

## Các nhóm triển khai

1. **Contract/owner và journal.** BackendPhase/ConfirmationPhase thêm not_applied
   ở cuối enum. Core nhận đúng op/binding/current boot rồi báo terminal not_applied,
   không confirm/rollback/regrant; request journal vẫn confirm_intent1 vì terminal
   physical authority thuộc Root outcome. Restart Core đọc lại Root, không fake
   transition sang confirmed. Request/admission wire1 giữ nguyên; inspect response
   riêng not_applied dùng wire2, decoder mới đọc1/2 và decoder cũ fail closed.
   Không mở rộng phase6 âm thầm trong wire1. libs/update backend/confirmation_owner/
   confirmation_channel, Main bootstrap, unit/process tests, technical docs.
2. **Protected outcome và retention.** tests/lab/boot_effect_record.hpp cùng helper
   mới tạo/validate/recover outcome bằng trusted fresh lease và actual sector.
   Retention hiểu cặp intent+outcome hoặc intent+receipt, không cả hai; pending
   vẫn pin, NOR marker chỉ được trỏ receipt thành công. GC dùng manifest2 khi
   retire outcome, vẫn đọc/recover manifest1 và legacy records; unit cut points,
   malformed/partial files, quota và migration readers được ghi rõ.
3. **Nối Root/Main thật.** rauc_health_owner_lab.cpp, effect instance/support có
   fault LAB sau grant trước commit, writer deny/quiesce rồi cut trước outcome;
   Root restart giữ admission/op và native context, lưu terminal outcome, main
   mới resume not_applied với confirm_calls0. Đồng thời kiểm restart lần nữa,
   invalid/conflicting outcome không tạo grant. Không đưa fault vào product API.
4. **QEMU tích hợp.** Coordinator/packager/runner/verifier opt-in cho actual main
   trên signed gateway images. A healthy baseline, B một attempt hết hạn sau
   grant, same-boot terminal recovery không reset counter/confirm. Fresh boot
   là attempt mới, không reuse lệnh/op cũ; kiểm cold boot, GC và config/archive.
   Quyết định confirm/fallback của fixture phải ghi đúng boot policy, không nhận
   not_applied là boot health pass. Audit raw NOR/journal/disk/ELF độc lập.

Files dự kiến: libs/update/include và src/backend/confirmation_owner/channel;
apps/update-agent/lab_main.cpp; tests/lab/boot_effect_record.hpp,
rauc_health_retention.hpp, outcome helper mới, rauc_health_owner_lab.cpp,
rauc_effect_instance.hpp/boot_effect_support.hpp; unit update/retention/channel,
tests/integration/gateway_rauc_*.py và QEMU tools/packaging khi nối nhóm3–4;
CMake/technical/SESSION. Không thay config hardware, protocol telemetry hoặc
khả năng ghi slot của production trong scope này.

## Checkpoint và tương thích

Gom nhóm1–2 trước native incremental/CP1, kiểm Core no-effect đúng/sai op/binding,
terminal không effect dù tick/observe/explicit rollback/restart; wire1/2 closed;
outcome fsync/rename cuts, symlink/hardlink/unsafe mode, partial staging, conflicting
receipt/outcome, checksum/boot/sector/lease và GC cuts/quota. Nhóm3–4 mới ARM/QEMU
CP2; không full matrix mỗi vòng nhỏ. Sanitizer chọn parser/lifetime boundaries
liên quan khi nhóm ổn định, CP3/full matrix để chốt OTA.

Rollback reader cũ không hiểu outcome/GC2/wire2 phải fail closed; không tuyên bố
cross-version rollout đã tương thích. Shared persistent outcome phải được release
reader admission sau này khai báo trước production. Boot khác làm counter đổi,
redundant NOR/powercut, reciprocal A→B→A, storage pressure boot policy và production
install admission còn các gate tiếp theo; giữ goal P0 active khi còn thiếu chứng cứ.

## Chi tiết nhóm3–4 trước source tích hợp

Chọn `--health-no-effect` opt-in riêng, chỉ cùng native health owner và trial
fallback. B vẫn khỏe đủ để cấp đúng original Main500ms grant; không SIGSTOP
Runtime trong scenario này. FD7 barrier ABI1 từ C3A giữ writer ở before_commit,
chờ đúng original deadline rồi thả: writer phải deny, quiesce và full NOR giữ
before hash. Root _exit87 trước khi publish outcome, không tạo success receipt.

Root mới có fresh exclusive lease, validate native/admission scope, recover
partial outcome staging trước GC nếu có, resolve exact before hash cùng boot.
Main thật resume not_applied8, intent2/op giữ nguyên, confirm_calls0. Stop/restart
Root lần nữa và kiểm lại; thử bad intent hash và conflicting receipt trong metadata
LAB phải bị chặn trước launch/grant, restore đúng bytes sau negative probes.
Partial staging injection là fault model, không được gọi là powercut proof.

Không reset B attempt counter hoặc gắn not_applied thành healthy: B có trial
counter1 ở fixture, sau boot còn0 nên reboot thực sự fallbackA; A health confirm
và coldA phải đạt. Snapshot raw intent/outcome từ guest trước khi boot sau GC2
retire chúng; host audit final NOR/remaining records, shared config/archive và
ELF/kernel pairs. Verifier giữ toàn bộ extra owner/probe events và kiểm từng loại,
chỉ chọn final owner từng boot cho invariant boot/health chung, không bỏ lỗi để
khớp một sequence dễ pass. Giữ ordinary confirm/recovery modes không đổi.
