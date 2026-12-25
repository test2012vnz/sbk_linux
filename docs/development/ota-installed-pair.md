# C4D2 — cặp release files và shared-storage assessment

Đã triển khai và kiểm CP1 theo [kế hoạch](ota-installed-pair-plan.md).
[Single-tree boundary](ota-protected-release-files.md) vẫn áp dụng.

## Ownership và capture

`verify_installed_pair(current_policy,current_signature,fallback_policy,fallback_signature,window)`
chỉ tạo private immutable `VerifiedInstalledPair` khi cả hai cây files khớp exact
authenticated component sets và protected records. Expected roles current/fallback
đúng thứ tự, record slot labels khác, protected root device/inode khác; hai record
trong cùng root hoặc symlink alias không là hai cây độc lập. Hai slot có cùng
release/bundle vẫn được phép nếu độc lập. Slot label chưa là boot attestation.

Private `VerifiedReleaseFiles::capture/recheck` dùng chung single và pair, giữ
root/record/intermediate-directory/leaf FDs, hash64KiB và signed input pins.
Pair hash tuần tự, chỉ finish freshness guards sau khi cả hai hoàn thành và được
recheck. Do đó hash cây thứ hai lâu hơn500ms không tự làm cây đầu hết hạn trước
publish. Deadline/cancel/clock/suspend/wall budget ban đầu vẫn giới hạn toàn capture;
không reset deadline hoặc tạo window mới để vượt chúng.

Freshness sau completion≤500ms và từng original deadline; `valid_until_ms` lấy
minimum hai views. Check cả hai và check lại current sau fallback; bất kỳ failure
làm cả pair fenced. File metadata vẫn được kiểm mỗi check, không rehash toàn bộ
payload hoặc renew TTL. Cùng serial owner, clock sống lâu hơn mọi views và refs
từ current()/fallback() chỉ sống khi pair owner còn giữ. Không thread/queue/cache
mới, file write/chmod/cleanup hoặc slot effect. Hash buffer vẫn một64KiB tại một
thời điểm; pair giữ nhiều nhất hai lần file/byte/path limits của single capture.

## Storage reader bridge

`assess_installed_storage(protected_policy,pair,signed_candidate,observed,startup,window)`
kiểm cả ba live inputs trước/sau `assess_storage_readers`. Required owners lấy
từ protected policy `data_owners`; caller không truyền subset để bỏ owner khó đọc.
Observed formats và startup requirements phải đến từ actual owner collector trong
target composition. Thiếu/sai owner hoặc writer floor không đủ vẫn unknown/
incompatible theo reader contract, không partial-compatible.

Result chỉ là metadata assessment ba phía: candidate/current/fallback signed
declarations với actual requirements được cung cấp. Nó chưa chứng minh provenance
hoặc freshness của plain observed/startup arguments, persisted startup bytes,
runtime PID/executable binding, build reader conformance, ABI/libc/CPU/memory/
rootfs/layout/boot capabilities hoặc maintenance/CAS/pins. Target assembler còn
phải thu/bind những nguồn này; API không tạo install permit, BackendObservation
admitted hoặc actual ReleaseTarget. Policy declarations không tự thành observed facts.

API additive; lỗi installation_pair append sau enum cũ, single capture giữ semantics,
không đổi schema/persistent bytes/IPC/proto/verifier protocol/dependency.

## Native signed LAB integration

`sbk-edge-installed-release-probe` chỉ thuộc BUILD_TESTING; JSON là composition
của LAB, không bootstrap production. Probe chỉ stage file trong root /var/tmp
cách ly, ba root staging riêng candidate/current/fallback cùng serial process,
mỗi root đúng một ready. Product staging giữ giới hạn một candidate; không đổi
install-owner contract để chạy fixture. Authority UID lấy geteuid, verify ba bundles bằng native
verifier hiện có rồi đọc protected current/fallback trees và platform policy.
Không nhận output probe JSON để tạo verified types.

`tools/ota/test-installed-release-pair.py` reuse pinned RAUC tool/reader cùng
sandbox, kiểm source lock và binary hashes, tạo CA/signer LAB tạm riêng trong
output root mới. Script dựng ba signed-verity MODEL bundles có release IDs khác
và component hashes từ bytes thực; không là bootable rootfs/image conformance.
Private LAB keys không lưu source/log/report. Phiên bản fixture requirements là
synthetic, không tự nhận owner IPC hoặc persisted-startup proof.

Chế độ `--manager-elf` thay bytes fixture của Manager bằng ELF cùng ABI với
host, strip symbol và ghi hash của bản build, bản đóng gói và bản bỏ reader
note. Probe kiểm PT_NOTE trên cả current và fallback sau khi chữ ký và installed
pair đã hợp lệ. Ca `signed-fallback-without-reader` ký lại MODEL cho fallback
đã bỏ note và yêu cầu probe trả `manager_reader` cùng trạng thái current có
reader, fallback thiếu reader. Ca này không đọc raw slot. `--squashfs-tools`
chọn thư mục chứa `mksquashfs` và `unsquashfs` cho LAB cách ly. Runner ghim
hash của `unsquashfs` khi verify và ghi hash của cả hai công cụ trong report.

