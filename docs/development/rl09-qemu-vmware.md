# RL09 COW trên QEMU ARM64 trong VMware

Đợt triển khai được duyệt ngày 05/12/2026. Runner
`tools/qemu/run-rl09-cow-lab.py` tạo fixture file-backed riêng dưới `/var/tmp`.
Guest dùng Linux ARM64, U-Boot NOR, RAM 256 MiB, hai NIC, hai slot ext4
256 MiB, state 1 GiB và payload chỉ đọc 512 MiB. Đây là profile LAB của QEMU.

## Gate nghiệm thu hiện tại

RL09 còn mở. Bảng này tách kết quả COW thật khỏi native model và các lượt
OTA shared trước đó; không dùng số test pass để suy phần trăm hoàn thành.

| Gate | Kết quả thực tế |
| --- | --- |
| Signed install và activation qua đủ năm phase | Đạt trên cohort Root261 và Root57/Gateway85, actor trong signed slot; metadata/fork được commit |
| Reboot tự nhiên sang B và chọn đúng fork | Đạt trên exact snapshot; chưa suy health từ việc boot được |
| Health confirmation tại slot B | Đạt trên inventory-parse-r1 và fallback-finalize-r1: Root effect/readback/last-good và Main receipt_verified cùng operation/PID; không suy từ ACK |
| Release source hold sau health B | Đạt: Root observed/error0/broker0, registry5 và durable release record đúng plan/job/reset/context |
| Cold health sau confirm | Đạt trên cold5 Root261: actual boot/op mới, last-good1→2/previous hash, Root/Main/NOR khớp; registry bytes5 và26service credentials giữ nguyên. Root57 chưa chạy cold |
| Fallback COW khi B hết lượt | Ba fault boot và source A Manager đã đạt; Root chặn sau publication observation, trước Main. Chưa fallback health/release pass |
| Confirm/rollback giữ đúng software/profile/config cùng dữ liệu persistent, identity và credential | Chưa nghiệm thu trọn luồng COW; hiện có so khớp hai fixture identity/credential, chưa đủ cho toàn bộ service stores |
| Chuỗi năm job, quota, rollover và thu hồi | Chưa đạt trên QEMU; native component evidence được ghi riêng |

### Checkpoint trước khi tạm dừng để cài VM mới — 06/12/2026

Người dùng yêu cầu tạm dừng sau checkpoint này. Root57db36ca8ed31db732b3acbe4fdb91d07729cacc3afa40bee8ef89feed8311ef
chỉ đổi mapped health actor để dời diagnostic last-good read trước window và
tách diagnostic guard; Gateway85/các actor khác giữ nguyên. Native25regressions
đạt590ms, incremental native/ARM mỗi4steps. Signed cohort baseline28316 natural
exit0: startup3/install5phase/boot B/Root-Main health/release nguồn đạt.

Clone `fallback-finalize-health-r1-1796483156232` bootB
fb4091e1-7aee-4967-8881-b2a8c60df2b2, operation7930a77dc27c83dff61d25385ed1314a,
updaterPID281. Root effect1/Main phase3/journal3/rev3/reason12/confirm1 cùng
boot/op/PID, registry5. Last-good1 payload0431d3501f6d425ec19c5c47e0cf96f8a945f3d06bab1b893c9e3eec796c592e.
Readback chỉ trên copy khớp journal/NOR/raw slots và parent mọi disk giữ nguyên.
Diagnostic B: environment unchanged1/boot_error0/window_live1/fallback0;
capture23965us/publication0us/readers97us/total26783us/window500ms. Main original
issued/deadline1000ms giữ. Đây chưa đo publication nhánh fallback.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback-finalize/fallback-finalize-baseline-target-health-checkpoint.json),
[readback](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback-finalize/fallback-finalize-baseline-readback.json)
và [index](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback-finalize/fallback-finalize-baseline-evidence.json)
đã SCP/SHA verify: archivebfb9421d8cb44edcf89d79c8b01292de33ff1b756e20f62fd287b9df8f4866b5,
checkpoint0b3d78d5d4e8648349a9f0460219cd5d9a5d55708364bdaede51221eb3775c3d.
Native/readback scratch đã dọn; current QEMU đã dừng. State snapshot
5e4f9b25dd331db27c4166e1a5ee9f9f36f30861f4a3cabda2a31658b3194eca giữ.
Cold/fallback Root57 chưa khởi động; collector/wrapper đã chuẩn bị, không phải
evidence pass. Giữ positive cold5 Root261 và r2 pending. Danh sách cache/snapshot
VM cũ cần bảo toàn có trong
[handoff inventory](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback-finalize/fallback-finalize-pause-handoff.json).
RL09 vẫn mở, chờ người dùng cho tiếp tục trên môi trường mới.

### Baseline sau cache inventory — 06/12/2026

Pipeline14347 exit0 đủ startup3/install5/health/release trên
`cow-inventory-parse-1796483156232`, exact clone
`inventory-parse-health-r1-1796483156232`. Root manifest261a905e5b8530cf566264ddef0dd63c2d48a32b2be201c75d89e80f1a8d05f5,
Gateway85 giữ. BootB17b481c2-67d1-43d9-8ab8-3f3e7c0baa55, operation
cf7029da49554cad6b484e3d8d828104, updaterPID277. Root effect1/Main confirm1/
phase3/journal3/revision3/reason12; release observed/error0/broker0/registry5.
Marker grant_health_ready883547us từ Root enter, original issued/deadline
1000ms cho scoped effect giữ nguyên. Finalization164152us/26952us/window500ms.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/inventory-parse/inventory-parse-r1-target-health-checkpoint.json),
[readback](../../build/evidence/qemu-vmware-rl09-cow-startup/inventory-parse/inventory-parse-r1-readback.json)
và [index](../../build/evidence/qemu-vmware-rl09-cow-startup/inventory-parse/inventory-parse-r1-evidence.json)
đã SCP/SHA verify: archive bd00ef4b25f08d270a1bef9df49a2f26323e74f9ab2032400cd353678eed0730,
checkpoint9cb8bd78af0a16dff7fe0844c1d0a2693c020875ceb0e837f38af6d7a8bdc84c.
Journal/NOR/registry release khớp plan/job/reset/context trên copy; source và
signed slots giữ nguyên, scratch đã dọn. Source state
c0957930757fe3823da1154f498d20f6cc7066be850d26e9f60a4027c5d5d1f3.
Cold5 từ positive này đã đạt health/last-good2 như checkpoint bên dưới;
chưa COW fallback/full preservation/5jobs pass.

### Cold health sau confirm đạt — 06/12/2026

Cold5 natural exit0 trên `confirmed-cold-health-r5-1796483156232`, không rearm
hoặc external Root actor. Boot B afde29c0-6450-40d2-baf8-06b0c2a87339, operation
e3e593d2ba084cdcfc3864bc424b0527, updaterPID270. Root effect1/Main phase3/
journal3/revision3/reason12/confirm1 cùng boot/op/PID; release observed ở5.
Actual target Manager chọn lại branch/version d/e/f/a/revision1. Readonly RAUC
primary rootfs.1, denied Mark, credential/NOR smoke giữ nguyên.

Validator replay ext4 chỉ trên copy, đối chiếu source/cold full record envelopes
và payload hashes: old health0 giữ, health1 good có revision2 và previous SHA
b72c40bd3968939b54a7ade6724052e56b1bcf9bc7e258e0ae91679f9c3855b5, current good
d09c6faa8c76c341f1ec0cb07e83303626dbb995788cc4076e8617105bd266a1. Root receipt/
admission/Main khớp raw NOR a99603c665c4fb6f65952db66d4521fa9797e5ccf3e3b2505000600b1588f335.
Bank2/3 còn unused, signed A/B và mọi disk source không đổi. Registry/plan
bytes giữ nguyên, release operation3/context đúng;26service credential files
so khớp cục bộ, chỉ xuất boolean/count. Counter bootloader B3→2 rồi health về3,
net NOR chỉ đổi SBK_HEALTH_BOOT/OP, tail giữ nguyên.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r5-checkpoint.json)
và [index](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r5-evidence.json)
đã SCP/SHA verify: archive3f66fe631b82a699e6b1a260951a591fe6f6d7669f47a5cf098234f3049521c3,
checkpoint1e3ac8ab56c0ec2776ca77104758cbeee4737befabd6c8afdbdab17f85f5f3e5.
Cold state292652f1e4fefc285975aa838e7b94dfd595dac9e447904a925d6584cba32ff0;
source c0957930757fe3823da1154f498d20f6cc7066be850d26e9f60a4027c5d5d1f3 giữ.
Scratch copies đã dọn; giữ positive và pending snapshots phục vụ recovery.

