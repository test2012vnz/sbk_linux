# Health capacity — signed QEMU integration

Ngày04/12/2026; [plan](ota-health-capacity-qemu-plan.md),
[native mode5](native-health-capacity.md). CP1 host/observer và ASan subset đã
đạt ở snapshot dưới; ARM/đóng gói đạt. R1 thất bại, R2 dùng package mới đã đạt
full5boot và audit quiescent như phần cuối; chưa COW/fallback/fault matrix.

Flag `--generation-lab --generation-health-capacity` chỉ dùng standard5boot,
không ghép fallback/preconfirm/fault fixtures. Default runner behavior giữ
nguyên. Marker riêng `/etc/sbk-health-capacity.json` được ghi vào từng signed
slot image, version1/LAB false production, bind SHA của actual staged Owner ELF.
Guest chọn config5 khi marker đầy đủ, đúng Owner và generation; JSON null/bool/
marker lỗi không fallback về4. Không thay default config hoặc bật COW authority.

Installer emit preallocation-ready ngay sau actual Bank::preallocate/check,
trước disarm; event gồm boot/gen/job/session quota/immutable ledger SHA. Native
health source emit digest của chính bank existing-only đã mở. Đây là diagnostic,
không là Parent authority; các native boot/image/health/readers/window gates
vẫn phải pass mới có grant/NOR effect.

Guest observer chỉ đọc protected files, không sửa capacity: owner/mode/nlink,
stable FD/name, bounded duplicate-key JSON; actual final manifest inode phải là
inode trong preallocation, ledger SHA và journal/install scope phải khớp. Binding
của current op phải đúng slot/manifest/intent; intent/plan/receipt/last-good phải
đúng các original IDs, outcome còn original reserved EOF0/extent. Emit metadata
evidence trong generation-step, không suy effect thành công từ inode presence.

Host verifier yêu cầu ready event trước disarm/install/activation, Source digest
khớp actual guest observation và previous ready event. Cold boot phải giữ cùng
immutable ledger/manifest inode/SHA, dùng session/op khác theo revision. Bộ
verifier không đánh dấu boot vào previous set trước khi mọi required evidence
qua. Actual C++ records/native effect vẫn được verifier generation cũ kiểm.

CP1 gồm targeted Python observer +affected default R actors/native contracts,
UID subset theo source/flags mới. CP2 gom ASan memory/parser subset, ARM Release
actors và5actual U-Boot boots/two signed installs/four native confirmations trên
QEMU256MiB/haiNIC WAN-LAN. Artifact/source/cache hashes và quiescent raw image/
journal audit sẽ ghi sau khi chạy. Chưa power-cut/HIL/board/full COW/fallback
matrix; global job/source/reset/readers/namespace/floor/cancellation còn mở.

## Checkpoint hiện tại

`build/evidence/qemu-health-capacity/native1/`:334/334 native39,647s sau4default
R targets incremental86,179s, install1/health-owner4 contracts0,220/0,675s;
Python observer45/45,1,041s.81source inputs unchanged trong runner; `uid1/`
256/256 UID/GID65534/groups rỗng38,989s/no skip/cùng ELF. Các tập là subset/
khác checkpoint, không cộng thành tổng số test độc lập.

Sau đó chỉ thêm isolated prepared launcher và2Python tests, `observer1/`
47/47 đạt0,970s;84inputs unchanged. Audit75native dependency inputs/cache và
4ELF vẫn đúng native1 nên reuse C++/UID, không build lại vì Python launcher.
Native artifact SHA trong native1/checkpoint.json/elf-notes.json; actual8compile
entries và cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
Fixture-only dispatch note, không native capability mới.