Các case đã kiểm: positive actual crypto+files; current/fallback tamper, missing
file, wrong role/same slot, manifest/bundle binding mismatch, symlink root,
missing owner, unsupported stored format và untrusted CA. Output luôn
install_authority:false, target_assessment:unknown, requirements_fixture:true.

## Checkpoint CP1 native

[Verification r3](../../build/evidence/ota-c4d2-installed-pair/r3/verification.json)
khóa574 source inputs SHA1c1983b42c8b7f2c4cee983891edc401705932024a7c69d7afc2d5c20f6cbaa1,
sáu inputs đổi so C4D1. Group Debug build18,823s đạt; files38/39 đạt ở r1, sau đó
fixture helper thả/discard old staged artifact đúng single-candidate contract.
Chỉ build lại files/probe10,071s; case lỗi đạt0,321s, readers31 đạt0,674s. Product
library SHA không đổi,38 case r1 được dùng lại; **files39 + readers31 có evidence**.
Không báo70 case đều được chạy mới ở r3.

Signed integration r2 dừng trước probe vì MODEL nén thành squashfs4096bytes mà
RAUC yêu cầu lớn hơn4096. Chỉ thêm deterministic64KiB payload vào script MODEL,
không đổi C++ hoặc nới verification. R3 native-only **12/12 đạt2,541s**, không
rebuild/rerun C++ đã đạt; binaries/product library kiểm giữ nguyên trước/sau run.
RAUC tool/reader source pins và binary hashes được kiểm; CA/signer LAB mới ở
`/var/tmp/sbk-edge-installed-pair-c4d2-r3`, report không chứa key. Các snapshot/log
lỗi r1/r2 được giữ riêng; không xóa LAB cũ để giấu lỗi.

Jobs3213/56780 terminal exit1 do fixture;59855 terminal/reaped exit0, source
freeze nhả. Base commit7be91564e60e81596e955ad0841f7b60a1622ade, source/docs chưa
commit/push/CI. Không ASan/TSan/full Debug/Release/ARM/QEMU/HIL mới; matrix gom
target CP2, không gọi native MODEL pass là A/B/HIL hoặc guest256MiB.
Actual owner/startup/platform composition và U3D inactive install/trial/rollback
còn mở; C4C2 SIGCONT recovery chưa có root-cause fix.

## CP1 M6.2 trên Ubuntu VMware

Trên x86_64, RAUC 1.15.2 và native reader dùng đúng source lock. Signed MODEL
với Manager ELF qua 13 ca, gồm ca thiếu reader bị từ chối dù chữ ký và pair
đều hợp lệ. Runner mặc định qua 12 ca. Bộ release files qua 41 ca sau khi chạy
các binary có cùng SHA từ tmpfs với quyền chỉ cho owner ghi. Lần đầu verifier từ
chối fixture trong build tree VMware có quyền group-write. Check quyền của
verifier giữ nguyên. Cả hai lần có evidence riêng.

Mỗi lần chạy signed MODEL dùng CA/signer LAB trong tmpfs riêng. Khi sandbox kết
thúc, giữ báo cáo, log kiểm thử, snapshot nguồn và SHA. Evidence nằm trong
[`native-cow-signed-pair`](../../build/evidence/native-cow-signed-pair/), gồm
[13 ca có Manager](../../build/evidence/native-cow-signed-pair/attempt2/manager-pair.json),
[12 ca mặc định](../../build/evidence/native-cow-signed-pair/attempt2/baseline-pair.json)
và [manifest](../../build/evidence/native-cow-signed-pair/attempt2/reports.sha256).
Nghiệm thu image boot được, raw slot, NOR và HIL còn mở.

## CP1 M6.2 đọc lại ext4 từ bundle đã ký

`--ext4-rootfs` dùng cùng ELF Manager với `--manager-elf`. Runner tạo bốn tệp
ext4 32 MiB bằng `mke2fs`, ký verity bundle bằng RAUC, rồi trích `rootfs.img`
từ từng bundle. Runner đối chiếu kích thước và SHA của image đọc lại, chạy
`e2fsck -fn`, lấy các file `/bin` bằng `debugfs` và kiểm image không bị đổi.
Probe nhận bytes đọc từ image, xác minh chữ ký của cùng bundle và đối chiếu SHA
của các component. Chỉ probe LAB có giới hạn staging riêng cho fixture lớn.
Các chế độ cũ giữ giới hạn staging 1 MiB. Artifact chỉ chứa filesystem và các
fixture component. Các phép kiểm chạy trên tệp thường, không mount hoặc boot.