Diagnostic guest finalization631542us/31311us/window500ms, marker
grant_health_ready953108us từ Root enter; scoped effect vẫn original1000ms.
Không dùng timing hoặc credential comparison thay nghiệm thu dữ liệu được
ghi qua service trước OTA, COW fallback/5jobs hoặc physical/board/HIL.

### Fallback COW: harness và checkpoint — 06/12/2026

Sau khi cold health ổn định, dùng fresh sibling của positive snapshot cho ba
startup fault khai báo trong readonly payload, trước gateway startup. Giữ
nguyên signed A/B và để U-Boot tự tiêu thụ B3→B2→B1→B0, boot kế tiếp chọn A;
không sửa counter hoặc image để giả lỗi. Dùng lại cách tách failed-startup
scope của shared [R8](ota-post-confirm-fallback-qemu-checkpoint.md), nhưng
kiểm COW riêng, không dùng kết quả shared thay bằng chứng COW.

Mỗi boot fault cần actual boot/NOR, không health effect, không thay journal
owner hoặc persistent service stores. Trên A chạy actual source Manager,
Root/Main fallback health và source-release handoff. Release-fallback giữ
operation3/actor7/trace9 như release đã lưu cho cùng job, active branch/version
là source trong plan; xem [contract](config-source-maintenance.md). Không cấp
operation mới để lách release conflict. Đối chiếu fallback observation, chuỗi
last-good, running image/profile/config, registry và credential. Install job/
target release gốc vẫn giữ; source health không đổi job thành candidate success.
Cold reopen A và install tiếp thuộc các bước riêng còn phải kiểm.

Runner đã có `--fallback-probe SOURCE --fallback-output FRESH_SIBLING` cho
snapshot cold health đã đạt. Nó tái dùng đúng cặp signed slot, kiểm counter
nguồn B3/A2 và sao chép riêng NOR/state/payload; payload mới chỉ thêm scenario
và helper, không dựng lại image hệ thống. Ba VM đầu fault trước `startup_probe`,
helper chỉ đọc NOR và lưu progress LAB riêng ngoài namespace journal owner.
VM thứ tư khởi động source Manager, dùng `--serve-config-fallback` và
`release-fallback` với cùng release operation/context. Registry kiểm nguyên
bytes; credential chỉ xuất boolean/count. Mỗi VM có log/index cold riêng,
không chạy lại output cũ; cuối cùng kiểm toàn bộ disk snapshot nguồn không đổi.
`fallback-report.json` chưa thay offline durable readback: chỉ sau khi đối
chiếu last-good/fallback observation/NOR trên bản sao state mới nghiệm thu.
Đợt nối runner này không đổi binary Root261/Gateway85 hoặc schema persistent.

CP1 guards đạt11/11 trong0,505s; syntax năm Python file đạt. Lượt đầu r1 dừng
sau ba fault vì host kỳ vọng primary B kể cả khi B hết lượt. UART cho thấy
booted B vẫn đúng nhưng native RAUC next-primary là A. Đã sửa oracle theo
counter và thêm regression; không đổi native handler hoặc sửa NOR.

R2 handle72055 exit1 sau ba fault tự nhiên B3→2→1→0 và actual boot A
fb1adb39-cb8d-44b0-a544-56ce958b85e2. Manager chọn đúng source branch và toàn
bộ version từ plan. Root báo `native fallback observation changed during
publication` trước khi xuất health source/Main. Đây là combined guard
NOR/native boot/window, chưa đủ diagnostic để kết luận riêng deadline.
Runner dừng VM sau lỗi; A chưa natural completion, chưa health/release pass.

Offline validator replay journal chỉ trên copy: fallback observation đã được
ghi, previous last-good revision2/payload hash đúng, nhưng health banks2/3 vẫn
unused và last-good chưa tăng. Records cũ, plan, registry bytes5 và26service
credential files giữ nguyên. NOR chỉ tiêu thụ counter, health marker vẫn của
cold5; cả signed slots và toàn bộ snapshot nguồn không đổi. So credential chỉ
trong bộ nhớ inspector, evidence không xuất giá trị hoặc hash secret.

[Checkpoint r2](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback/cow-fallback-r2-checkpoint.json)
và [index](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback/cow-fallback-r2-evidence.json)
đã SCP/SHA verify: archive0321bd1d25cba315de9d044d8e457e1828ef650064f836724df457299e8d38c6,
checkpoint6dc4d563777d06e92a67eeb9ac43a0889d37ce86be53a7427c73c7a5751f8524.
Giữ r2 state2a6e9ec456a217e3a76c4dcfafb7f286b23e799e8f04e7545e1942fe003eea84
cho recovery; không replay. R1 đã archive/SCP/SHA verify và dọn đúng clone
2.485.606.393logical bytes; scratch đọc lại hai lượt đều đã xóa. Tiếp tách
diagnostic sau publication rồi sửa nguyên nhân thực, giữ native500/Main1000ms.

### Baseline sau tối ưu decode — 06/12/2026

Pipeline12886 exit0 trên `cow-health-decode-1796483156232`, exact clone
`health-decode-health-r1-1796483156232`. Root manifest9138d059679dad90a5ff6285923acaf06fcb48585e9c770bb6d933f2a9c630f2,
Gateway85 giữ nguyên. BootB816f0347-bd72-432f-bafb-0810d9759f97, operation
cbcffbc77f3e02465806b17949f8bd60, updaterPID288. Root effect1, Main confirm1/
phase3/journal3/revision3/reason12; release observed/error0/broker0/registry5.
Marker grant_health_ready ở924117us tính từ Root enter; scoped guard vẫn
enforce issued/deadline original1000ms cho effect. Receipt/last-good là phần
publication sau effect. Không dùng total_elapsed1892852us của cả call để suy
effect trễ. Finalization preparation163282us/native32285us/window500ms.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/health-decode/health-decode-r1-target-health-checkpoint.json),
[readback](../../build/evidence/qemu-vmware-rl09-cow-startup/health-decode/health-decode-r1-readback.json)
và [archive index](../../build/evidence/qemu-vmware-rl09-cow-startup/health-decode/health-decode-r1-evidence.json)
đã SCP/SHA verify: archive eeb234f06463d2f81cfbca858923d13139814f4cfd1e0fe84f59982ac48bb1b6,
checkpoint b039e3b0f91579893f52e7615bc06e50dd3c2432e22f779909d154b01993af25.
Replay ext4 chỉ trên copy; journal/NOR/registry release khớp plan/job/reset/
context, source và signed slots giữ nguyên, scratch đã dọn. Source state
0d78061c1d073f94e651558d3ac2a4dd013b094488050ea046a2a88f614069e8.
Cold4 từ positive này đã bootB2749eb08-322b-440c-b9df-f6f015284e28 nhưng negative
trước final grant như bên dưới. Chưa cold health/rollback/full preservation/
5jobs pass. Native CP1 còn hợp lệ; không full matrix mới hoặc board/HIL.

Cold4 finalization838222us/40419us/window500ms đạt, Main PID273 khởi động.
Scoped trace unwind1078614us, readers_ready cuối1025984us, original1000ms
giữ nguyên. Guest được SIGTERM sau lỗi đã quan sát; runner85199 exit1 thiếu
boot_complete vì diagnostic stop, không natural completion. Readback copy
xác nhận intent/plan mới durable, receipt/outcome/good unused, last-good1 và
health markers cũ giữ nguyên, chỉ counter B3→2. Registry bytes5, source mọi
disk và signed slots không đổi; scratch đã dọn, clone giữ cho recovery.
[Negative report](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r4-negative.json)
và [archive index](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r4-negative-evidence.json)
đã SCP/SHA verify: archive46c8d2c90cfff6cd11e9293ef990535d0cfb9111e37cc472693053e46117ec9c,
report9f157feb00c45134bf7f7380632454ac69d59f95cafac3a6c0e95799bd54409c.
State clone2159b444543b16c952d34e4f5000316fdae65878d789d76846cddeea2c15786c.
Đang kiểm component memoization toàn inventory theo
[storage technical](native-journal-fixed-slots.md): Debug25 và ASan/UBSan25 đạt,
source/log/binary SHA và temp cleanup đã lưu/verify CP1. ARM6steps và Root261/
Gateway85 package đạt, manifest/seal/source lineage đã SCP/verify. Signed
cohort đủ4images và metadata/source hashes đã SCP/verify. Startup3 mới đạt,
baseline install/health/release đang chạy trước cold5; chưa health cache inventory.

### Checkpoint finalization trước tối ưu decode — 06/12/2026

