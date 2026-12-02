# C3C2A — actual readonly slot reader và health journal gate

Ngày02/12/2026. [Plan](ota-root-slot-reader-plan.md),
[technical](ota-root-slot-readers.md). C3C2A đạt native/component và actual QEMU
same-reader health-owner scope; install/activation gate trước ghi vẫn C3C2B,
cross-version/reciprocal rollout vẫn C3C3. Chưa đóng OTA/P0.

## Source và hành vi

Evidence `build/evidence/ota-c3c-slot-readers/r3/`,681 source inputs, manifest SHA
`71ec42ce1db1a41b66a646b2fcf878b5c5979292f543c4b3f5ca04c5237f4cac`.
Base commit7be91564e60e81596e955ad0841f7b60a1622ade; worktree chưa commit.
Delta11 source/config/test files so C3C1. Không đổi dependency, wire1/2,
journal/receipt4/outcome1/GC1–2 hoặc migrate dữ liệu.

Root NativeSource sau full raw A/B image proof đọc actual metadata/helper/note
trên detached ro+noload ext4 views; kiểm actual Root process file identity, không
đổi namespace/execute fallback. Gate inventory dưới same owner lease trước
recovery/GC/admission, trước confirm intent và sát grant sau fsync. Partial outcome
cần exact native context/same boot/unchanged preimage witness; unknown GC stage
không bị xóa để làm gate xanh. Actual image metadata được đo trước ký và bind raw
ELF/file hashes, không suy từ một caller flag.

## Kết quả đã chạy

| Kiểm tra | Kết quả |
| --- | --- |
| Native incremental ba targets | 16,910s, đạt |
| Native parser + source/inventory cases | 24+15=39/39, mỗi nhóm khoảng0,12s command wall |
| CTest trực tiếp | 4/4 groups,2,724s;4 gateway runtime,3 actual Root contract,10 file cases,4 gate-observation cases |
| ASan/UBSan subset build | 51,245s, đạt; không full Root process sanitizer |
| ASan/UBSan parser + source/inventory | 39/39,0,320s+0,322s command wall, leak/halt-on-error |
| ARM64 Root owner build/strip | 49,233s/0,625s, đạt |
| Actual QEMU signed gateway | 743,287s,256MiB/two NIC WAN/LAN, đạt |
| Independent raw audit | đạt, images không đổi do audit |
| Offline event replay | observed run đạt,9 corruption sets bị từ chối |

R1 compile bắt strict JSON/string comparison, R2 bắt GTest labels trùng do đặt hai
throw macros cùng dòng; đã sửa ở R3, không giảm warning/check policy. Reuse service
package C3B2 vì four-app/runtime closure không đổi; actual Root helper/metadata và
full images mới được tạo lại. Source giữ nguyên qua build/ASan/ARM/QEMU/audit.

Actual QEMU A→B(no-effect)→fallbackA→coldA, tám actual reader/preflight gates và sáu
Root/Main launches. Original B≤500ms grant hết hạn trước logical commit; writer
quiesced, Root cut trước outcome. Partial staging được khôi phục, hai Main resumes
giữ intent/job/op/NOR, calls0, không regrant. Hai negative outcome metadata probes
bị chặn trước Main; chúng không là legacy reader probes. Ba physical A confirmations
vẫn theo original grant, B không được báo healthy/confirmed. GC2 retire old B pair.

Raw audit độc lập xác nhận NOR CRC/marker/tail/counters, hai retained v4 pairs,
kernel/four apps/Root helper trong cả hai slot, actual metadata UID/GID0/mode0444/
single link, metadata/ELF SHA/note binding, config/identity/archive branch và SQLite
quick_check/518 samples. Full A SHA
`ff0df2b2dc5dc6a657e86675fc2727b5aa28c133d4326a90f6f87b2ea73f9984`,
candidate B SHA`5faf297dbced73fa7a88487980cce09931d6d5a908a004853185750853397368`.
Root helper6.114.056 bytes, SHA
`382b382ea2b247baa53253ea0416761c6759b09a6f8149b88ff526b2e08a1e90`;
note SHA46237bbd4b8eac222be7cab5cee8ece15f313dbec092612f8310c6dee42b7e66.

Offline verifier từ chối thiếu/đổi/đặt muộn gate, sai image/helper/note binding,
false decision, altered outcome, early expiry và GC hash. Historical no-effect/
GC2 snapshots và gate-before-mutation events là Root guest observations, không
independent host snapshot tại từng barrier. Raw audit chỉ quan sát trạng thái dừng.

181 RAM samples: min MemAvailable125692KiB, max all-process PSS81154KiB. Không
phải peak/reservation/OOM gate hoặc physical timing; instruction clock vẫn LAB.
Default archive policy512/page/cache không đổi, no-effect fixture1024 rows.

## Phần còn mở

Actual signed candidate source trước inactive write, install/activation writers,
legacy/unsupported reader denial, reader-first bridge và reciprocal/repeated OTA
chưa nghiệm thu. [C3C2B plan](ota-root-candidate-reader-plan.md) ghi cả one-shot
receipt và same-boot admission identity hiện hữu, không xem một install pass là
OTA lặp lại. GC partial origin, cross-boot unresolved sector, redundant NOR/
powercut, production service/storage-pressure policies và board/HIL vẫn mở.
Không full matrix/TSan/CI/commit/push/board/tunnel hoặc host block write mới.
