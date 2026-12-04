# RL09 — Root publication trước enable target

Tiếp theo [native issuer](config-branch-native-boot.md); trong ủy quyền tự động.
Chưa triển khai nội dung dưới đây, không dùng plan làm install evidence.

## Mục tiêu và đường tích hợp

Actual install đã có Root-owned generation intent/receipt và activation intent/
readback. `rauc_activation_guard.hpp` có callback ngay sau `prepare_activation`
persist thành công và trước NOR effect của `write_guarded`. Đây là boundary để
publish config installation mapping; không ghi mapping sau enable/trial.

1. Root metadata publisher dùng dedicated install-context/selection roots,
   strict single owner, revision CAS/idempotence theo actual operation. Không
   expose arbitrary JSON writer qua RPC. Source/fallback mappings giữ nguyên;
   overwrite đúng target slot và pin actual release/job/install generation.
   Initial factory anchors phải provision từ verified source/reference, không
   tự dựng gen0 khi file bị thiếu ở máy đã provision.
2. Nối Manager prepared receipt qua actual branch IPC/owner query, target branch/
   initial version/reset generation/plan SHA phải được kiểm trước publish. Root
   lấy install generation/job/release/stable operation từ actual journal readback;
   RAUC adapter dùng installed.job làm install operation. Nonce đã persist trong
   activation intent chỉ bind activation attempt, khác Manager prepare operation.
   Slot ID lấy mapping NorBootPolicy, không nhầm bootname A/B với logical ID.
3. Bounded metadata publication có physical reserve/sync/readback và uncertainty
   recovery; root/counter/raw-CAS/reset/owner fences. Không gọi free-space check
   là reservation. Cần đưa cả selection/registry budget vào whole-job gate trước
   activation; thiếu reservation hoặc reader proof phải giữ target disabled.
4. Thêm explicit COW mode vào Root activation composition; sau durable intent,
   persist context và selection, recheck actual branch/reset/reader/job rồi mới
   NOR enable. Giữ baseline legacy mode riêng; thiếu provider trong COW mode
   phải fail closed. Resume không mint operation/gen mới hoặc replay partial
   payload để hợp thức hóa journal đang unresolved.
5. Privileged Manager entry capture current signed release từ local retained
   verifier/staging inputs (không mạng), actual NOR boot + native issuer; drop
   UID theo trusted service policy rồi open selected Manager roots và handoff
   cùng ConfigOwner. Release grant sau start/drain; service IPC vẫn UID owner.
   Không thay current fixture foreground mặc định thành production một cách ngầm.

Files dự kiến: Manager Linux bootstrap/publisher, storage metadata publication
component nếu cần, Root lab activation/install composition và tests, Manager
foreground composition, QEMU packaging/startup/fixtures; technical/SESSION.
Actual reader-first rollout/capacity16, retained-global reset/GC vẫn phải được
hoàn tất theo COW contract. Không nới gate để có positive test.

## Checkpoint và fault window

Đợt native đầu: đưa codec install-context dùng chung vào storage (giữ JSON v1),
Root publisher dưới update-agent dùng hai DurableFiles roots và prepare cả hai
physical reservations trước publish. Thay đúng target, không tạo anchors khi
record missing; resume context-only và exact idempotent completion bằng actual
files/revisions/operation, không replay payload. Tách metadata-complete khỏi
activation grant. Native tests dùng actual roots/fault injection; Root journal
producer/gate provider, registry reservation/reader proof và foreground nối tiếp,
không bật COW activation chỉ vì component metadata đã pass. Manager native
issuer đổi sang codec chung, regression Root context/startup phải giữ.

Gom native publication + caller integration trước incremental build/test. Kiểm
CAS/retry, source mapping untouched, stale receipt/reset, revoke/deadline,
disk/inode ENOSPC, temp bound, crash trước/sau từng publication, grant lock và
UID handoff. Fail giữa context và selection giữ target disabled; boot source
vẫn mở đúng source mapping. Không nhận metadata saved là NOR activation pass.

CP2 ARM64/QEMU256MiB/hai Ethernet WAN-LAN: signed current→target, B save/reboot,
fallback A unchanged, cold boot, wrong/missing metadata và actual enable fault
windows; giữ archive/identity/credentials. Đo RSS/PSS/available RAM và IO/space,
không full matrix từng file. Image gate tối thiểu6GiB headroom vẫn áp dụng;
native floor3,75GiB không được dùng để lách image build. Không block-device host,
board thật, tunnel hoặc Git scope mới.