Pipeline30595 exit0 trên `cow-finalize-preflight-1796483156232`, exact clone
`finalize-preflight-health-r1-1796483156232`. Root manifest365da06fa87b25a5a17124d07ab2c9fdcca88a2630aa0e01aeddfc695aa49297,
Gateway85 giữ nguyên. Boot B30a75cc5-79c9-43b5-a3cd-3443025b0ce6, operation
a37ace5a03c974e8dd2ea214e39f6dec, updaterPID276; Root effect1/Main confirm1,
journal3/revision3/reason12. Source release observed/error0/broker0, registry5.
Validator replay ext4 chỉ trên copy, đối chiếu journal/NOR/plan/job/reset/context,
raw slots và source state giữ nguyên, scratch đã dọn. Diagnostic guest
preparation163520us/native32212us/window500ms chỉ phục vụ đo, không là authority.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/finalize-preflight/finalize-preflight-r1-target-health-checkpoint.json),
[readback](../../build/evidence/qemu-vmware-rl09-cow-startup/finalize-preflight/finalize-preflight-r1-readback.json)
và [index](../../build/evidence/qemu-vmware-rl09-cow-startup/finalize-preflight/finalize-preflight-r1-evidence.json)
đã SCP/SHA verify: archive c962b815c80d14e63f28db5d83a4cecfa0991cb083980a6b90cb1d4f97c58fbf,
checkpoint e1308c64c7ac10fab0c559975256b3689d4ffabc9d499064e00d5842ad1ea9b4.
Source state a3492deb68ec465e9edd3df3360f7b8582437e1c856fb946c2a5285306eb2305.
Cold3 từ snapshot này negative ở scoped confirmation sau finalization đã qua;
chưa coi baseline là cold/rollback/data-before-OTA/5jobs pass. Giữ cold2 và các source
recovery còn dùng; không full matrix mới hoặc board/HIL/physical timing.

Cold3 boot B519d1283-f713-42b9-9e64-1ffc388abf01. Finalization preparation868104us,
native33344us/window500ms đạt; Main đã khởi động nhưng confirm unwind ở1129194us
trước final grant (readers_ready1070722us), original window1000ms giữ nguyên.
Chủ động SIGTERM đúng guest sau trace lỗi để giữ pending recovery, runner79965
exit1 thiếu boot_complete là hệ quả của diagnostic stop, không báo natural
guest completion. Readback trên copy: intent/plan durable cho revision2,
receipt/outcome/good mới còn unused; last-good1 và health marker cũ giữ nguyên,
chỉ bootloader counter3→2, NOR chưa có health effect mới. Registry bytes5,
source mọi disk và signed slots không đổi; scratch đã dọn.

[Negative report](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r3-negative.json)
và [archive index](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r3-negative-evidence.json)
đã SCP/SHA verify: archive2b89d2aac629cfed84dc676c2e8a94d2a56722ab7bfa6efb9e0f6f980c97ce3f,
report dbd5f06f507e8c9a6d1e8f008bc11faa174b020e5cceef433d255ceb55a58a54.
Snapshot state6cfb75176797cb9e31e4b1704399e5ed5678d24a05a09db2c30ec12254e4a4dc
giữ để recovery, không replay cold3. Đang tối ưu giải mã health trên fresh
physical captures theo [storage technical](native-journal-fixed-slots.md);
Debug12scope+23fixed-health và ASan/UBSan23fixed-health đạt, report/logs đã lưu
và SCP/SHA verify. ARM6steps đạt; Root913/Gateway85 package đã lưu seal/source
lineage, signed cohort đủ A0/B0/B1/A2 đã SCP/verify metadata và source hashes.
Baseline startup/install/health/release mới đang chạy; chưa health QEMU bản cache.

### Checkpoint health và source release trước bản finalization — 06/12/2026

Pipeline70445 exit0 trên cohort `cow-release-slot-binding-1796483156232`:
startup3/install5 và exact clone `release-slot-binding-health-r1-1796483156232`.
Root manifest a350c045d32ad48be29522b9f91797d1b0eb2e8a215f2e23437443db01560108,
Gateway85f9b2c3f6ad737743083e6e4cbe53c830b106037bc5383ff21fbad17097accd.
Boot B f40e7da1-225a-4734-a681-a208ea90e828, health operation
bf170a34937d0af45f058232bd7879ff; Main journal3/revision3/reason12,
confirm_calls1/updaterPID275 khớp Root effect1 và receipt/last-good.

Release observed ở registry5. Offline validator replay ext4 journal trên copy,
đối chiếu durable release operation/context, job, canonical plan hash, source
version và reset với registry. Journal health khớp Main/NOR và image hashes;
hai signed slot và activated parent giữ nguyên. Không tăng window1000ms,
freshness500ms, Manager4s, không actor override/rearm/replay.

[Checkpoint](../../build/evidence/qemu-vmware-rl09-cow-startup/release-slot-binding/release-slot-binding-r1-target-health-checkpoint.json),
[readback](../../build/evidence/qemu-vmware-rl09-cow-startup/release-slot-binding/release-slot-binding-r1-readback.json)
và [archive index](../../build/evidence/qemu-vmware-rl09-cow-startup/release-slot-binding/release-slot-binding-r1-evidence.json)
đã SCP/verify. Archive SHA c48d75a0ff1e1982539392ab394b9c210b2600511b7447b22aa7fd041f482ca8;
checkpoint SHA0a058c264a6c8795d44071169e80572f68a36ef71c1a5209bd6064f31c4f16f9.
Giữ positive snapshot và parent để kiểm cold health/recovery. Gate này chưa
xác minh đầy đủ persistent service stores, rollback/fault cuts hoặc5jobs/
rollover/quota/GC. Hai fixture identity/credential không thay nghiệm thu đó.
Chưa full CP2 matrix mới, board/HIL hoặc physical timing.

Hai clone negative diagnostic/preflight đã archive, kiểm SHA ở Windows/VM,
kiểm lại state/images và xác nhận không tiến trình tham chiếu rồi dọn
4.971.002.622B logical. [Cleanup report](../../build/evidence/qemu-vmware-rl09-cow-startup/release-slot-binding/release-slot-binding-checkpoint-cleanup.json).
Positive clone, activated parent, package và snapshot cần recovery khác giữ.

### Cold boot sau confirm — đang triển khai

`--confirmed-cold-probe SOURCE --cold-output OUTPUT` chỉ nhận snapshot đã có
signed install/activation, target health và release observed ở registry5.
Output phải là sibling mới dưới `/var/tmp`; không replay một output đã tồn
tại. Runner kiểm hai signed slot và NOR confirmed `B_LEFT=3`, boot/operation
marker khớp report rồi copy các disk thường, kiểm hash trước khi boot. Source
snapshot không bị ghi; hash tất cả disk gốc được đối chiếu cả khi guest lỗi.
Payload helper được pin lại, signed Root/Gateway giữ nguyên. Không đổi
schema hoặc migration, không tăng deadline hoặc nạp actor ngoài signed slot.

Scenario `confirmed-cold-health` kiểm bootloader tự tiêu thụ một lượt còn2,
chọn lại đúng target fork, chạy Root/Main health cho boot và operation mới.
Nó mở lại cùng `/state/cow-services`, giữ credential files hiện có và chỉ
ghi số file/kết quả so khớp, không xuất giá trị hoặc hash secret. Source
release phải observe record cũ ở revision5, registry bytes không đổi.
Đây là bước cold health/reopen; chưa thay kiểm ghi dữ liệu qua Manager và
Connector trước OTA, rollback hoặc chuỗi5job. CP1 native6guards đạt0,385s,
cú pháp ba helper đạt; không build C++/ASan/ARM mới cho Python-only change.
Fixture native trong tmpfs đã tự dọn khi sandbox thoát. Chưa có kết quả cold QEMU.

Cold r1 đã boot tự nhiên vào B, counter3→2, nhưng dừng trước Manager/Main:
readonly RAUC smoke trong signed root cũ cố định `boot_primary=rootfs.0`.
Đã sửa script lấy bootname primary từ native readonly handler (đọc NOR), map
theo layout QEMU A/rootfs.0 và B/rootfs.1; vẫn kiểm denied Mark, credential và
hash NOR trước/sau. Host cold runner còn kiểm độc lập JSON RAUC primary phải
là rootfs.1 trong scenario B confirmed. Chưa coi fix này là cold health pass.

Native6guards mới đạt0,378s, Python syntax và shell syntax trên bản LF đúng
như packaging đạt; không C++/ARM/sanitizer mới. Cần signed cohort riêng với
script mới, không sửa raw image cũ. Archive cold-r1 đã đối chiếu source không
đổi, state/image giống source và chỉ counter B giảm; archive đã SCP/SHA verify.
Clone lỗi đã dọn2.485.499.399B logical theo
[cleanup](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmed-cold/confirmed-cold-r1-cleanup.json),
giữ source positive. Signed primary cohort mới đang kiểm baseline trước cold r2.

Primary baseline mới đã qua startup3/install5/health+release và readback;
cold-r2 qua RAUC primary rootfs.1, denied Mark, NOR unchanged, actual Manager
target fork. Root chưa tạo Main: finalization hết native500ms sau journal I/O.
Đang tách read-only preparation (startup30s) khỏi native validation/publication
window tối đa500ms; Root/Gateway signing cohort tiếp theo cần image mới nếu
binary health owner đổi. Không tăng Main1000ms hoặc native freshness, không
replay cold-r2. Cold health/data-before-OTA/rollback/5jobs chưa nghiệm thu.

