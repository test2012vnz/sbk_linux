# C4D1 — protected deployment và release file evidence

Đã triển khai và kiểm CP1 Debug theo [kế hoạch](ota-protected-release-files-plan.md).
Không có production updater/install/boot proof mới.

## Hai file và quyền sở hữu

Update-platform policy dùng `sbk.edge.update-platform` format_version1, revision
canonical uint64 string. File giữ **requirements** về compatible/ABI/libc/
instruction/layout/bootloader/resource/kernel/update capabilities, security floor,
required components/data owners/health services và minimum_memtotal_kib. Ngưỡng
MemTotal là policy KiB, không RAM danh nghĩa/reservation hoặc phép đo kernel.
Không copy declarations này thành observed ReleaseTarget. Hardware JSON, config
công trình, deployment policy và installed record vẫn tách nguồn.

Installed reference riêng dùng `sbk.edge.installed-release` version1/revision string,
role current/fallback, slot/release ID, product manifest SHA, bundle SHA và danh
sách component ID→canonical relative path. Nó không nhận verified/booted/active/
install_authority hoặc checksum component thay cho signed manifest. Parse record
thành công không xác minh chữ ký, file hoặc actual slot state.

`parse_platform_deployment`/`parse_installed_reference` tạo immutable documents
giữ raw SHA256, cap16KiB/depth12/events4096/string1024/IDs64, components32/owners16/
services32. Không duplicate keys/IDs/paths, unknown fields, floats/bool/string thay
integer, revision0/leading0/overflow hoặc digestzero. Paths cap1024/segment255,
relative ASCII, không dot/dot-dot/empty segment/NUL/backslash. Schema kiểm cấu trúc;
C++ kiểm cross-reference health-service thuộc components và canonical paths/
numeric revision. Fixtures là model-not-an-image, chưa record được provision thật.

## Linux pins và trust boundary

`ProtectedFileLocation{root,path,authority_uid}` do trusted bootstrap cung cấp,
không từ bundle/Web/job. Default UID0; production provisioner owner và updater
phải tách UID. Unit test dùng UID fixture để chạy cả host không root, không được
suy là đã kiểm production separation. Root owner/mode và từng ancestor được
kiểm, O_DIRECTORY/O_NOFOLLOW từng segment; trusted root-owned sticky ancestor như
/tmp chỉ là đường dẫn fixture, leaf root vẫn không group/other-writable.

Record/component phải regular single-link, đúng authority UID, không group/other
write hoặc setuid/setgid/sticky. O_NONBLOCK trước fstat ngăn FIFO path chặn read;
không follow symlink ở root/intermediate/file. Descriptor/read-only pins sống cùng
view, gồm FD/stat của mỗi intermediate directory dưới protected root. Re-open
đường dẫn và so cả chain identity cùng pinned FDs để phát hiện replace/rename/mode/
owner/link/size/mtime/ctime đổi. Root pin so device/inode/owner/group/mode, không
dùng directory mtime thay file checks. Chuyển nguyên child directory sang parent
mới vẫn bị chặn dù leaf inode/mtime/ctime không đổi. Không write/chmod/sync/cleanup/reconcile,
thread hoặc host block-device effect.

Loader `load_platform_deployment` chỉ tạo protected policy view; view check giữ
nguyên file/path và original window. Một file policy khai ota.inactive-slot không
chứng minh backend có inactive slot. Root/provisioner attacker và kernel compromise
ngoài integrity boundary này; secure boot/rootfs trust vẫn thuộc target/U3D.

## Signed release và actual component content

`verify_release_files` bắt buộc shared `SignatureVerifiedRelease` còn live từ
verifier hiện hữu. Protected record phải match exact release ID/product raw SHA/
actual staged bundle SHA và role mong muốn từ bootstrap. Mapping cover đúng toàn
signed component set; missing/extra/duplicate/self-reference không partial success.
File hashes lấy từ actual pinned descriptors, expected hashes chỉ từ authenticated
manifest. Input artifact/reader/sandbox/keyring và certificate UTC interval tiếp
tục qua `SignatureVerifiedRelease::check`; record JSON không thay trust source.

Stream64KiB, mặc định mỗi component≤128MiB/tổng≤512MiB; trusted limits hard bound
1GiB/component/4GiB tổng, wall≤30s. Payload không được giữ theo số components;
view giữ metadata và tối đa32 component FDs + root/record, các intermediate
directory pins theo canonical paths có giới hạn độ dài, cùng signed pins.
Integration phải giữ bounded current/fallback/candidate views, không tạo history
cache không giới hạn; record này chưa được nối vào executable/IPC ở đợt C4D1.