Ubuntu VMware x86_64 với RAUC 1.15.2 và e2fsprogs 1.47.0 chạy được **13 ca
ext4**, gồm fallback ký hợp lệ, contents khớp nhưng thiếu reader note. Cùng
probe chạy lại **13 ca Manager MODEL** và **12 ca MODEL mặc định** đều đạt.
[Report ext4](../../build/evidence/native-cow-signed-ext4/attempt1/ext4-pair.json)
ghi SHA cho bốn image và các file đọc lại. Image và key LAB được dọn cùng
tmpfs. Phép đo detached root inode 2, cặp raw slot/NOR và boot ARM64 còn mở.

## CP1 M6.2 kiểm cặp ARM64 từ bundle đã ký

Ngày 05/12/2026, VMware tạo bốn image ext4 256 MiB từ cùng build gateway
ARM64 đã đo. Image chứa kernel, bốn service, Python LAB, các helper Root,
RAUC và D-Bus. Runner tạo manifest release riêng cho current, fallback,
candidate và fallback bỏ reader note. Hash của bốn service trong manifest
được tính trên bytes đóng vào từng image, cùng manifest integrity của kernel
và metadata Root reader. Đây là bộ rootfs LAB trước bước provision boot.

RAUC verity ký từng image thành bundle 48.629.580 byte. Runner trích đúng
image từ bundle, đối chiếu SHA, chạy `e2fsck -fn` và đọc kernel, executable,
metadata bằng `debugfs`. Probe native xác minh cả ba chữ ký trong mỗi ca và
đối chiếu installed file bytes do runner đọc lại từ image. Ca dương có
reader ở current/fallback. Ca âm xác minh chữ ký và installed pair thành
công rồi từ chối fallback tại `manager_reader`. Đọc lại PT_NOTE của Trial
dispatch-v2 và Health fixed-health v3 cũng đạt trên ARM64 ELF đã đóng gói.

Lần đầu dùng giới hạn staging 32 MiB của fixture nhỏ nên dừng trước probe.
Lần đạt dùng bản probe LAB tạm 64 MiB. Repo giữ source xác minh thực tế và
evidence giữ bản diff tạo probe. Private key, raw image và bundle âm đã dọn
cùng tmpfs. Giữ ba bundle và CA công khai trong
`~/work/sbk-arm64-signed-images/r3/artifacts` trên VM. CA và leaf có thời hạn
LAB ngắn, khi cần chạy lại sau thời hạn thì tạo bộ chữ ký mới.
[Report](../../build/evidence/native-arm64-signed-images/attempt3/report.json)
và [manifest](../../build/evidence/native-arm64-signed-images/attempt3/reports.sha256).

Owner/startup requirements vẫn lấy từ fixture. Chứng minh attached slot,
authority trước khi publish, boot/NOR và rollover thực tế còn mở.

## CP1 M6.2 provision trust trước boot

Reader RAUC ARM64 link với `librauc.a` 1.15.2 đã khóa và cùng source bridge đã
kiểm trên host. Bộ verifier đóng gói reader, sandbox và `unsquashfs` cùng
runtime closure. Hai gói `squashfs-tools` và `liblzo2` ARM64 khớp chỉ mục APT
đã ký. Kiểm SHA, ABI AArch64 và GNU symbol-version trên từng ELF.

Trong namespace native UID 0 với CapEff 0, `sbk-edge-provision.py` tạo metadata
và archive paths. Provisioner có giới hạn input 1 MiB và mode dữ liệu; runner
đặt bản ELF bằng bước copy riêng đối chiếu SHA từ manifest đã ký. Hai lần
provision giữ cùng deployment identity. Probe staging nhập các bundle đã ký
vào thư mục riêng cho Manager A, Manager B và Root. Manager native nạp từng
trust policy, kiểm chữ ký và exact installed files, sau đó dừng ở
`manager_branch_actual_boot` khi thiếu NOR. Đổi `bundle_sha256` trong record
bị từ chối sớm tại `manager_branch_release_files`. Cả các lần kiểm đều chưa
mở service/store. Record context generation 0 là fixture được provision.

Thử chèn reference vào bản sao của image cài đặt. `debugfs` đọc lại đúng record
và `e2fsck -fn` đạt, nhưng SHA toàn ext4 đã đổi. Phase raw slot đang ràng buộc
đúng SHA của image đã ký. Publication của installed reference cần một nơi
lưu độc lập với raw slot. Các bước trên chạy trên regular files và hoàn tất
dọn scratch. Bộ verifier ARM64 giữ ở `~/work/sbk-arm64-rauc-offline/arm64-release-reader`
trên VM. [Evidence](../../build/evidence/native-arm64-cow-provisioning/attempt2/report.json).

## Installed trust và reference v2

