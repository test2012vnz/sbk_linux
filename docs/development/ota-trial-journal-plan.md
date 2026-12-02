# OTA U2.1: journal boot trial bền vững

Ngày30/11/2026, tiếp tục tự động theo ủy quyền người dùng. U1 gate đã đạt9/9 Debug/ASan và ARM64 compile. U2.1 tạo file journal riêng của update-agent; không dùng FileConfigStore của Manager vì catalog hiện chỉ chứa cấu hình nghiệp vụ. Giữ cấu hình người dùng bằng file, không thêm DB hoặc heartbeat write.

## Mục tiêu và scope

- `libs/update/include/sbk_edge/update/trial_journal.hpp`, `src/trial_journal.cpp`, target riêng sbk::edge::update_state: single serial owner qua platform DurableFiles, phase trial/confirm_intent/confirmed/rollback_intent/rolled_back, binding/policy/boot-local deadline origin và revision bền vững. Tối đa một job active; không lưu health proof/eligibility để khôi phục quyền confirm sau restart.
- Record JSON version1/closed types/cap8192 bytes, checksum integrity và exact ID/digest/slot/clock/policy validation. Checksum không thay bundle signature. Atomic temporary→current + file/directory sync; commit indeterminate phải fence side effect, reconcile/open đọc lại authoritative current, không tự promote temp. Corrupt/missing/unsafe/root-change/lock/quota/I/O fail closed. Stale temp chỉ cleanup theo contract regular file riêng, không recursive delete.
- `tests/unit/update/trial_journal_test.cpp`, CMake, `docs/development/ota-trial-journal.md`, SESSION/evidence: reopen, idempotence/CAS, unexpected transition, wrong boot/binding, sequence overflow, before/after rename/fsync fault, corrupt/truncated/oversized/symlink/temp và process ownership. Reuse Linux DurableFiles/fault seam PL06; không sửa Manager store/schema hoặc target driver.

## Tích hợp sau U2.1

U2.2 confirmation owner dùng U1+U2.1: persist intent trước backend side effect, kiểm lại proof/deadline/current boot binding sau I/O; backend confirm có bounded deadline và phải kiểm expected context. Lost ACK hoặc crash sau mark-good phải query/reconcile, không đoán. Eligibility có TTL và cần full probation mới sau restart; begin/deadline giữ origin boot trial từ journal, không kéo dài khi process restart. U2.1 chưa gọi RAUC/confirm/rollback/install, không nhận file journal pass là boot A/B pass.

## Kiểm thử và giới hạn

CP0 incremental target/unit, CP1 fault persistence + ASan/UBSan; TSan chỉ khi thêm worker/shared state. ARM64 compile; QEMU host-persistence scenario khi U2.2 thực sự nối coordinator. Full Debug/Release/sanitizer matrix ở tích hợp milestone, không chạy lại từng thay đổi nhỏ. Không block-device host, signing key release hoặc board flash. RAUC signature/compatible admission và file-slot lab/boot thật cần các gate tiếp theo; tunnel tiếp tục hoãn.

## Chi tiết trước triển khai

Bootstrap tường minh tạo durable idle snapshot revision0 trước job đầu; open thiếu current không tự tạo default. Orphan temp chỉ tự bỏ nếu là idle revision0 hợp lệ, chưa chứa job; temp active không được promote khi thiếu current. Begin ghi trial revision1 bằng CAS từ idle. Các phase gồm trial→confirm_intent→confirmed và trial/confirm_intent/confirmed→rollback_intent→rolled_back; journal chỉ ghi intent/receipt do trusted owner cấp, chưa chứng minh backend effect. Operation ID phải mới khi đổi sang rollback, giữ đúng ID khi ghi receipt; terminal confirmed/rolled_back mới nhận job khác. Retry exact request idempotent, không rewind phase hoặc deadline. Revision uint64 lưu decimal string để tránh mất chính xác JSON.

Ghi qua write_new(file sync/checked close)→replace_file→sync_directory; chỉ publish immutable snapshot sau tất cả thành công. Mọi lỗi sau attempt rename là commit_indeterminate, fence đến reconcile; lỗi tạo temp cũng fence writer đến cleanup/reload. Không ghi mỗi health sample. Root riêng chỉ có owner.lock/current/temp, record cap8192, reserve mặc định64KiB có giới hạn cộng an toàn; không dùng quota chung của Manager. U1 thêm equality cho policy/clock để CAS typed, không đổi field/schema/behavior của health gate.

## CP0/CP1 đã chạy

`build/evidence/ota-u21-trial-journal/`: nhóm đầu23/23 Debug đạt; review bổ sung regression cached replay/missing-current tái hiện2/2 lỗi trước sửa (replay-before-fix.log). Sửa last-verified/exact-pending watermark của owner, không rewind/foreign publication hoặc biến mất current thành default. Bổ sung rollback trước/sau confirm intent và SIGKILL bootstrap/active ở hai boundary write/rename.

Source cuối Debug38/38 (25 OTA gồm9 health+16 journal, 13 DurableFiles boundary),1,50s; ASan/UBSan25/25,2,10s, halt-on-error; ARM64 Release sbk_edge_update_state build đạt. source-inputs.sha256 kèm source/fixture/CMake; diff check đạt. Không full matrix lặp, không TSan riêng cho module serial, chưa chạy journal mới trong QEMU hoặc xác minh power-cut eMMC. Source chưa commit/push/hosted CI. U2.1 chốt component; tiếp theo [U2.2 confirmation owner và backend](ota-confirmation-owner-plan.md).