`asan1/` gom journal/dispatch/health/preinstall memory/lifetime: **241/241**
ASan/UBSan63,861s test time (runner64,165s), không skip/diagnostic. Incremental
target293,999s,37Ninja steps gồm dependencies từ lần sanitizer trước; không full
matrix.84checked inputs giữ nguyên, actual target compile flags có
`-fsanitize=address,undefined`; ASAN_OPTIONS detect_leaks=1:halt_on_error=1,
UBSAN_OPTIONS halt_on_error=1:print_stacktrace=1. ELF
ca55d42a3147f9ac71ed27ec8b4bc12f9a94bb9be71be628ed6dc9c494e5cc1a,
cache9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9.
C13.267.382.272→13.099.446.272B, floor3,75GiB/growth1,5GiB guard không dừng.
Không nhận source84subset là toàn source/dependency closure của repository.

Bước ARM snapshot rộng source roots, lưu exact previous9ARM actors
trên D rồi incremental build đúng9targets dùng trong image. Actual ABI/ELF/
flags/cache/source provenance ghi riêng; build pass không là boot pass.
Environment inspection lần1 phân loại nhầm lựa chọn `instruction` thành path;
environment2.json đã chỉ xét actual absolute paths và đủ tất cả dependencies,
giữ report1 để truy vết. PackageR7SHA33738792379dee4556debc406c4f9723659a4716a233acb4aeb7fe255b558a94.

## ARM và prepared cohort

`arm1/` terminal exit0 sau484,760s/63Ninja steps; **9/9 ELF AArch64** đúng ABI,
754source files rộng trong roots đã khai báo giữ SHA trước/sau build. Cache
4dbda332ab5f9c870c2d3b16fac49a6d8838e792a79ad8236153890ae6cd367d;
actual Release/development variant và compile commands đã lưu. Previous9ELFs
đã copy/verify sang `arm1/baseline/` trên D trước cache overwrite. C
13.081.722.880→13.072.261.120B; floor6GiB/growth1,5GiB không dừng.
Raw cache Owner b317fbdc9c90294120b0cee049bb38951b42d426c08eb6e87630f771a83d6d94,
installer b9bc970828a9347f0691615d8fbdd1d748ea67ed17e67ecaec24c2262aee4cc6,
trial77f33e56ec13a040a01ffbce47fc52f6cd12cdfd714e6d8caddd6d7208ad4800.
Staged/stripped ELF và signed image hashes là artifact riêng trong inputs.json.

`prepare1/` đạt53,858s, Source754/9ARM ELFs/package không đổi. Fresh output
`/var/tmp/sbk-edge-health-capacity-r1`, chỉ regular private images; không sửa
R9. Source seal: manifest2ee858a8297905d07a80a1ca939091e122a2c25f27db2c2e237b8c48de7b073a,
ZIP928a9ad079c734411dd699e34eb08c34983c6c826aaa1b90a916627574ba4abf,
inputs482c10af40d3f0b1698d98c366b04a8ec2ba814326da86dbf8a5b2b4c6eb1243.
Source ZIP/manifest/build-context và inputs đã copy về D. C
13.062.352.896→10.680.299.520B, floor6GiB/growth3GiB không dừng.

**Cohort R1 đã terminal thất bại**, chưa report pass: isolated prepared launcher từ source
tree đã seal, QEMU Cortex-A53/256MiB/2NIC và instruction clock. Instruction
mode chỉ functional evidence, không timing/throughput production. Runner giữ
floor6GiB/growth2GiB, timeout4800s; stop dùng SIGINT cho driver cleanup riêng
QEMU session, theo dõi owned descendants bằng PID+starttime và không nhận pass
nếu có forced cleanup/orphan. Raw images/NOR/journal giữ nguyên để audit sau
quiescence; chưa đọc filesystem đang bị VM ghi để nhận inode/durability pass.