`installed-trust` v2 khai báo đúng hai slot vật lý. Mỗi slot có
`component_root`, `record_root` và `retained_stage_root`. Hai slot có thể chia
sẻ `record_root`. `installed-release` v2 ghi slot, manifest, bundle và các
component cùng `install_generation`, `install_operation_id`, `job_id`,
`archive_job` và `bundle_bytes`. Generation `0` dùng hai ID cài đặt `null`.
Generation dương yêu cầu cả hai ID. Vai trò current/fallback được cấp bởi
caller và không nằm trong JSON v2. JSON v1 và v2 dùng schema riêng, cùng giới
hạn 16 KiB. V1 giữ layout và cách kiểm role hiện có.

`verify_release_files` nhận policy v2 từ caller có binding riêng cho slot,
manifest và lineage. Verifier pin record và cây component độc lập, kiểm mount
ID trong mỗi cây, rồi đối chiếu record với signed release và exact staged
artifact identity. Lần kiểm cuối xác nhận lại cả hai root. Việc đổi root hoặc
record làm proof hiện tại mất hiệu lực. `verify_installed_pair` đối chiếu
device/inode của cây executable và yêu cầu hai slot khác nhau. Khi slot được
đo từ NOR, kiểm ext4 read-only, inode 2 và mount ID vẫn dùng cây executable.

CP1 ngày 05/12/2026 dùng Ubuntu VMware và `linux-debug`. **90/90 ca đạt**
gồm 11 deployment catalog, 23 storage source, 45 release files và 11 Manager
bootstrap. Ca v2 đảo role với cùng hai SHA record, từ chối sai slot/manifest/
lineage, sai archive, sai version, symlink và thay root đang pin. Fixture ELF
ban đầu bị chặn vì group-write. Lượt đạt dùng bản sao khớp byte với quyền
owner-only. Bootstrap UID 0 cần `CAP_SETUID` và `CAP_SETGID` để kiểm việc hạ
quyền. Đã dọn scratch. Luồng chọn archive v2 của Manager, writer Root và
signed boot còn mở tại checkpoint reader. [Báo cáo](../../build/evidence/native-installed-slot-v2-reader/report.json).

### Chọn archive v2 khi Manager khởi động

Manager v2 lấy slot từ NOR, tìm manifest và lineage trong committed install
context đã pin. Resolver chọn tên `<slot>-g<generation>-<manifest>.json` dưới
`record_root` của slot và mở archive từ thư mục cùng tên cơ sở dưới
`retained_stage_root`. Bundle đọc từ staging theo đúng job, SHA và độ dài
trong record. Verifier cuối kiểm lại cả SHA của chính record để chặn việc thay
JSON giữa bước chọn archive và bước đọc component. Khi giao store, Manager
đọc lại install context, đối chiếu lineage và kiểm slot device với NOR, rồi
hạ quyền. Manager v1 giữ trình tự hiện hành. Entry `installed-catalog` cũ
yêu cầu trust v1 vì dùng policy current/fallback cố định.

CP1 ngày 05/12/2026 đạt **81/81** gồm 46 release files, 24 storage source và
11 Manager bootstrap. Bổ sung ca xác minh cùng archive theo cả hai vai trò,
từ chối sai generation/job/slot và thay bytes record trong lúc resolve.
Chưa có boot ARM64 dương hoặc Root publish record v2.
[Báo cáo](../../build/evidence/native-installed-slot-v2-manager/report.json).

### Root reader và signed pair v2

Root chọn cặp đã được giữ theo boot slot và committed install context trước
cài. Activation v2 chọn target qua cùng Root job và clean install receipt.
Branch writer nhận archive current sau khi Manager đã nhả lock staging. Khi
release dùng bundle được giữ, Root đối chiếu lại identity của candidate.
Mỗi Manager ELF v2 có note reader mới bên cạnh note registry/boot legacy;
đường COW v2 yêu cầu cả hai note trong đúng ELF đã xác minh.

CP1 VMware đạt 46 release files, 2 ca ELF note và 44 lệnh host-refusal.
Runner `tools/ota/test-installed-release-pair.py --installed-slot-v2` với
Manager ELF thật và `--ext4-rootfs` đạt 5 ca. Cặp dương đảo vai trò và giữ
nguyên hai SHA record. Các ca âm từ chối manifest hoặc bundle sai, cây
component bị redirect và fallback thiếu reader. SHA của raw ext4 đọc lại
vẫn khớp sau khi tạo record ngoài image. Fixture và khóa LAB đã dọn.
[Báo cáo](../../build/evidence/native-installed-slot-v2-root-reader/tests/signed-pair.json).

### Root publication và recovery v2

