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