View private-constructed `VerifiedReleaseFiles` chứng minh protected binding và
content của exact declared files tại thời điểm đọc. **Chưa chứng minh** các PIDs
đang chạy file đó, kernel/rootfs image digest, active/fallback slot/verity/bootloader
capability, semantic reader conformance của build hoặc khả năng rollback thực.
Target assembly phải kiểm thêm những nguồn đó trước compatibility/admission.

`VerifiedReleaseFiles::check_config_branch_reader` kiểm capability reader
trên exact Manager ELF đã đối chiếu signed hash. Đọc PT_NOTE với giới hạn
128 program header và tổng 64 KiB note, không thực thi binary. Từ chối
note thiếu, lặp, body sai, ELF sai định dạng hoặc file pin thay đổi. Issuer
Manager boot kiểm thêm actual executable identity và slot/NOR trước khi
cho phép mở branch. Check ELF này chỉ xác nhận tập format được đo.

## Lifetime và tương thích

Cùng serial owner cho capture/check; UpdateClock phải sống lâu hơn views. Guard
giữ original clock object, issued/deadline/suspend/stop và wall budget; check từng
chunk, compare consecutive MONOTONIC/BOOTTIME samples, không đổi clock/renew window.
Sau verify validity tối đa500ms từ completion nhưng vẫn bị original deadline,
original cancel và signed view/certificate giới hạn. File/path/signature/window
lỗi làm view fenced, không tự phục hồi cached proof. Check sau capture so stat/
identity đã pin, không rehash mọi payload mỗi heartbeat. Trusted file writer đổi
nội dung phải làm metadata thay; đối phó hostile root/ABA cần verity/boot trust.
Không hứa cưỡng bức ngắt kernel I/O đang treo.

Format/API mới additive, chưa production data/migration, không đổi verifier
protocol/proto/descriptor/dependency/persistent config format. No BackendObservation
admitted hoặc install authority được tạo ở đây; direct-kernel QEMU thiếu actual
A/B phải tiếp tục unknown cho capability đó.

## Checkpoint và phần còn mở

Source/schema/fixture/test/technical được gom trước Debug incremental cho hai
target mới cùng existing verifier/staging boundary. R1 dừng do test gọi sha256
field như function; r2 build đạt, parser10 đạt nhưng files25/26 do test dùng lại
signed view đã bị cancel. Giữ original cancellation guard, tách clock regression
sang fixture riêng, thêm explicit reject reuse và regression thay grandparent
giữ nguyên leaf metadata. Intermediate directory FD/stat pins đã được bổ sung.

[Verification r3](../../build/evidence/ota-c4d1-protected-files/r3/verification.json)
khóa572 source inputs SHA5362f10286d3ce2414243020eb9e4866e7ae8043e32a959163916660ae67ff04,
13 inputs thay đổi so C4C2. Incremental build duy nhất target files đạt9,697s;
**files28/verifier21/staging23 đều đạt** (72 case chạy mới), parser10 dùng lại r2
vì parser/library/schema/test inputs không đổi và binary được kiểm giữ nguyên
trước/sau build. Tổng82 case có evidence đúng phạm vi, không là full current-tree
CTest. Test wall files4,531s/verifier5,083s/staging0,921s.

Synthetic trusted-child fixture chỉ kiểm ownership/type/signature-view/file-pin
boundary; cryptographic bundle positive và actual image support conformance cần
source/evidence riêng. Chưa ASan/TSan/Release/ARM/full Debug/QEMU/HIL/CI mới.
Sanitizer và target matrix gom ở CP2 theo [checkpoint](testing-checkpoints.md),
không chạy riêng cho từng component con. Base commit7be91564e60e81596e955ad0841f7b60a1622ade,
source/docs còn trong worktree, chưa commit/push.

Tiếp tục actual platform/rootfs/PID/boot observations và signed current/fallback
pairing tới target assembler, protected required-source/persisted startup policy,
storage reader floors/retention/pins/maintenance/prepare và U3D actual inactive
install/trial/confirmation/rollback. C4C2 recovery issue sau Connector SIGCONT
vẫn mở; thêm diagnostics/rerun pass chưa là root-cause fix.

[C4D2 paired capture](ota-installed-pair.md) bổ sung API thu current/fallback
chung completion trước freshness500ms và bridge typed shared-storage assessment.
Kết quả C4D1 trên là snapshot lịch sử, chưa thay cho checkpoint source C4D2.