Root installer v2 mở cặp retained trước effect. Root dùng mapping component
của slot nguồn và đối chiếu tập ID với candidate manifest đã xác minh. V2
yêu cầu `record_root` và `retained_stage_root` đã provision quyền `0700`,
UID 0 và có `owner.lock`. Cây component dùng mount của slot, còn các root
state dùng filesystem có thể ghi. Root giữ bundle candidate ở staging theo
slot/release và ghi draft `<slot>-g<generation>-<manifest>.json.pending`.
Draft chỉ có tên đó sau khi file đã sync. Retry bỏ file `.tmp` chưa publish
trong đúng root đã khóa và dùng lại draft khớp byte. Mỗi slot giữ tối đa hai
generation trong LAB hiện tại, tính cả bản factory hoặc bản đang chuẩn bị.
Hết lượt giữ thì dừng trước raw effect. Thu hồi lịch sử theo rollover/GC là
phạm vi tiếp theo.

Sau khi installer đã quiesce và journal ghi clean receipt từ full raw
readback, Root xác minh lại bundle từ staging retained, đọc record đang pin
và so component với signed manifest. Root yêu cầu reader v2 và kiểm inode 2,
ext4 read-only, mount ID, device slot đích và boot slot nguồn từ NOR.
Publication đổi tên nguyên tử rồi sync directory. Recovery dùng cùng trust,
cùng owner và readback để hoàn tất publication trên clean receipt đã lưu.
Receipt mới dựng trong recovery, raw target `partial` hoặc `unchanged`, và
thiếu proof đúng device đều giữ activation gate đóng.

CP1 ngày 05/12/2026 đạt 47 ca release files, 17 ca Supervisor dùng actor mô
phỏng và hai host-contract tests với 44 lượt từ chối ngoài LAB. Fixture file
thực kiểm khôi phục draft bị ngắt, staging retained bền qua reopen và fail
closed trước publication khi thiếu NOR. Positive publication trên raw target,
signed boot A/B và rollback ARM64 còn mở.
[Báo cáo](../../build/evidence/native-installed-slot-v2-publication/report.json).

### Signed pair ARM64 v2 ngoại tuyến

Trên VMware ngày 05/12/2026, bốn raw image ext4 LAB 256 MiB được xây từ
package ARM64 v2 và ký RAUC verity. Đọc lại kernel, application BOM, bytes
các component và note từ raw ext4 đã ký. Probe x86_64 xác minh chữ ký,
record v2 ở state root rời và file ARM64 của cả hai slot. Đảo vai trò cho
cùng cặp record đạt; SHA của bốn raw image vẫn khớp sau khi kiểm. Bundle âm
chỉ bỏ note installed-slot khỏi fallback. Chữ ký, cặp file và note legacy
đạt, gate reader v2 từ chối đúng slot fallback.

Hai factory reference generation 0 dùng slot vật lý, manifest SHA và bundle
identity của chính lần ký. Log và factory records ở workspace; ba bundle
LAB cùng CA công khai ở `~/work/sbk-arm64-signed-images/installed-v2/artifacts`
trên VM. Khóa ký, bản ext4 tạm và bundle âm đã dọn. Artefact phục vụ nghiệm
thu LAB trên target ARM64, với publication/NOR, signed boot và rollback còn
mở. [Báo cáo](../../build/evidence/native-arm64-installed-v2-signed/report.json),
[checksum artefact giữ lại](../../build/evidence/native-arm64-installed-v2-signed/retained-vm-artifacts.json).

### ASan/UBSan trên snapshot v2

Ubuntu VMware chạy `linux-asan` cho ba target deployment catalog, storage
source và release files. **82 ca khác nhau đạt**, không có diagnostic ASan
hay UBSan. Manager ELF ASan nguyên bản 425.227.936 byte, còn 290.534.968 byte
sau strip debug, đều vượt giới hạn fixture 256 MiB. Hai ca verifier phụ
thuộc ELF đạt khi đọc bản Debug 160.404.016 byte với hai section note
capability đã đối chiếu trùng byte với ASan ELF. Tệp fixture là input đọc
cho verifier; ba test executable đều liên kết ASan và UBSan.
[Báo cáo](../../build/evidence/native-installed-slot-v2-asan/report.json).

### Provision generation 0 từ bundle ARM64 v2

Lượt kiểm ngày 05/12/2026 dùng `sbk-edge-provision.py` trên state root tạm
`0755` trong user namespace UID 0. Hai record factory đặt ở record root
riêng; mỗi bundle được nhập bằng native `ArtifactStaging` dưới đúng tên
`<slot>-g0-<manifest>` của retained stage. Executable đọc từ image ext4 đã ký
và kiểm hash với manifest. Chạy lại provisioner giữ nguyên identity.

