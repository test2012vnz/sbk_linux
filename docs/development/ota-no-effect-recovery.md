# C3B — outcome NOR không thay đổi và terminal Core

Theo [plan](ota-no-effect-recovery-plan.md), đang triển khai. Nhóm contract,
protected journal và retention đã đạt native và ASan/UBSan CP1. Nhóm Root/QEMU
đã đạt [C3B2 actual QEMU checkpoint](ota-no-effect-native-checkpoint.md). Kết quả theo checkpoint riêng, không
coi mô tả contract là evidence Root/NOR thật. Xem
[checkpoint C3B1](ota-no-effect-recovery-checkpoint.md).

BackendPhase::not_applied=6 và ConfirmationPhase::not_applied=8 là terminal của
đúng operation confirm_intent trong cùng boot, exact binding/policy/begin và
rollback_permitted=false. Core không gọi confirm/rollback lại; không đổi journal
intent1 sang confirmed/rolled_back. Root là owner của physical outcome durable,
Core request journal giữ intent gốc. Resume phải kiểm lại Root, không coi status
cache hoặc journal intent là kết quả success. Explicit rollback trên terminal
này không tạo effect. Backend channel cũng từ chối confirm sau not_applied.
Terminal được latch theo exact context/operation trong phiên. Health input trong
backoff không được dựng gate hoặc làm status lùi; backend trial/confirmed regression
sau một terminal đã verify bị chặn. Process mới phải đọc lại Root durable outcome,
không có latch chỉ từ raw JSON chưa authenticated.

Request/admission/success wire1 giữ nguyên. Riêng inspect not_applied response
dùng version2; decoder mới đọc cả hai nhưng reject phase6 trong1 và reject response2
khác not_applied. Request2 vẫn bị reject. Decoder cũ không thể hiểu terminal mới
và fail closed. Durable intent4/receipt4 chứa request/admission1 giữ nguyên bytes
và canonical checks; Core TrialJournal format1 không thay đổi.

Protected outcome tên healthy-OP-outcome.json, format
sbk.edge.nor-guard-lab-no-effect/version1, outcome=unchanged_observed. Nó bind boot,
op, SHA raw bytes intent4, exact observed SHA==intent.before và khác after,
child_quiesced/no_regrant=true, ACK-used/production_admission=false. Không có
success receipt cho cùng operation. Schema không suy ra chưa từng gọi erase.
Assembler Root phải có fresh exclusive lease trước spawn writer mới, cùng native
boot và full-sector readback; helper chỉ journal hóa proof đã capture, không có
device access, không tự biến JSON caller thành authority. Duplicate FD của lease
đang chia sẻ với writer còn sống không phải proof quiescence.

Publication: O_EXCL outcome.next, write, fsync file, rename NOREPLACE, fsync dir.
Staging partial/zero được phục hồi chỉ sau exact intent/boot/preimage/protection
checks và không có receipt/final/GC transaction/metadata name lạ. Bỏ staging chưa
publish, fsync rồi tạo lại outcome canonical, không xóa intent hoặc cấp grant.
Published file được re-read/validate với raw-intent SHA và fsync dir khi resume.
Unknown sector/boot/unsafe file/conflict giữ nguyên evidence và fail closed.

Retention có thể giữ intent+receipt4 hoặc intent4+outcome1, không cả hai. Current
boot, marker boot và pending vẫn pin; NOR health marker chỉ được tham chiếu
success receipt. Pair outcome old/unpinned retire bằng GC manifest2 với hashes;
manifest1 tiếp tục dùng cho cặp receipt/admission cũ. New reader xử lý cả1/2 và
resume partial deletion theo cùng pins/raw hashes. Old reader không hiểu outcome/
GC2 phải fail closed; production release reader admission/migration chưa được
nghiệm thu, không tuyên bố cross-version rollback đã tương thích.

Native CP1 đã cover Core terminal/op/binding/boot/restart, wire closed, outcome
cut points/partial/unsafe/lease và GC1/2 recovery;84 native+84 ASan cases trong
build/evidence/ota-c3b-no-effect/. Actual Main→Root→RAUC, ARM/QEMU256MiB/two NIC
và independent raw audit sau đó đạt tại build/evidence/ota-c3b-native-no-effect/.
Reader rollout/cross-boot unresolved sector/powercut còn là gate tiếp theo;
C3A primitive pass không thay actual C3B2 evidence. Không host block write/board/tunnel.

## Nối native Root và scenario C3B2

Root giữ fresh owner lease, kiểm native/admission digest của pending intent cùng
boot, phục hồi staging trước GC, rồi mới recover pending. Exact before tạo
outcome1; exact after dùng receipt reconciliation cũ; khác cả hai hoặc boot khác
fail closed. Sau load admission, current-boot outcome được bind lại toàn scope,
Main mới dùng response2/not_applied8. Inspect chỉ re-read/validate metadata và
full NOR, không fsync lặp mỗi poll; publication/resume mới fsync. Confirm sau
terminal bị reject. Root đã bắt đầu dispatch nhưng chưa resolve báo confirm_pending
với exact operation, không báo trial mới để consumer dispatch lại.

Config owner version3/fault=before_commit chỉ với protected
/etc/sbk-health-no-effect và slotB trong LAB. Source/writer dùng FD7 ABI1 và
original Main window≤500ms: grant hợp lệ, before_commit event, chờ exclusive
deadline cũ, ACK chỉ thả barrier, guard deny, child quiesced/full sector unchanged,
Root _exit87 trước outcome. Không tạo receipt thành công. Version1/2 defaults,
grant3, request/admission1 và records4 giữ nguyên.

Runner opt-in --health-no-effect cần --health-owner và trial fallback, không đi
cùng --health-recovery. B không bị SIGSTOP Runtime; coordinator inject partial
outcome staging, restart actual Root/Main hai lần, kiểm terminal8/intent2/calls0,
thử bad SHA và conflicting receipt bị từ chối trước main launch, restore exact
LAB metadata. Những injection này không là physical powercut. B counter vẫn0,
reboot fallbackA rồi coldA, mỗi A có fresh actual health confirmation.

Extended no-effect fixture dùng history max_records1024 như recovery fixture,
vẫn max_db_pages128/512KiB và cùng cache; default512 và production health/quota
không đổi. Không dùng tăng quota test làm bằng chứng đã giải boot policy khi
history đầy ở production. Package thêm gateway_rauc_no_effect.py vào measured
closure A/B. Runner giữ no-effect-events.json trước verify để recheck verifier
offline khi cần; không reboot/build lại chỉ vì sửa parser/verifier host.

Host verifier kiểm cả6 owner launches/8 native preflights,2 bad constructors,
2 no-regrant resumes và metadata snapshots/GC2. Invariant boot chung chọn final
owner của từng boot; extra events vẫn được validate và giữ trong report, không
viết lại failed B thành healthy. Root emit GC manifest sau fsync để đối chiếu
pair raw hashes trước khi boot sau retire record. C3B2 đã đạt actual two resumes,
bad metadata denial, fallback/coldA và independent raw audit; powercut và
cross-version/cross-boot unresolved sector vẫn chưa được nghiệm thu. Ambiguous
dispatch của owner còn sống giữ pending tới controlled owner recovery, không
gia hạn permit hoặc tự grant lại; production service recovery policy còn gate riêng.
