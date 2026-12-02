# C3B1 — Core/channel và protected outcome journal

Ngày02/12/2026, theo [plan](ota-no-effect-recovery-plan.md),
[technical](ota-no-effect-recovery.md); đây là nhóm1–2/CP1, chưa actual Root/NOR
no-effect recovery. Evidence build/evidence/ota-c3b-no-effect/r3/, source667 SHA
01d18f8823d34d3b64b88e2276d0eabbc4ca0fda8da44f5327ad61b911e400c9.

Native incremental9,376s đạt;84 tests: Core27, channel11, outcome/retention19,
records/guard27. Hai CTest groups đạt6,643s, gồm8 process cases của actual Main
không đặc quyền với authenticated synthetic Root. Hai ca mới kiểm terminal thắng
accepted ACK và restart hai lần giữ exact intent, confirm_calls0, không success
receipt/regrant. Synthetic Root không là native admission hoặc MTD proof.

R1 compile dừng vì hai GTest exception macros cùng dòng sinh trùng label; đã sửa.
R2 unit đạt nhưng process test phát hiện health input trong backoff dựng lại gate,
làm terminal8 lùi thành waiting_health1. R3 latch terminal theo exact context/op,
chặn backend regression và không dựng health gate sau terminal; unit bổ sung
immediate sample cùng cooldown, backend regression/resume, và process tests đạt.

Outcome journal test exact raw-intent SHA/preimage/boot, mutually exclusive với
receipt, unsafe metadata/lease, closed schema, partial staging và năm publication
cut points. GC outcome dùng manifest2; test tám cut points cùng quota/pins/legacy
GC1, outcome marker denial và corruption trước unlink. Cut model là process/IO
exception trên regular files, không powercut hoặc NOR/eMMC durability proof.

ASan/UBSan đã đạt cùng84 cases với leak detection/halt-on-error. Incremental
53,550s, Core1,279s/channel0,335s/outcome-retention40,925s/records-guard0,119s.
`checkpoint.json` khóa source/binary/status/contract log và all jobs terminal/reaped.
Không build/test lại cho cập nhật chỉ Markdown sau đó. Chưa
ARM/QEMU cho C3B, không full matrix/TSan/CI/commit/push. Root health owner hiện chưa
consume/publish outcome: cần nối fresh lease/native capture, actual precommit cut,
same-boot Main resume và raw audit trên QEMU256MiB/two Ethernet ở nhóm3–4. Wire2/
outcome1/GC2 cần reader admission trước production; no-effect không reset boot
counter hoặc tự coi slot healthy. Giữ các gate OTA/P0 còn mở.

Đoạn trên là snapshot C3B1. Nhóm Root/QEMU sau đó đã đạt
[C3B2 actual recovery/fallback checkpoint](ota-no-effect-native-checkpoint.md);
không dùng kết quả native C3B1 để thay bằng chứng actual image của C3B2.
