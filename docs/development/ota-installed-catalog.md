# Installed catalog trong updater — C4D5

Trạng thái02/12/2026: đã kiểm native checkpoint theo
[kế hoạch](ota-installed-catalog-plan.md)/[báo cáo](ota-installed-catalog-checkpoint.md).
142 unit liên quan, native gateway với signed MODEL/current process/startup/shared
storage và12 signed-pair cases đạt. Đây chưa là whole platform/boot/install proof;
target_decision vẫn unknown và install_authority=false. ARM/QEMU/board mới chưa
chạy, dùng riêng evidence native thay vì nâng kết quả thành target pass.

Hai lỗi native đã sửa: staging incoming bị umask0177 bỏ quyền search; Supervisor
dirty-only publication có thể già hơn500ms dù healthy. Incoming normalize qua
checked owner FD, process recorder có timer publication100ms độc lập health tick;
không đổi global umask, actual health progress hoặc consumer freshness. Model
reader declarations đã bổ sung actual reset v1 và staged index v1, không đổi bytes
persistent hoặc chuyển unknown thành compatible khi thiếu thông tin.

## Interface và nguồn tin cậy

Development file backend nhận thêm `--installed-bootstrap FILE`, bắt buộc
`--catalog-config FILE` version3 có protected Supervisor publication. Bootstrap
RootUID0≤16KiB, closed format `sbk.edge.installed-trust` v1/revision decimal string;
[schema](../../schemas/installed-trust-v1.schema.json) và
[model fixture](../../tests/fixtures/update/installed-trust-v1.json) không chứa
credential thật. Parser C++ kiểm thêm canonical paths, unsigned overflow/nonzero
digest, physical capture/permissions, quota relations và work limits ngoài schema.
Job/FIFO chỉ nhận `installed-catalog JOB SHA BYTES`, không nhận path/verified/CA/
current/fallback/target do caller khai. Không có install operation mới.

Root bootstrap pin hash các executable reader/sandbox/unsquashfs và public CA,
library root, platform deployment, expected installed bundle identities, ba
staging roots và hai installed references. Public CA vẫn private0600/EUID updater
theo verifier contract; chỉ expected hash lấy từ Root. Signing private keys không
được provision vào updater. Production phải provision trusted inputs độc lập với
candidate; fixture native tạo ephemeral LAB signer trong root-only directory.

`PinnedConfiguration` giữ root/parents/leaf FDs, mount namespace, bytes và stat
suốt lifetime checker; current-window check không renew timed observation.
Thay bytes/path/inode/mode/parent/mount namespace fence tới restart, kể cả replace
cùng bytes. Một operation cancelled/expired không thu hồi config còn nguyên.
API serial owner, không gọi check đồng thời. Existing signed/source/file views giữ
original deadline/cancel, source TTL500ms và exact pin rules như trước.

## Trình tự và ownership

`InstalledCatalog` ở cùng serial update owner, dùng `StorageSourceCollector` và
một Manager IPC client đang có. Ba staging stores mở một lần, một ready mỗi root;
assessment chỉ acquire/read, không import/discard/cleanup/download. Giữ artifact
pins current/fallback để tránh hash staged bytes lại thừa trong cùng process;
candidate pin theo operation, không giữ vô hạn. Native staging tự kiểm clean
layout owner.lock+ready; physical stage aliases fail lock/open, không tạo owner thứ2.

Chỉ owner idle/confirmed/rolled_back nhận heavy assessment. Waiting health/backend,
rollback requested/reconcile/cancelled trả busy trước đọc artifact. Ordinary status/
health/storage-catalog không chạy crypto. Prepare window≤30s cho acquire/hash/ba
signature verifies và paired installed file capture. Sau đó fresh subwindow≤500ms
vẫn trong original deadline/stop cho protected platform + current Supervisor/PID +
persisted startup + actual owner catalogs. Source.capture_current đọc publisher
Root trực tiếp, không phụ thuộc FIFO gửi fresh JSON trong lúc hash.

Exact current image match gồm ba child executable identities và updater self,
so với bytes/hash được current signed manifest + protected reference xác thực.
Đây chỉ là executable proof, chưa có rootfs/booted slot/verity attestation.
Actual startup facts gồm5 collector facts, platform v1 và installed-trust v1;
update.state còn có staged-artifact index family v1, ngoài trial/backend/admission.
Shared reader floors kiểm cả candidate/current/fallback, retained config formats,
archive và startup. Native stage limits giữ512MiB/artifact,1GiB/root quota,64KiB
metadata reserve; root bootstrap dùng cùng `valid_staging_limits`, serialized index
v1 không đổi. Production retention/storage reservation phải chốt ở U3D, không lấy
ba archive MODEL này làm mặc định lưu không giới hạn trên eMMC.

## Output và giới hạn

`update_installed_catalog` có ready/error/detail, bootstrap/manifest hashes,
release IDs, current_process_files_verified, producer/startup receipt checks,
storage decision/issues, source freshness và basic ABI/libc/MemTotal/declaration/
component/source/fallback/security-policy checks. Không trả raw config/keyring.
Issue có owner/format IDs; source_native_error/source_stage phân biệt protected
publisher và startup-file capture/recheck. Đây là diagnostic codes, không quyền
apply. Failure-only fixture chỉ ghi ages/health/elapsed, không raw config/secret.
Known negative có thể báo target incompatible; positive basic checks vẫn target
unknown khi thiếu actual compatible/ISA/rootfs/layout/boot/counter/image-reader
conformance. catalog_complete/persisted_startup_verified/install_authority đều false;
không deserialize report thành authorization hoặc install grant.

Thiếu config/identity/staging/signature/file/source/context/expiry phải trả lỗi
bounded; không partial ready. Bootstrap/installed/source pins check trước/sau.
File backend admission vẫn là model, không actual A/B hoặc board claim.

## Kiểm thử gom đợt

Một incremental Debug group cho source/files/runtime/staging/readers/main/helper;
direct units + legacy updater + native gateway opt-in actual signed MODEL. Gateway
chỉ opt-in khi checkpoint đặt `SBK_EDGE_LAB_INSTALLED_TOOLS` JSON có reader_json,
stage_helper,sandbox; tool metadata/binary pins đối chiếu dependency lock. Signer
private key root-only, public CA0600UID21005, bootstrap Root, four current files là
exact compiled inodes, fallback copied tree khác root. Stage helper LAB chỉ nhập
regular file vào file staging root, không cài/ghi block device. Default/QEMU fixture
không tự tạo signed trust; production chưa dùng fixture này.

Gom CP2/CP3 cho full Debug/Release/sanitizers/ARM/QEMU256MiB hai NIC WAN/LAN sau khi
luồng platform/boot nối đủ. C4C2 SIGCONT reliability chưa chứng minh root cause/fix.
Native pass không thay guest256MiB/board/HIL. Chưa commit/push/CI/tunnel/board mới.
