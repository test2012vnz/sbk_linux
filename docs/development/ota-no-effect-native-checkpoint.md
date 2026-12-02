# C3B2 — native Root/Main no-effect recovery đã đạt QEMU checkpoint

Ngày02/12/2026, theo [plan](ota-no-effect-recovery-plan.md),
[technical](ota-no-effect-recovery.md). Evidence
build/evidence/ota-c3b-native-no-effect/r1/. Source671 SHA
3aaf698d8236588b6109efc0c2bc01723c591787c5d1cc2abc2eabe85ab85192.
Hai .conf RAUC trong manifest là coverage bổ sung, không thay đổi nội dung.

Native incremental58,383s/ARM141,895s đạt. 35 direct tests (records27/scope8) và
5 CTest groups6,749s đạt, gồm nonroot Main process và measured package closure.
Core/channel/outcome-retention57 cases mỗi native/ASan được reuse từ C3B1 qua
unchanged component sources/binary pins; không nhận đây là ASan mới của Root
fault branch. Không full matrix/TSan. Package2,946s/strip helper0,626s đạt.

Root đã nối fresh-lease recovery, validate native/admission, staging trước GC,
outcome-before hoặc receipt-after, terminal read-only inspect và no regrant.
Root attempted nhưng chưa resolve dùng confirm_pending, không báo trial mới.
LAB config3 before_commit cùng protected marker/slotB; Main≤500ms grant, FD7
before_commit, original expiry→writer deny/quiesce→Root exit87 trước outcome.
Coordinator có hai actual resumes, partial staging injection và hai bad metadata
probes; host verifier kiểm đủ extra owner events, GC2 và fallback/coldA.

QEMU256MiB/two Ethernet đạt696,254s: A→B không confirm→fallbackA→coldA. Có6 main
owner launches/8 native preflights, trong đó hai constructor bị từ chối bởi bad
intent hash/conflicting receipt. B nhận đúng original≤500ms grant trước deadline;
FD7 giữ before_commit, original expiry rồi guard deny/child quiesce, Root exit87
trước outcome. Root mới recover partial staging, hai Main mới resume not_applied8,
intent2/op/raw NOR không đổi và confirm_calls0, không regrant. Đây là actual
Main→Root→RAUC/guard trên signed image; không suy ACK/exit87 thành success.

B counter không reset, reboot thực sự fallbackA và coldA; ba A có actual fresh
health confirmations. Next-boot GC2 retire đúng B intent+outcome, raw pair hashes
khớp snapshot; extra owner/probe events đều được kiểm riêng và giữ trong report.
Offline replay xác minh observed events và từ chối5 bộ corruption: missing owner,
false terminal, changed outcome, early expiry và changed GC hash, không chạy VM lại.

Independent read-only audit đạt: final NOR CRC/sector SHA/marker/tail/counters,
hai raw retained v4 pairs, B no-effect pair đã retire; kernel/4 apps/Root helper
trong A/B khớp current artifacts, config/identity/archive branch giữ nguyên,
SQLite quick_check đạt516 samples. Audit không đổi disk/journal/NOR. Historical
no-effect và GC2 snapshots là observation Root guest, không host snapshot mỗi
barrier; raw final data được đọc trực tiếp từ image sau VM terminal.

177 RAM samples: min MemAvailable127360KiB, max all-process PSS81065KiB; không
peak/reservation/OOM gate. Clock instruction, không physical timing/HIL. Extended
fixture max_records1024, max_db_pages128/cache và default512/production policy giữ
nguyên;516 samples cho thấy test nhiều restart cần budget riêng, không là cách
giải storage-pressure boot policy ở production. checkpoint.json khóa source/
binary/status/audit/replay, all jobs terminal/reaped. Không build/test lại cho
các chỉnh sửa chỉ Markdown.
Cross-version readers, cross-boot unresolved sector, redundant NOR/powercut,
production install/boot storage-pressure policy và full milestone matrix còn mở.
Không CI/commit/push/board/tunnel.