### Lịch sử chẩn đoán health trước checkpoint source release

Trace f03 đo original window1000ms: intent durable1044,672ms, unwind khi
prepare plan ở2394,450ms; không final grant. Bản tối ưu batch check/capture
và per-call logical read view đã đạt42 RootRecords +20 fixed-health native,
ARM Root targets. Immutable Root manifest mới
`da7ee54ddf59d41a26c92eb7760d1b9ce7fb8efed6e0faf5bae0bd7081348e53`;
native và ASan đã đạt62cases mỗi loại, ARM đạt. Signed cohort mới đã qua
startup3/install5 và natural bootB. Confirm vẫn negative, nhưng Root trace
giảm tới893,601ms, intent537,120ms/plan879,695ms, nằm trong original1000ms.
Trước final grant, native boot view cũ hết source_window500ms qua journal I/O;
chưa triển khai re-observation trong cùng original window. Không tăng500ms
freshness hoặc1000ms deadline. [Evidence](../../build/evidence/qemu-vmware-rl09-cow-startup/health-read-scope-r1-evidence.json)
đã thu, signed slots unchanged; không nhận scoped confirmation pass.
Các negative R2/R3 f03 đã archive/verify rồi dọn4.970.862.640B
logical; R1 giữ để kiểm recovery pending intent. Chi tiết lượt chạy và hạn
chế nằm ở phần trạng thái kiểm chứng bên dưới.

Reobservation đã triển khai trong Root manifest
`d5d4fb63c148d3f0ee1a22c22169450afd0a8f57b2b131a1604b87a0a7afa6a9`:
native32/ASan32, real Root requester1 và11contract cases đạt; ARM3actors đạt.
Window vẫn1000ms, observation freshness vẫn500ms, generic_count32 giữ nguyên.
Signed cohort d5 đã qua startup3/install5; health clone kết thúc negative.
Trace confirm22: final grant health936,307ms, receipt durable1330,710ms,
total1924,390ms/unwinding=false; Main chờ1000ms rồi fence/exit4. Không nhận
receipt riêng là health trọn luồng; giữ clone để readback/recovery.

### Regression đối chiếu reply muộn — 06/12/2026

ConfirmationChannelBackend đã giữ tối đa một request sau confirm timeout,
chỉ cho đối chiếu read-only; xác thực và bỏ reply cũ trước inspect mới.
Không đổi original grant deadline1000ms, native freshness500ms hoặc wire/schema.
Xem [contract transport](ota-boot-confirmation-channel.md).

VMware host kernel5.15 không có SO_PEERPIDFD: build native đạt nhưng9kernel
cases fail ngay ở constructor,6codec/endpoint cases đạt; không ghi native suite
pass. ARM updater và test target build đạt. Dùng lại kernel6.8.0-151-generic,
runtime ARM64 đã khóa và image ext4 readonly riêng,15unit +13process cases
đạt trên QEMU Cortex-A53/256MiB. Có delayed1800ms ACK so original1000ms,
fresh receipt, ACK-only giữ intent, không second confirm; malformed/foreign
reply, cancellation và clock faults vẫn fence. Kernel fixture này không có
NOR/install authority, không là boot A/B hoặc health RAUC evidence.

[Report](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmation-reconcile/report.json)
ghi QEMU exit0, root image unchanged; UART SHA
`dbd25d3700146468dd5db06a9548a4a8b2830d25e24bf892183c81a6e2e9621e`.
Updater mới đã được đóng gói với hashstrip
`29d9b4d6db7bc05f82f5175b99b8f1c1115469ba8e970f631f87f03a68747409`.
Gateway manifest8e651c90..., Root manifest3911904c... chỉ relocate paths;
Rootbinarybyte d5 và ba service khác giữ nguyên. Signed cohort riêng đã qua
startup3/install5. R1 bootBf4994afe-ce7d-4e73-9d10-62e559412a83 cóACK177/177,
Rootreceipt/last-good valid; source release bị broker disconnect trước gửi
command. Supervisor cũ gửiquit ngayRootterminal nên kết quảRoothealthy đó
chưa chứng minh Main đối chiếu receipt.