Resolver native dùng install context và trust đã pin để mở lại, tái xác minh
hai bundle, kiểm ELF note thật và đảo role với cùng hai SHA record. Sau khi
nhập candidate riêng và khởi động lại resolver, cặp slot vẫn có đúng archive
identity. Generation sai bị từ chối và SHA hai raw image giữ nguyên. Manager
native nhận trust v2, dừng tại `manager_branch_actual_boot` khi VM thiếu NOR,
trước khi mở IPC hoặc store. Cây provision và rootfs tạm đã dọn. Publication
dương, activation, boot A/B và rollback vẫn cần target ARM64.
[Báo cáo](../../build/evidence/native-arm64-installed-v2-factory/report.json).

### Kiểm commit và recovery v2 khi ghi state lỗi

File commit chạy dưới lock của record root sau khi Root xác minh release,
receipt và NOR. Trước rename, commit đọc lại draft và đối chiếu đúng bytes
đã xác minh. Khi đã có record cuối, commit chỉ tiếp tục nếu bytes khớp.
Deadline lấy giới hạn nhỏ nhất của operation, boot proof và release proof.
Retry sau mất ACK không tự tạo proof và không ghi lại inode.

Native fault injection trên VMware đạt 50 ca trong release files, gồm các
tình huống rename đã thực hiện rồi mất ACK, sync thư mục lỗi, draft bị thay,
record hiện hữu khác bytes và proof hết hạn sau khi đọc draft. Mở lại sau
rename hoặc sync lỗi xác nhận đúng inode, sync lại thư mục và không rename.
Giới hạn retained chặn generation tiếp theo trước khi có draft hoặc staging
mới. Bốn ca trực tiếp đạt ASan/UBSan. Publication dương qua NOR và rollback
ARM64 vẫn cần target.
[Báo cáo Debug](../../build/evidence/native-installed-slot-v2-recovery-cuts/report.json).

Cross-build incremental thay hai ELF ARM64 của Root installer/trial. Gói
gateway được dùng lại sau khi đối chiếu SHA của bốn service và ba simulator.
Các SHA installer/trial khớp khi đọc lại từ cả bốn raw image đã ký. Probe
native kiểm cặp v2, đảo role với cùng record, giữ SHA raw và từ chối fallback
chỉ thiếu note v2. Lượt đầu bị chặn tại parser vì release ID fixture âm dài
67 ký tự. Lượt đạt dùng ID trong giới hạn 64 và đi tới gate reader v2.

Generation 0 của bản ký mới đã được provision lại trên VM. Sau khi thêm
candidate, resolver mở đúng hai archive retained và Manager dừng tại gate
NOR. Artefact LAB giữ tại
`~/work/sbk-arm64-signed-images/installed-v2-cuts-r2/artifacts`; khóa ký,
raw image tạm và bundle của lượt bỏ dở đã dọn. Nghiệm thu phần cứng cần
profile và image phù hợp target.
[Signed pair](../../build/evidence/native-arm64-installed-v2-recovery-signed/report.json),
[provision](../../build/evidence/native-arm64-installed-v2-recovery-factory/report.json).

### Kiểm bind mount của cây executable

Ubuntu VMware chạy 6 ca installed-slot bằng `linux-debug`. Ca bind mount
dùng thư mục tạm trong mount namespace riêng với `CAP_SYS_ADMIN` của user
namespace. Bind lại `bin` lên chính nó giữ nguyên bytes nhưng làm capture
v2 bị từ chối vì mount ID khác. Proof đã cấp mất hiệu lực và vẫn bị fence
sau khi gỡ mount. Bind toàn bộ cây slot A lên đường dẫn slot B bị từ chối
vì hai cây cùng device/inode. Không có thiết bị raw trong lượt kiểm này.
[Báo cáo](../../build/evidence/native-installed-slot-v2-mount-binding/report.json).

### Vòng đời mount của inactive slot

Rà soát lab v2 xác nhận installer giữ cặp reader khi khởi động RAUC service
trong mount namespace riêng. Pinned RAUC kiểm mount của slot đích trước khi
cài. Phép kiểm bind mount trên Ubuntu VMware đạt **5/5 điều kiện**, gồm unmount
bị chặn khi file còn mở, namespace con giữ mount sau khi phía cha unmount,
service mô phỏng được tạo sau unmount thấy đường dẫn trống và view được mở
lại đọc fixture mới. Phép kiểm dùng thư mục tạm và dọn fixture khi kết thúc.
[Bằng chứng native](../../build/evidence/native-installed-slot-v2-mount-lifecycle/report.json).

RAUC 1.15.2 chạy native trên Ubuntu VMware với signed verity bundle, config
`bootloader=noop` và hai backing file ext4. Khi namespace con kế thừa mount
đích, RAUC trả `Destination device already mounted` dù phía cha đã unmount.
SHA của cả hai file giữ nguyên. Sau khi tạo namespace mới từ phía đã
unmount, RAUC cài thành công và full SHA-256 của file đích 256 MiB trùng
manifest đã ký. File nguồn giữ nguyên. Mount mới `ro,noload,nodev,nosuid,noexec`
đọc được executable Manager đúng SHA. Fixture mount file qua loop và khai
báo backing file trong config, phù hợp với cách RAUC nhận diện loop mount.
[Báo cáo RAUC](../../build/evidence/native-installed-slot-v2-rauc-filebacked/report.json).