Checkpoint `qemu1/checkpoint.json`: exit1 sau753,528s, seal unchanged, không
timeout/disk guard/forced cleanup/orphan. Step0/A và step1/B verified. Cold
step2/B native mode5 confirmation thành công (operation
cad0bae55246470f374b38a12f860ce4, boot13089f53-9ff0-492f-b370-3c5f58d2b0d4),
sau đó InstalledHealth.settled thất bại: Connector `time_ready=false` quá6s,
Manager time_valid vẫn healthy. Không có đủ5boot/report. Chưa đủ metadata
phân biệt clock sampling/transport/sequence; không gán root cause từ suy đoán.
R1 không resume, raw images/logs giữ nguyên; kết quả quiescent audit bên dưới.
Theo [kế hoạch recovery](ota-time-client-recovery-plan.md), mã diagnostic và
bounded recovery cần checkpoint mới/package mới/cohort R2 riêng; chưa chạy.

Quiescent audit tiếp theo: `build/evidence/time-client-recovery/r1-audit/`.
Không còn qemu-system hoặc writable FD tới raw images. Hash toàn bộ13regular
ext4/NOR trước/sau giữ nguyên. Raw journal có needs_recovery; chỉ copy sang D
và chạy e2fsck -E journal_only trên disposable copy (exit0), không sửa raw.
View sau journal replay xác nhận hai session generation1 revision1/2 có đúng
original binding/intent/plan/receipt/good inodes, manifest/preallocation hash
binding; outcome EOF0 còn allocation>=4096byte. Không suy clean raw filesystem
hoặc power-cut durability từ view đã replay.

Generation2 có disarm intent/receipt và install intent/receipt, outcome
installed, target_attempts0/source_attempts3, chưa có activation2 record.
Không chạy activation hoặc resume R1. Audit này bổ sung facts cho cohort
thất bại, không thay kết quả full five-boot chưa đạt.

## R2 với time consumer recovery — CP2 đạt

Sau [time recovery](connector-time-session-recovery.md), dùng package fresh
86e0cc7791444d8b2ece0410308d59f69e58ca4ca9a9fcce32eb08d1a9c6a8f4 và
source seal riêng (manifest2ab2fb25…/ZIP5fa61378…/inputs498cbbec…). Evidence
`build/evidence/time-client-recovery/qemu1/`, private cohort
`/var/tmp/sbk-edge-health-capacity-r2`. Không resume/đổi seal hoặc image R1.

Wrapper terminal exit0/1097,199s, actual driver report1087,671s:5U-Boot boots,
hai reciprocal signed installs,4native health confirmations/2cold confirmations,
preinstalled_health_capacity_verifiedtrue. RAM256MiB/haiWAN-LAN/instruction
clock. Config/polling/time-policy/archive/identity persistent pair giữ qua slot
theo report. Vượt cold B1/install+activate generation2 nơi R1 từng mất time_ready.
Không timeout/disk guard/forced cleanup/orphan; source seal và R1 raw hashes
giữ nguyên. C9.341.063.168→9.336.238.080B trong wrapper.

Audit terminal `time-client-recovery/r2-audit/`:13raw ext4/NOR hashes giữ nguyên,
không writer. Raw journal **không needs_recovery**, không tạo/replay bản sao.
Bốn session(generation1/2 ×revision1/2) đúng original binding/intent/plan/
receipt/good inode, final/preallocation manifest bindings, empty preallocated
outcome; generation2 activation receipt đã verify. Audit dùng exact pinned
R1 verifier chỉ đổi hai path, lưu executed source SHA
6476fbe3935a67bf84914378b700d54ab3c6745bb826dfe15c4c6265f2ac2112 và wrapper
hash trong checkpoint, không sửa verifier/evidence R1.

R2 không tái hiện lỗi R1; diagnostics R1 chưa đủ để kết luận root cause chắc
chắn. Controlled native tests chứng minh transient sample recovery/anti-replay,
QEMU chứng minh integrated normal sequence trên source đã seal. Report vẫn
production_admission/board/post_confirm_fallback/COW_migration/generation_retention/
power_cut_verifiedfalse; không dùng CP2 này thay các gate đó. RL09/P0 còn mở,
tiếp [global owner composition](ota-global-root-owner-composition-plan.md).