Gate mới đợi cả Root terminal và Core confirmed/journal3/reason12 cùng
operation/updaterPID trước quit/release. R2/R3 dừng trước release. Diagnostic
R3 chứng minh Core đã commit journal3, nhưng lần observe sau resume tạm
chuyển reason sang rate_limited9. Gate từ chối quá sớm đã được sửa: tiếp tục
chờ receipt_verified12, không nhận reason9 như receipt. Native30cases đạt
sau sửa. R4 đã qua health B, giữ Root/Gateway, original deadline1000ms và
freshness500ms. Main journal3/revision3/reason12, confirm_calls1, cùng
operation/updaterPID với Root; sau đó Root/services thoát0. Xem
[lifecycle Supervisor](ota-supervisor-process.md#main-đã-đối-chiếu-receipt-trước-khi-dừng-health-owner).
UART, readback và hash có trong [R1](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmation-reconcile-r1-evidence.json),
[R2](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmation-reconcile-r2-evidence.json)
và [R3](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmation-reconcile-r3-evidence.json).
Không patch signed raw/rearm/replay.
Full health source release, actual rollback/persistent stores và5jobs/quota/GC
vẫn mở.

[Checkpoint health B r4](../../build/evidence/qemu-vmware-rl09-cow-startup/confirmation-reconcile-r4-target-health-checkpoint.json)
được đối chiếu offline giữa Main report, Root intent/receipt/last-good và
sector NOR thật, signed slot hashes và factory fixture hashes. Cờ target
health true nhưng pipeline/source release/rollback/persistent service stores/
five jobs đều false. Full runner exit1 ở release: not_sent/error2/broker4,
registry4 và maintenance.release null. Đây là nghiệm thu riêng health B,
không là nghiệm thu toàn RL09. R1/r2/r3 đã archive/verify/dọn; giữ r4 và parent.

## Input và đóng gói

`build(settings)` là tool serial: tự đặt umask0077 trong toàn bộ đợt dựng
và khôi phục umask caller khi return/exception. Caller import không được
phụ thuộc umask CLI. Lượt signed-current reserve đã bị reader chặn vì
`rootfs.ext4` trong SquashFS có mode0664 khi caller umask0002; chữ ký đã
verify nhưng protected input chưa đạt. Giữ fixture lỗi làm evidence;
không hạ kiểm file protection hoặc thay candidate đã stage để ép retry.
Fixture `cow-protected-inputs-1796483156232` đã dựng dưới caller0002,
assertion khôi phục umask đạt; `unsquashfs -lls` xác nhận rootfs và manifest
mode0600. Startup/install/health phải có evidence riêng sau kiểm đóng gói.

`--settings FILE` nhận các metadata firmware, kernel/module package, sysroot,
fw_env/guard, RAUC host/target, gateway package v2, Root helper manifest,
factory helper, staging helper và signature reader. Các đường dẫn lấy từ
settings, không cài package vào hệ điều hành host. Artifact ARM64 và runtime
closure được đối chiếu SHA theo metadata. Reader offline dùng closure staging
đã giữ trong cache, không phụ thuộc đường dẫn scratch đã dọn.

Runner ký bốn release A0, B0, B1, A2 bằng khóa LAB tạm ngoài source. Version
RAUC phải khớp semantic version trong manifest sản phẩm. A0/B0 khởi tạo hai
slot. Candidate giữ riêng với slot đích. `factory_only: true` chỉ tạo hai
release đầu cho lượt chẩn đoán. Template RAUC/shell được ghi LF khi staging,
kể cả source chuyển từ checkout Windows có CRLF.

`gateway_clock_model` dùng cùng giá trị `wall` hoặc `instruction` với runner
OTA hiện có. Instruction mode truyền `-icount shift=0,sleep=off` cho QEMU.
`gateway_clock_sleep: true` bật sleep pacing để virtual idle không tiến nhanh
qua cửa sổ capture khi chờ I/O. Nó dùng để kiểm chức năng khi TCG chậm hơn target. Giữ deadline/freshness của
code và ghi `physical_timing_verified: false`; không dùng số đo của mode này
để nghiệm thu timing, hiệu năng hoặc board/HIL.

## Factory và quyền sở hữu

`sbk-edge-config-branch-factory-lab` chỉ chạy dưới UID/GID 21001 với marker
LAB. Helper dùng loader, FileConfigStore và ConfigBranchRegistry hiện tại
để cấp store/registry ban đầu. Nó không tạo boot authority. Guest cấp lock
`branches/owner.lock` trước strict existing open. Polling được provision một
lần bằng Manager thường dưới UID dịch vụ trước bootstrap COW, dùng một
profile meter của fixture. Chưa mở transport thiết bị trong bước này.

Root giữ install context, boot selection, installed references v2, archive,
candidate, metadata/record jobs và CA. Manager giữ legacy store, branch,
registry, polling store và IPC keyring của nó. Reference generation-zero nằm
ngoài raw slot và trỏ tới archive có chữ ký tương ứng. Trust v2 chọn component
root `/` của slot đang chạy, inactive mountpoint riêng và hai retained pools.
Manager tạo trust theo slot thực tế của từng boot: active luôn là `/`; chỉ
inactive dùng `/run/sbk/slots/<slot>`. Khi reserve job từ nguồn A, Root giữ
bản trust bất biến `A=/`, `B=/run/sbk/slots/slot-b` làm đầu vào reservation.
Sau reboot target B, health owner nhận bản trust postboot mới `B=/`,
`A=/run/sbk/slots/slot-a`; bản này được giữ bất biến cho health và source
release. Health probe kiểm riêng snapshot reservation, snapshot postboot và
runtime mountpoint của boot hiện tại. Init tạo mountpoint inactive rỗng,
root-owned, mode0755 trên `/run` tmpfs, cùng thiết bị với `/run`. Không gán
thư mục mount rỗng cho slot đang chạy vì Manager phải mở cấu hình/reference
của rootfs boot hiện tại.
Health owner nhận quyền xem inactive slot trước khi tạo các paired read-only
reader, để exclusive block claim được thực hiện trước khi reader giữ mount của
hai raw slot. Cả hai reader sau đó dùng cùng boot và cấu hình mountpoint đã
được xác minh.

Identity/credential fixture là dữ liệu LAB ngẫu nhiên, mỗi file 32 byte, mode
0600. Log chỉ ghi SHA-256. Không đưa private signing key vào guest. Trước
bootstrap COW, Manager dùng actual NOR, signature reader và signed executable
để cấp grant, hạ UID/GID về 21001 rồi mở store. Observer kiểm UID/GID và các
tập capabilities từ `/proc`; không thay issuer bằng grant fixture.

## Các lượt kiểm

`--startup-probe OUTPUT` chạy B rồi fallback A, sau đó cold boot A. Observer
yêu cầu ba UUID khác nhau, actual NOR/slot/root/serial, ba Manager COW startup
revision 1, cùng identity/credential SHA và raw slot hash không đổi. RAUC chỉ
đọc chờ status có đủ properties trước khi kiểm ACL/Mark denied. Check này
không cài candidate hoặc confirm health.

`--install-probe OUTPUT` yêu cầu startup report trước đó. Nó giữ snapshot
startup inputs, chuẩn bị payload job 1 rồi chạy một boot A có explicit
factory counters. Guest tạo canonical branch plan từ inventory factory và
gọi Supervisor `--config-cow-job`. Các phase đi qua Root reserve, Manager
source hold/prepare, signed inactive install, metadata/reference publication
và NOR activation. Candidate B1 có image hash riêng. Observer kiểm event theo
thứ tự, native receipt, full slot hash và identity/credential sau job.

Root và Manager dùng bản public key theo UID riêng như
[contract Supervisor](ota-supervisor-process.md). Root actor có membership
GID Manager để truy cập endpoint 0750. Không chuyển private key của Root
sang Manager. Inactive slot do từng Root actor mount trong namespace riêng.

`--retry-prewrite-probe OUTPUT` (alias cũ `--retry-reserve-probe`) chỉ cho
chạy lại khi UART cho thấy chưa xong hold và chưa đi tới phase sau. Nó giữ
nguyên plan, job, artifact, reservations và raw slot hashes; guest yêu cầu
context/selection/registry revision1 cùng NOR journal chưa dùng. Native
Root chỉ reopen reservation đúng scope còn nguyên chưa sử dụng. Không xóa
reservation để ép retry. Khi đã ghi hold phải dùng recovery phù hợp.

Xác minh signature/component có thể chậm hơn lifetime boot proof. Root
reservation/writer/release đo lại cùng boot UUID, slot/root/MTD và toàn sector
NOR sau xác minh; không hồi sinh proof cũ hoặc tăng lifetime. Broker opt-in
preflight tách thời gian xác minh khỏi deadline lease. Manager/Root mới phải
được đóng gói và ký cùng cohort trước nghiệm thu toàn luồng; payload actor
chẩn đoán được pin riêng không thay bằng chứng signed cohort.

`sbk-edge-config-branch-observer-lab` chỉ đọc SourceMaintenanceClient và
PreparedBranchClient qua hai principal. Helper yêu cầu Root, marker COW LAB,
policy được pin, plan canonical và hai key riêng; không có broker hay command
ghi. Event ghi error enum/stage cố định và revision, không ghi config/secret.
Scenario `inspect-prepared` mở Manager bằng boot authority thật, yêu cầu job1
đã prepared ở revision4 và giữ nguyên hash registry trước/sau. Lượt chẩn đoán
cold boot ghi log riêng, kiểm cả hai raw image hashes giữ nguyên. Helper nằm
ở payload có SHA pin; không nhận nó là signed application hoặc install proof.

Khi VM bị dừng trước checkpoint ext4, debugfs trực tiếp có thể đọc registry
cũ dù journal đã fsync. Khảo sát dùng bản sao image, chỉ replay journal trên
bản sao, kiểm source hash trước/sau rồi xóa scratch; không sửa image gốc để
ép recovery. Không in identity, credential hoặc private key trong khảo sát.

Scenario `resume-prepared-install` chỉ dùng cho job1 đã commit prepared tại
revision4, context/selection còn revision1 và NOR journal chưa có install
intent. Observer phải thực sự xác nhận held source và target receipt trước
khi gọi hai Root phase install/activation. Cả hai phase giữ nguyên job,
plan và reservations; không gửi lại prepare. Lượt chẩn đoán chạy trên clone
byte-identical của state/slot/NOR, rearm counter bằng U-Boot factory setup
trên clone và pin payload actors mới. Đây là fault-recovery LAB riêng, chưa
thay nghiệm thu signed cohort chứa đúng tất cả Root helpers, natural reboot,
health hoặc rollback. Original image hashes phải giữ nguyên sau lượt clone.

Installer COW dùng work window tối đa5s cho descriptor/metadata và truy vấn
Manager, sau đó capture lại cùng boot/NOR trong final window500ms. Grant lấy
deadline nhỏ nhất của final window, boot mới, hai observation IPC và retained
reader. Trước khi cấp grant phải kiểm cả hai observation còn sống, reader
còn nguyên và native boot chưa hết hạn. Tách work khỏi final proof tránh
tiêu hết500ms vì xác minh chậm; không kéo dài lifetime boot hoặc observation.

Device DTO của slot reader được lấy sau ELF/filesystem verification dưới
lifetime của pinned reader. Chỉ bind DTO đó vào native boot mới ở final
window; boot sample trước xác minh không được dùng cấp grant. Reobserve vẫn
so toàn bộ NOR và boot/device facts, sau đó kiểm reader và observation sống.

Retained file proof có lifetime500ms riêng, không dài bằng work window.
Installer warm-up hai IPC session trước, bỏ các observation warm-up, rồi
hash/verify lại cặp file để tạo proof mới. Grant vẫn cần hai observation mới.
Sau khi chính Job unmount inactive target, phép đo reader cũ chỉ là evidence
của transition đó. Job giữ ownership/mount namespace, yêu cầu target còn
unclaimed, signature fallback còn hợp lệ và hash/verify mới source files.
Preimage/readback của journal ràng buộc raw target trước/sau ghi. Không revive
proof file cũ hoặc dùng lifetime của phép đo cũ để cho phép ghi mới.

Sau clean RAUC receipt/readback và installer đã quiescent, publication mở
một phase verification riêng tối đa30s. Phase này kiểm lại pinned policy/
plan, cùng reserved record session và metadata reservation, rồi xác minh
archive/raw target/boot và commit reference. Nó không renew block-write
grant. Restart recovery đọc cùng durable receipt, đối chiếu raw pair thực,
đo lại boot sau full hash rồi hoàn tất pending reference mà không cài lại.

Activation hiện ràng buộc cùng boot với clean install receipt. Recovery sau
cold boot có thể hoàn tất reference từ receipt, nhưng thử activation trực
tiếp từ boot mới bị từ chối ở source/target scope. Không sửa boot identity
trong receipt để vượt gate. Chuỗi forward dùng phase publication riêng và
install/activation cùng boot; cross-boot activation cần contract riêng nếu
triển khai tiếp, không công bố đã có.

Activation đọc signed ELF note một lần trước boot capture, giữ slot-device
DTO cùng pinned pair trong lease. Recheck kiểm lại toàn bộ file identities,
mount và native boot/device binding; không parse lại ELF note ở mỗi callback
trong cửa sổ500ms. Deadline lease vẫn lấy min của pair, boot và admission.

Với preflight opt-in, broker được cấp sau các bước readback/reader I/O chậm,
ngay trước native admission. Gate hỗ trợ callback trusted sau metadata đã
commit: cấp một lease khác từ phép đo mới signed pair/boot, cùng binding,
reservation và broker còn sống. Sau đó truy vấn lại Manager. Không tăng
deadline operation/broker hoặc sửa proof cũ; không retry NOR. Caller cũ
không callback giữ nguyên contract. Nhãn bước tĩnh giữ đúng lỗi cuối.

R9 đo được expiry ở `final.native`: hai lượt vượt cửa sổ500ms lần lượt98/76ms.
Đợt sửa tiếp gom kiểm hai slot-device trong một cặp NOR/root measurement,
đo lease mới sau publication và chỉ requery đầy đủ gate một lần ngay trước
NOR grant. Các callback trung gian vẫn kiểm file identities, permit.live,
native preimage và journal; không bỏ source hold requery cuối. Chưa nhận
positive effect cho thay đổi này tới khi có UART/readback QEMU.

R10 đã hoàn tất gate (1408ms, permit còn162ms), nhưng expiry trước grant;
không có activation receipt. Bản kế tiếp phân biệt publication evidence với
grant: generic guard vẫn kiểm files/native preimage và ghi durable dispatch
witness; writer duy nhất vẫn chờ reply đầu tiên. Ngay sau preparation, Root
đo mới đầy đủ, đi qua idempotent metadata và final Manager requery cho đúng
binding rồi cấp grant duy nhất. Hai admission windows đều bị chặn bởi cùng
broker4s và NOR operation5s; proof cũ không trở lại hợp lệ. Chưa có effect
hoặc retry effect ở điểm đo mới. Lỗi trước reply để lại witness bảo thủ cho
recovery, không tự replay NOR.

Late native issuer chỉ nhận staging activation-receipt khi coordinator còn
giữ đúng concrete `DispatchReservation` đã published, chưa consumed. Journal
kiểm owner/inode/session, đúng generation/intent và nguyên marker bytes qua
API chỉ đọc; staging khác hoặc capacity không khớp vẫn từ chối. Chỉ serial
writer đang chờ reply đầu dùng bước này; restart recovery giữ observe-only.
Regression19 mapped/raw dispatch và hai host contract đã đạt native. ARM6
bước đạt; r12 đang kiểm effect, chưa nhận activation pass.

R12 dừng trước grant tại native recheck. Đợt tiếp gom bốn full record capture
thành một fresh `Journal::snapshot` ở mỗi recheck. Snapshot đã kiểm marker,
intent và inventory; ngay sau đó concrete resource đối chiếu đúng publisher
instance, owner/lease, session và inventory, không gọi callback/publication
ở giữa. Wrapper không có snapshot vẫn tự scan. Đây là observation dưới
serial Root owner, không là recovery no-grant proof. Resource của publisher
khác dù cùng session bị chặn.20 regression native +2 host contract và ARM6
bước đã đạt; r13 đang kiểm effect. Deadline giữ nguyên.

Scenario `target-health` (harness đang nối, chưa chạy): mở đúng target fork
qua actual COW Manager, provision riêng time/archive của composition và giữ
site/polling roots có sẵn. Supervisor chạy Runtime/Manager/Connector thật,
Root health owner policy6/cow_job với catalog3. Chỉ sau terminal native
confirmation và mọi process đã được reap mới chạy Root source release.
Một topology simulator hai bus được khai báo riêng; Runtime chỉ nhận các
binding ID có trong hardware một bus của fixture COW, thiếu bus thì reject.
Các hàm chuẩn bị inputs không tạo health proof hoặc default boot authority.

## Lịch sử các lượt kiểm trước checkpoint source release

Cohort `cow-writer-revision-1796483156232` với Root package73419620... đã
qua ba boot startup và toàn bộ năm phase cùng một bootA. Terminal revisions
là1/2/4/4/4, install/activation clean generation1, `recovered:false`, không
external execution actors. Reader/wire schema giữ nguyên: prepared record
không chứa registry revision; kết quả Root giữ revision từ maintenance query
đã kiểm trong cùng observe.23 regression native và hai host contract đạt,
ARM8 bước đạt. Đây là actual signed install/NOR activation; chưa target
boot/health, rollback hoặc job5. [Kết quả session đã kết thúc](../../build/evidence/qemu-vmware-rl09-cow-startup/writer-revision-checkpoint.json)
đã đối chiếu với full report/UART, source input và sealed manifest thu về
Windows tại `writer-revision/`. Archive chẩn đoán r1/r2 đã verify cùng SHA
trên hai máy rồi dọn4.970.870.302B logical; giữ activated cohort làm parent.
Health-r1 đã cold boot B từ clone byte-identical, chọn đúng branchd/storee/
epochf/generationa và native trial counter1→0; identity/credential giữ nguyên,
parent activated không đổi. [UART/lineage](../../build/evidence/qemu-vmware-rl09-cow-startup/target-health-r1/cold-serial.log).
Harness thiếu importsys nên dừng trước service health; đã sửa import và chạy
health-r2 từ fresh snapshot của cùng activated parent. Không nhận lỗi harness
là Root confirmation, không reset counter hoặc replay install trên r1.

Harness ghi `rl09_cow_harness_error` với loại exception và tối đa16 vị trí
file/function/line của code cố định trong payload/LAB. Không log message,
source line, locals hoặc argv; event được flush trước terminal failure để
host không mất vị trí lỗi khi dừng guest. R2 tiếp tục chọn đúng fork B nhưng
dừng trong composition trước confirmation; R3 đang thu vị trí lỗi bằng
diagnostic này. Không suy health hoặc chưa có tác động từ exit code.

R3 xác định `IndexError` tại `manager_polling_test.exercise`: helper flat
`/payload/manager_polling_test.py` không có `parents[2]`. Khi caller đã truyền
site/profiles cụ thể, không suy repo root từ vị trí helper; chỉ dùng đường
dẫn repo khi thực sự cần default fixture. R4 kiểm lại composition trên cùng
signed activated parent, không đổi Root apps hoặc contract health.

R4 dừng ở simulator RTU vì boot fixture chưa mount devpts. R5 mount devpts
riêng trong guest, đã qua khởi động composition và tới Root health owner;
owner từ chối `generation health boot lineage`. Script env-tools cũ ghi
`SBK_LAB_MARKER` bằng UUID mới trên mọi boot B, làm đổi stable NOR sau
activation. Root từ chối đúng; không bỏ qua marker trong digest hoặc nới
lineage. Boot script nay đọc environment thành công trước, chỉ ghi marker
cho factory B chưa có trial generation; khi key trial tồn tại thì giữ
nguyên NOR, kể cả giá trị trial không hợp lệ để reader xử lý fail-closed.
Không ghi environment vào log/file. Factory smoke giữ hành vi cũ.
Cohort `cow-marker-guard-1796483156232` ký lại toàn ảnh với init mới và
cùng Root package73419620..., chưa có kết quả mới cho health. Target report
chỉ đạt khi event env-tools xác nhận không ghi NOR sau activation.

Marker-guard đã qua lại đủ5 phase, nhưng health-r1 còn bị chặn bởi ba scratch
keys `sbk_selected`, `sbk_root`, `sbk_kernel_device` được legacy boot script
lưu trước load kernel. So NOR parent/clone chỉ khác counterB và ba key này,
tail giữ nguyên; marker đã không còn đổi. COW builder nay dùng
`paired_boot(..., transient_scratch=True)`. Profile này dùng Hush locals
`sbk_local_*` khác tên env legacy, vì env cùng tên ưu tiên hơn local theo
[U-Boot2025.10](https://docs.u-boot.org/en/v2025.10/usage/cmd/for.html).
Không xóa/sửa env legacy để ép proof khớp. Default boot script giữ nguyên.

Health-r3 dùng readonly boot artifact mới được đo SHA. Signed raw slots,
NOR và state giữ byte-identical với activated parent trước boot; lineage
ghi rõ boot artifact khác, không gọi toàn VM byte-identical hoặc power-cut.
Không cần cài lại signed slots. R2 dừng trước QEMU do gọi helper paired_boot
trên stage không có Image; đã dùng boot_script/uimage_script cho stage chỉ
có script, không tạo Image giả để vượt guard. Root health chưa có positive.

R3 giữ được ba legacy scratch keys nhưng thay boot artifact sau activation
làm `filesize` do U-Boot load-script lưu xuống env đổi; NOR chỉ khác counterB
và filesize. Giữ cùng boot artifact từ factory qua install/activation/reboot
là yêu cầu của profile này. Fixture `cow-transient-1796483156232` dùng các
signed A0/B0/B1/A2 cũ đã verify SHA, tạo factory state/NOR mới và dùng cố định
transient boot script từ đầu. Không ký/build lại apps hoặc reset job đã có;
đây là VM factory riêng, không là recovery của parent. Ba startup đã đạt,
đang kiểm full5 phase rồi exact clone (kể cả boot artifact) cho Root health.

Cow-transient đã qua full5 phase. Exact health-r1/r2 đã qua native NOR lineage
và tới Root/main inspect, nhưng main thoát2 với static error `update_lab_root`.
Diagnostic xác nhận /run còn0711 dù remount có mode0755; các parent khác0755,
journal21005:21005/0700. Đây là inode mode của mount ban đầu, không phải RAUC
đổi quyền. Setup LAB nay kiểm Root-owned dir có mode0711/0755 rồi chmod0755
rõ ràng trước services; COW init mới cũng chmod sau remount. Private journal
và key modes giữ0700/0600, không đổi DurableFiles hoặc authentication.
Health-r3 đã kết thúc lỗi; activated parent giữ nguyên SHA. Root/main đã
trao đổi được sau sửa /run, nhưng confirm bị chặn `fixed health operation
unavailable`. Preflight gọi kiểm capacity theo operation trước khi durable
intent tạo binding của operation. LAB Instance nay phân biệt `preflight`
và `prepared_grant`: cả hai vẫn kiểm requester/readers/native health trong
original window; kiểm completion slots theo exact operation ở prepared grant,
sau durable intent/plan và trước NOR permit. Journal vẫn từ chối operation
chưa bind hoặc terminal slots đã dùng; không đổi schema, TTL hay recovery.
Regression native kiểm denial không tạo binding và capacity chỉ hợp lệ sau
intent/plan. 19 fixed-health tests và 11 health-owner/effect contract cases
đã đạt; hai contract health phải chạy với real VM Root vì user namespace chỉ
map một UID không thể đổi sang65534. Dependency launcher của effect contract
được build trước khi chạy lại. ARM Root targets đã đạt; immutable package
manifest `f03a2496a1c35f0b8220a26b4803f2aef8f94d743986c34f40aefd6116d0fff0`.
Signed cohort grant-stage đã qua ba startup và đủ năm phase, rồi exact clone
boot B `88b458ed-dff1-47d8-afd6-9f5fadc02a16` đúng fork. First confirm sequence56
bị lỗi `scoped RAUC confirmation not complete`; Root send trả-1 và chưa có
receipt/last-good. Chưa xác định lỗi bên trong scoped writer; không suy lỗi
transport là nguyên nhân gốc. Offline readback replay ext4 trên copy cho thấy
health admission/intent v5/plan v1 đã durable, receipt/outcome/good vẫn zero.
NOR chỉ đổi B_LEFT1→0 bởi bootloader, tail giữ nguyên; chưa có health mutation
ở snapshot này. Giữ clone để kiểm recovery pending intent và fallback, không
replay confirmation. Parent hashes unchanged; scratch readback đã xóa.
[Evidence negative](../../build/evidence/qemu-vmware-rl09-cow-startup/health-grant-stage-r1-archive.json)
và [install mới](../../build/evidence/qemu-vmware-rl09-cow-startup/health-grant-stage/install-report.json)
đã thu về host. Bước tiếp theo lấy diagnostic timing hiện có của Root qua
Supervisor trước khi sửa thêm hoặc dựng lại binary. Chưa confirmation/release
pass. Ba transient
clones negative đã archive và verify SHA trước khi dọn7.456.508.788B logical;
[archive](../../build/evidence/qemu-vmware-rl09-cow-startup/transient-health-r1-r3-archive.json),
[cleanup](../../build/evidence/qemu-vmware-rl09-cow-startup/transient-health-r1-r3-cleanup.json).

Cohort protected-inputs đã qua B/A/coldA, reserve và hold. Sau khi Supervisor
dừng ở prepare, chỉ replay ext4 journal trên bản sao để khảo sát: registry
thực đã commit revision4/target prepared, NOR journal chỉ có owner.lock.
Giữ nguyên ảnh gốc. Scenario `resume-signed-prepared` kiểm lại exact plan,
prepared/hold, context/selection1 và chưa có intent, dùng Root actors trong
signed slot. Nó xác nhận prepare idempotent ở revision4 không đổi registry
rồi mới install/activate. Clone dùng cold boot, không gửi U-Boot rearm;
đây là tiếp tục từ checkpoint VM, không phải power-cut test hoặc luồng đủ
năm phase trong một boot. Chưa nhận resume/target health đạt.

R13 trên clone prepared đã đạt actual install/publication và NOR activation
cùng boot, receipt clean `recovered:false`, raw A0/B1 đúng hash và canonical
không đổi. Source identity/credential được giữ. Final admission còn164ms,
không kéo dài proof500ms. Trial contract hiện tại cấp đúng một lượt (`B_LEFT=1`),
boot target lần đầu còn0. R13 dùng external pinned LAB Root actors; chưa là
fully signed updated Root cohort, chưa target boot/health/rollback.
[Report/UART](../../build/evidence/qemu-vmware-rl09-cow-startup/activated-r13/resume-report.json).

Native20 dispatch cases và cùng20 ASan/UBSan đạt sau gom snapshot;24 activation
gate cases +ASan trước đó còn dùng được cho core không đổi. Default native
gateway composition đã chạy actual UID21001/21002/21003/21005, telemetry2.5kW,
catalog/time/archive; kết quả đó chỉ là file-backend health. Target runner
`--target-health-probe OUTPUT` chỉ chấp nhận verified signed install/activation,
counter trial1 và chưa từng cold boot. Nó cập nhật payload helpers có hash,
gọi cold boot không gửi lệnh U-Boot/rearm rồi chờ actual target health/release.
Chưa có positive target-health report; guard/handoff native đã đạt.

Boot smoke B → A → A trên VMware đã đạt với wall clock tại
[checkpoint bootstrap](../../build/evidence/qemu-vmware-rl09-bootstrap/boot-smoke/report.json).
Actual Manager đã qua boot issuer, hạ quyền và startup ba lần B → A → cold A
với instruction clock và sleep pacing. Chữ ký, reference v2, revision1,
identity/credential và raw slot hashes đều giữ đúng qua ba boot.
[Báo cáo và UART](../../build/evidence/qemu-vmware-rl09-cow-startup/startup-report.json).
Native CP0 của Manager process, installer contract, boot format và boot handler đã đạt.
Supervisor21 process cases và broker9 cases đạt; broker9 cũng đạt ASan/UBSan.
Nhóm branch/activation33 cases, gồm receipt default8, đạt native và ASan/UBSan.
Cohort preflight trước đó đã qua ba boot và Root hold revision2; prepared job thực tế
commit revision4. Observer mới xác nhận Source/Prepared IPC proof hợp lệ trên
clone sau sửa retention. Installer final admission mới đang kiểm trên QEMU;
native contract và ARM build tại checkpoint đó đã đạt. Lượt r5 đã ghi B1, clean receipt và
hash raw target khớp signed candidate; A0 giữ nguyên. Sau cold source boot,
Root recovery hoàn tất pending reference với effect_dispatches0 và giữ
receipt recovered:false. Lượt activation từ boot mới bị từ chối theo scope
hiện tại; đang kiểm forward cùng boot. Log/cohort tại
`build/evidence/qemu-vmware-rl09-cow-startup/` phân biệt các lượt này.
Full signed COW install/activation đã có ở cohort writer-revision nêu trên;
target health confirm, rollback và thu hồi qua quota chưa đạt. RL09 còn mở
tới khi có đầy đủ bằng chứng, gồm job5 theo kế hoạch.

Sau checkpoint lưu JSON/log/command/hash, xác minh QEMU đã dừng rồi dọn
image bỏ dở và khóa LAB không còn được tham chiếu. Giữ cache và artifact
 đang phục vụ bước tiếp theo. Hai bộ bootstrap bỏ dở đã được lưu evidence và
dọn theo [báo cáo](../../build/evidence/qemu-vmware-rl09-bootstrap/failed-cow-cleanup.json).

## Health owner và mount namespace cho QEMU LAB

Health policy rolling của RL09 có thể khai báo `mount_namespace: inherited-private-lab`. Supervisor fixture tạo một mount namespace private trước khi khởi chạy các service và health owner. Health owner kiểm tra mount namespace của nó trùng với parent rồi tái sử dụng namespace này; policy không có marker vẫn tạo namespace riêng như cũ. Cách này giữ process evidence do supervisor phát hành cùng namespace với native source, đồng thời inactive slot vẫn được claim/mount trước khi paired read-only reader mở hai raw slot.

Đã triển khai marker và đường đi inherited namespace trong fixture và helper. Cohort r5 chứng minh build ARM64, startup B→A→A, signed install và activation. Target health dừng ở native process source vì namespace của service supervisor chưa khớp health owner. R6 đi tiếp đến kiểm executable nhưng gửi ID `updater` sang signed release reader. Helper nay ánh xạ ID của service `updater` sang component `update-agent` của signed release. ID trong image manifest, ID trong signed release và schema giữ nguyên.

R7 chạy startup B→A→A, signed install và activation thành công, rồi cold boot B. Khâu bootstrap health window dừng tại kiểm tra Root record lease với thông báo `health window record owner changed`. Thông báo cũ gộp lỗi xác minh record, hết thời hạn và mất kết nối. Xem [report và SHA-256 r7](../../build/evidence/rl09-vmware-r7-20261207/summary.md). Kết quả áp dụng cho QEMU ARM64 instruction clock, 256 MiB và hai NIC.

Để giảm I/O dưới lease, phép đo retention nay dùng cùng cơ chế ghép kiểm chứng vùng trống của `RootJobRecordSession::check`. Mỗi record hoàn chỉnh vẫn được xác minh inode, bytes và envelope. Mỗi record trống vẫn được đọc và xác minh inode, toàn bộ vùng zero và extents đã cấp phát. Digest, deadline, kiểm đọc lại directory và broker guard giữ nguyên. Diagnostic của health owner phân biệt mã lỗi lưu trữ, lease bị thu hồi sau phép đo và broker mất kết nối. Chạy native regression cho batch chỉ đọc và lỗi khi bytes của slot trống thay đổi trước kiểm tra extents, sau đó incremental ARM64 và cohort mới qua startup, install, target health.

R8 đạt native 43/43, incremental ARM64 4/4, startup và signed install. Cold boot B qua xác minh record rồi dừng tại kiểm tra boot/device, signed pair hoặc policy. State đọc sau khi tắt guest có cả hai bank và head còn zero. [Evidence r8](../../build/evidence/rl09-vmware-r8-20261207/summary.md).

R9 đưa kiểm đọc lại metadata/activation lên trước bằng chứng native ngắn hạn trong khi vẫn giữ global journal lease. Lease bootstrap giữ nguyên hạn nhỏ nhất giữa operation, boot và signed pair, kiểm lại các điều kiện trước khi ghi và ở các điểm commit. Diagnostic tách mã lỗi boot/device, signed pair và policy. Native đạt 29/29, gồm ca lease hết hạn sau bank sync, head giữ nguyên. So dependency manifest của health helper cho thấy hai trong 210 tệp source/header lệch giữa native overlay và ARM64 r9. R10 dùng cùng hai header, đối chiếu toàn bộ source closure trước/sau khi build ARM64 và chỉ ký sau khi so khớp. [So sánh source r9](../../build/evidence/rl09-vmware-r9-20261207/repo-source-parity.json).

R10 đạt 210/210 source/header, ký đủ bốn bundle, startup và signed install/activation. Cold boot B ghi bank đầu nhưng chưa ghi staged head. Owner báo record/file `cancelled`. Bootstrap không có broker. Diagnostic r10 chưa ghi riêng các điều kiện stop, clock và session. [Evidence r10](../../build/evidence/rl09-vmware-r10-20261207/summary.md).

R11 phân loại journal và replay một lần dựa trên snapshot activation lấy dưới khóa Root. Tại mỗi điểm ghi, helper vẫn kiểm lại khóa, reader, metadata/reset, record binding, boot/device, signed pair và policy. Snapshot nguồn qua mỗi điểm phải có cùng bytes, digest/revision của rolling head và digest/generation/version của checkpoint lineage. So khớp đó cho phép dùng lại kết quả phân loại ban đầu. Log bootstrap chỉ ghi mỗi pha một dòng cùng thời hạn còn lại và trạng thái clock/stop/session. Schema, thời hạn bằng chứng và NOR effect giữ nguyên.

R11 đạt native 30/30, signed startup và install/activation. Target B ghi bank và staged head rồi hết hạn guest proof, với 202 ms sau kiểm source, 53 ms sau bank sync và −1 ms tại staged head. Deadline steady còn mở, stop chưa được yêu cầu và record session còn hợp lệ. Active head vẫn zero. [Bằng chứng r11](../../build/evidence/rl09-vmware-r11-20261207/summary.md) và [kế hoạch tách hai pha](rl09-health-bootstrap-commit-plan.md).

R12 đã commit bootstrap head khi fresh proof còn 239 ms. Main confirm sau đó ghi intent trong deadline gốc nhưng không hoàn thành plan/grant. Offline readback trên bản sao đã replay journal xác nhận head revision 3 chỉ có admission và intent. NOR còn B_LEFT0 và chưa có marker health. [Evidence r12](../../build/evidence/rl09-vmware-r12-20261207/summary.md). [Kế hoạch confirm đã duyệt](rl09-rolling-confirmation-deadline-plan.md) giữ original Main deadline và hai durable record riêng trước grant.

R13 triển khai tách kiểm staging và full authorization trên rolling foreground. Native 78/78 và ARM64 khớp 210 source/header. Startup, signed install/activation và bootstrap slot B đạt. Intent durable ở 451,683 ms và plan ở 848,190 ms, so với 732,477 ms cho intent ở r12. Confirm dừng sau reader check của prepared grant. Offline head revision 4 có intent và plan, chưa receipt hoặc last-good. NOR chưa có health marker. Chưa chạy cold reopen hoặc fallback vì target health chưa đạt. [Evidence r13](../../build/evidence/rl09-vmware-r13-20261207/summary.md). [Kế hoạch prepared grant](rl09-prepared-grant-read-plan.md).

R14 đã qua prepared grant với một send và một readback sau writer reap. Offline head revision 4 có exact intent/plan cùng boot và operation. NOR 256 KiB khớp toàn bộ expected after và marker, B còn 3 lượt. Deadline Main hết trước durable receipt và last-good. Target health/release chưa đạt, confirmed cold reopen và fallback chưa chạy. [Evidence r14](../../build/evidence/rl09-vmware-r14-20261207/summary.md). [Kế hoạch reconcile đã duyệt](rl09-post-effect-receipt-plan.md).

R15 đã xác minh exact receipt và last-good trong head revision 6, cùng intent/plan và NOR đã đổi đúng một lần. Main còn pending và chưa source release. R16 tách một durable commit mỗi inspect, đọc lại terminal từ trạng thái đã commit và đo guard deadline/source. [Evidence r15](../../build/evidence/rl09-vmware-r15-20261207/summary.md).

R16 đạt native 280/280 trên VMware, gồm ca hai lượt ghi receipt và last-good
riêng, sau đó đọc terminal với số lần sync bằng 0. ARM64 build đạt, source
closure Windows/native/ARM khớp 210/210. Signed startup B→A→A đạt và đã giữ
snapshot của journal/NOR sau khi guest dừng, kèm SHA-256 và report startup.
Signed install/activation đạt. Root ghi receipt, last-good trong hai inspect
và Main báo `receipt_verified`. Offline head rev6 và NOR khớp toàn bộ plan.
R16 dừng khi harness gọi `--inspect-config-window` sau confirm. Reader độc lập
nhận policy version 1, trong khi harness gửi version 2 của foreground. Registry
còn rev4 và chưa source release. R17 dựng policy read-only version 1 với exact
fields, vẫn giữ `mount_namespace` để dùng namespace LAB đang có. Foreground
version 2 vẫn mang requester identity. Không đổi helper binary hoặc journal.
Native r17 đạt 20/20, gồm kiểm lệnh và nội dung policy, từ chối field lạ/thiếu
trước khi gọi CLI và kiểm policy foreground giữ nguyên.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-r16-20261207/cp1-evidence.tar),
[startup và signed install](../../build/evidence/rl09-vmware-r16-20261207/r16-startup-install-evidence.tar),
[terminal r16](../../build/evidence/rl09-vmware-r16-20261207/summary.md).

R18 đạt signed install và rolling completion, nhưng bước đọc lại health
window dừng ở `supervised native process source`. Lệnh read-only v1 vẫn phải
đối chiếu process đang chạy và startup receipts. Lời gọi cũ diễn ra sau khi
Supervisor đã dừng service. Offline head rev6 chứa receipt/last-good và NOR
khớp toàn bộ plan. Registry vẫn rev4, source release chưa chạy.
[Bằng chứng r18](../../build/evidence/rl09-vmware-r18-20261207/r18-evidence.tar).

R19 thêm callback nội bộ cho LAB, sau khi health actor đã reap và Main receipt
đã được xác minh. Callback chạy trong phần budget còn lại của actor, tối đa
60 giây. Guard giữ nguyên yêu cầu exact boot/job/generation/slot/operation và
service còn sống trước/sau đọc lại. Kiểm thất bại dừng luồng trước source
release. Khi kiểm đạt, Supervisor tắt và chờ service sạch trước khi caller
có thể release. Các caller không truyền callback dùng đường hiện có. Native
runner 23/23, supervisor 34/34 trên VMware với `/run` riêng do Root sở hữu.