Trên loop device của ảnh ext4 tạm, `O_RDONLY | O_EXCL` và
`O_WRONLY | O_EXCL` cùng trả `EBUSY` khi mount chỉ tồn tại trong namespace
khác hoặc còn root descriptor của detached mount. `mountinfo` ở namespace
chạy probe không liệt kê hai mount đó. Sau unmount hoặc đóng root descriptor,
cả hai phép open thành công. Probe mở và đóng descriptor, giữ nguyên SHA ảnh.
Pinned RAUC dùng `O_WRONLY | O_EXCL` cho đường ghi ext4. Một fd đọc thường
vẫn cùng tồn tại với exclusive open, nên Root vẫn cần quản lý owner và quyền
truy cập block device riêng.
[Báo cáo claim](../../build/evidence/native-installed-slot-v2-block-holder/report.json).

Root LAB v2 tạo mount namespace riêng cho các phase cần cặp slot. `component_root`
của inactive slot cần là thư mục trống do Root sở hữu và được tạo khi provision.
`component_root` của slot đang boot cần trỏ tới root ext4 chỉ đọc đã được đo.
Tiến trình đọc phiên bản trust để quyết định có tạo namespace, đối chiếu byte
của cấu hình qua bước chuyển, rồi mới pin các input dùng cho gate. Proof tạo
trong namespace trước đó hết hiệu lực khi chuyển. Mỗi tiến trình v2 dùng cùng
namespace để gắn và gỡ view, gồm cả mở lại slot sau cài và publication.
Mount v2 kiểm thiết bị theo boot/NOR, xác minh path không symlink, từ chối đích
đã mount và gắn ext4 với `ro,noload,nodev,nosuid,noexec`. Mode v1 tiếp tục dùng
layout record/component hiện hành. [Helper](../../tests/lab/rauc_config_slot_mount.hpp).

Installer lưu hạn proof của fallback và giữ riêng proof của current. Sau khi
disable inactive slot, installer thả descriptor của fallback, unmount thường
và kiểm `O_RDONLY | O_EXCL` trước khi khởi động RAUC. Preflight kiểm lại
lineage, boot, Manager hold và raw preimage trước khi dùng journal để dispatch.
RAUC mở thiết bị bằng exclusive writer của nó. Khi install có clean receipt
và full raw readback, publication tạo view mới rồi xác minh lại executable,
slot và boot trước khi publish reference. [Installer](../../tests/lab/rauc_config_install.hpp),
[publication](../../tests/lab/rauc_config_installed_reference.hpp).

Supervisor chạy cài, recovery và activation ở các process riêng. Recovery đọc
lại SHA của hai raw slot và gọi cùng publisher với clean receipt đã lưu.
Activation chọn reference theo slot/generation và tự mở view mới cho cặp,
sau đó kiểm lại proof trước khi cấp quyền boot. Trường hợp mount sai thiết bị,
mount bận, receipt thiếu hoặc dữ liệu sai giữ gate đóng.
[Recovery](../../tests/lab/rauc_config_generation_recovery.hpp#L173),
[activation](../../tests/lab/rauc_config_activation_launch.hpp#L61).

Native Debug trên Ubuntu VMware đạt 52 ca release files, 23 ca journal và
host install contract, 4 ca activation và 17 ca Supervisor với actor mô phỏng.
Ca ext4 loop chạy trực tiếp helper đã kiểm target bận, sai device, unmount,
mount mới, marker và SHA toàn ảnh không đổi. Hai suite cần ngữ cảnh root
đã chạy trong sandbox riêng có UID/GID thật. Actual Root install, NOR và
boot A/B trên target còn mở.
[Checkpoint](../../build/evidence/native-installed-slot-v2-mounted-owner/report.json).

### Đầu vào nghiệm thu target RL09

Cohort lineage v2 có ba bundle RAUC ARM64 LAB đã ký, dùng chung bản build
Release của bốn ứng dụng và Root helper hiện hành. Đối chiếu từ ảnh ext4
đã ký xác nhận note `lineage-checkpoint:2` ở health owner và lệnh
`--reclaim-config-checkpoint` trong Root trial. Probe native xác minh
chữ ký, mở đúng cặp reference generation 0 sau khi đảo vai trò và giữ
nguyên SHA raw. Fallback đã ký thiếu Manager reader v2 dừng ở gate reader.
Bundle và CA công khai nằm tại
`~/work/sbk-arm64-signed-images/rl09-lineage-v2-1796469345903/artifacts` trên VMware.
[Báo cáo lineage v2](../../build/evidence/native-arm64-rl09-lineage-v2/report.json),
[SHA-256](../../build/evidence/native-arm64-rl09-lineage-v2/SHA256SUMS).

Factory provision dùng đúng bộ bundle trên đã đạt trên Ubuntu VMware.
Hai archive và reference generation 0 giữ nguyên inode và SHA sau khi
nhập candidate và chạy lại provision. Hai health helper trong ảnh công
bố note lineage v2. Reader mở được checkpoint root riêng và writer
cấp trước bank 512 KiB cùng `active.next` 1 KiB trên ext4. Sau khi
mở lại, inode của hai tệp vẫn giữ nguyên và head chưa publish. Manager
dừng ở `manager_branch_actual_boot` trên VM trước khi mở store hoặc IPC.
[Bằng chứng factory](../../build/evidence/native-arm64-rl09-lineage-v2-factory/report.json).

Cặp ARM64 đã ký có `compatible` là `sbk.edge.qemu.paired-gateway-lab` và
layout ext4 của LAB. Profile lab hiện ánh xạ `slot-a` và `slot-b` tới bootname
`A` và `B`, serial `SBKLAB-A` và `SBKLAB-B`. Các Root actor có guard LAB và
đường dẫn thiết bị của mô hình `virt`. Handoff board cần artefact build và
ký theo model, BSP và layout của board. [Profile LAB](../../packaging/ota/qemu-nor-boot-source-v2.json),
[báo cáo bundle](../../build/evidence/native-arm64-installed-v2-recovery-signed/report.json).

| Bước | Đầu vào hoặc bằng chứng cần có |
| --- | --- |
| Đối chiếu target trước cài | Model/revision và BSP/kernel, sysroot/ABI và loader, compatible/layout digest, MTD label và geometry, mapping slot → bootname/serial/device, mount ext4 readonly đúng root, state root riêng, cùng CA thử nghiệm theo target. |
| Cài inactive slot và publish | Cặp reader đo từ hai slot, owner/hold đang giữ, signed release, raw readback khớp digest, installed reference được publish dưới state root với đúng slot/generation/job, NOR không kích hoạt slot trước khi gate cho phép. |
| Boot trial và confirm | Boot ID và slot đo được, executable thực khớp manifest, Manager mở đúng branch, trạng thái hardware profile và schema đúng, health xác nhận đúng generation. So sánh identity/credential bằng kết quả kiểm tại chỗ và chỉ lưu kết luận đã loại secret. |
| Thu hồi và vượt quota | Chạm quota hai archive trên mỗi slot hoặc bốn reservation, publish checkpoint v2, ngắt tiến trình giữa các bước thu hồi rồi mở lại. Kiểm hai slot còn giữ và last-good, kiểm quota trống, sau đó cấp và thực hiện được lần cập nhật mới. |
| Rollback và boot lại | Case không confirm, proof slot nguồn và branch trước cài được mở lại, source hold được nhả đúng scope, cold boot giữ identity và dữ liệu, luồng cập nhật tiếp theo vẫn vào gate đúng. |

VMware x86_64 đã kiểm phần state, provenance và fail-closed bằng file. Actual
raw slot, NOR, boot trial, confirm và rollback còn mở. Thu hồi quota để đi
qua giới hạn nhiều generation thuộc [kế hoạch rollover/GC](ota-global-root-owner-composition-plan.md#đề-xuất-checkpoint-lineage-bền-vững).

### Native Release trên snapshot v2

Ngày 05/12/2026 preset `linux-release` build ngoại tuyến trên Ubuntu VMware
với CMake/Ninja và `protoc` host đã khóa SHA. **97/97 ca đạt** gồm 11
deployment catalog, 24 storage source, 51 release files và 11 Manager
bootstrap. Release files gồm fault publication và ca bind mount thật trong
user namespace. Manager bootstrap kiểm hạ UID/GID với hai capability phù
hợp. Không có ca skip. Log ghi hash nguồn và các test ELF. Đã dọn scratch;
giữ cache Release để dùng cho kiểm incremental.
[Báo cáo](../../build/evidence/native-installed-slot-v2-release/report.json).

### Hết dung lượng retained staging

Trên Ubuntu VMware, fixture tạo tmpfs 128 KiB trong mount namespace riêng,
lấp hết các block khả dụng và xác nhận kernel trả `ENOSPC`. Root `prepare`
dừng trước khi có archive `ready`, reference draft hoặc record cuối. Khi
xóa file tạo áp lực, retry cùng job giữ nguyên inode staging và mở lại
archive bằng đúng job, SHA và kích thước. Hai ca publication Debug đạt.
Phép kiểm dùng filesystem tạm, NOR và thiết bị lưu trữ target chưa được thử.
[Báo cáo](../../build/evidence/native-installed-slot-v2-enospc/report.json).
