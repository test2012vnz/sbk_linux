# C4D5 — installed trust bootstrap và main updater assessment

Ngày01/12/2026, tự duyệt quyền P0 active. C4D4 là progress: source582 SHA
35aec766880f05e93d6474ae409ac242ac384e80e0c04c2a4ebbe25d0421ba64 có106 unit,
3 process CTest/gateway v3/12 signed cases đạt; mọi job terminal, freeze nhả.

## Mục tiêu và scope trước source

Nối Root-provisioned verifier trust/current-fallback identities, signed candidate,
actual four running executable files, protected platform policy và owner storage
requirements trong chính updater. Không lấy request/FIFO JSON làm trust, current
identity hoặc target. Full platform/layout/boot capability chưa có vẫn unknown;
không tạo install grant hoặc coi file-model confirmation là actual A/B.

Files: platform Linux runtime_sources.hpp/release_files.cpp cho pinned immutable
configuration; app installed_catalog.hpp/.cpp và CMake, source_catalog.hpp/.cpp
capture_current và lab_main.cpp; strict installed-trust schema/model fixture;
native staging LAB helper và signed gateway fixture/tool; unit/bootstrap/request/
integration tests, tests CMake; release storage startup declaration, technical/
README/SESSION. Không dependency/IPC/board/tunnel/commit/push hoặc host block device.

## Thiết kế

1. PinnedConfiguration là immutable startup configuration, không timed observation
   hoặc install evidence. Root/leaf/intermediate FDs và mount namespace giữ suốt
   lifetime; check với current window so original path/stat/root, failure fenced.
   Atomic replace/in-place/chmod/reparent dù cùng bytes đòi updater restart. Không
   bỏ TTL/cancel của các SignatureVerifiedRelease/actual-source views đang có.
2. Root-owned installed-trust v1≤16KiB, closed fields/versions/revision/path/hash/
   bounds. Verifier/sandbox/unsquashfs/keyring paths+hash và library root từ trusted
   bootstrap CLI, không candidate/request. Keyring giữ contract0600/euid của
   verifier, expected hash được pin trong bootstrap root0; chỉ public CA material,
   release signing keys không vào gateway. Current/fallback record/platform files
   Root-protected; expected installed bundle identities Root-chosen, candidate
   identity chỉ từ job request và vẫn phải qua signature verify.
3. Ba preprovisioned staging roots có một owner updater serial, mỗi root một ready;
   candidate/current-proof/fallback-proof không là ba install owners. Acquire hiện
   hữu, không auto import/overwrite/discard hoặc re-copy khi query. Cache artifact
   pins cho acquire không hash lại thừa trong process; signature views vẫn theo
   operation deadline và certificate checks. Persistent current/fallback archives
   là backend proof LAB của bước này; slot/verity-attested metadata backend và
   storage budget production phải đối chiếu U3D, không mặc định giữ ảnh vô hạn.
4. installed-catalog JOB SHA BYTES chỉ là read-only assessment, exact bounded
   identity fields, không path hoặc verified bool. Chỉ chạy khi confirmation owner
   idle/confirmed/rolled_back, không chắn in-flight trial/reconciliation bằng hash
   chậm. --installed-bootstrap cần catalog v3/protected Supervisor nguồn thật.
   Chuẩn bị crypto/files dùng window≤30s, signal cancel có hiệu lực; capture owner/
   platform dùng fresh subwindow≤500ms nhưng vẫn original operation deadline/stop.
5. SourceCollector.capture_current lấy protected publisher trực tiếp, không đợi
   caller gửi fresh health JSON trong lúc hash. Current/fallback capture chung
   completion, check Root bootstrap trước/sau; SourceSupervisor.match_current so
   actual three children + updater self với exact signed current file identities.
   Required owner set từ protected platform, thêm actual platform/bootstrap startup
   format facts, assessment reader floors cả candidate/current/fallback. ABI/libc/
   RAM self checks có nguồn; compatible label/ISA/rootfs/layout/boot/security counter/
   image reader conformance chưa được đo không tự copy policy thành actual target.
6. Output chỉ source/file/signature/storage/basics findings, target unknown nếu
   thiếu actual boot/platform proof, install_authority/catalog_complete vẫn false.
   Không serialize diagnostic thành typed evidence. Config changes fence checker;
   prepared views giữ pins và recheck before return, không cache expired success.

## Checkpoint gom nhóm

Gom config/parser/pins/collector/main/provision/tests/technical rồi một incremental
Debug cho targets liên quan. Native full gateway dùng Root trust, actual signed
bundles và exact four compiled files/current inode paths; updaterUID21005/cap0/
NNP, one Manager client. Test forged trust fields/candidate hash, wrong CA/installed
binding/process image/bootstrap replace/unsupported reader/busy owner và unchanged
legacy behavior. Native signature/tool inputs phải pin/reuse, không rebuild RAUC.
Không chạy expensive crypto trong ordinary status/health loop hoặc lặp matrix.

Full Debug/ASan/TSan/Release/ARM/QEMU256MiB hai NIC gom CP2 sau installed/platform
source composition; actual boot U3D còn bắt buộc, không đóng P0 ở metadata pass.
C4C2 SIGCONT reliability vẫn mở, giữ diagnostic/gate, không nới timeout để pass.

Pinned configuration không phải timed proof: cancellation/expiry của một operation
chỉ trả window_closed, không thu hồi configuration còn nguyên. Mutation/path/ns/
integrity failure mới fence tới restart. Signature/source/current-file views vẫn
giữ original lifetime/cancel và không renew. Staging cache chỉ giữ installed
archives, không giữ candidate pin vô hạn chặn job tiếp theo.

Storage audit: installed assessment cũng phải khai actual staged-artifact index
v1 của update.state, không bỏ persistent format này khỏi reader floors. Thêm
named staging metadata version, dùng cùng limit validator giữa bootstrap và
native staging (max512MiB artifact,1GiB quota,64KiB metadata reserve); giữ nguyên
serialized bytes v1 và limits hiện hành. Acquire/check hiện chỉ chấp nhận root
owner.lock+ready, không chấp nhận incoming/discarded đồng thời nên không bỏ qua
pending index khác. Fixture/observed requirements/regressions và staging docs đi
cùng; không thêm import/cleanup vào assessment command.

## Bổ sung sau checkpoint r1: private staging với umask0177

Ngày02/12: một group build đạt75,772s và140 units/legacy updater đạt. Native gateway
dừng ở stage-helper UID21005. Repro nhỏ cùng binary/credential xác nhận umask0177:
incoming được tạo0600, import error unsafe2; umask0077 nhập file thành công. Đây
là lỗi native staging hiện có, không hạ security policy hay chạy helper bằng root.

Tự duyệt sửa đúng scope staging: sau mkdir/open incoming, fstat xác nhận directory
EUID và mode private/no special bits, fchmod FD0700 rồi private_dir check trước
tạo file. Không thay process-global umask hoặc chmod path race, không đổi index/
quota/IPC. Thêm regression umask0177 vào staging unit, giữ nguyên caps0/NNP của
actual nonroot integration, bounded failure detail cho fixture helper. Chỉ
incremental build targets staging/link bị ảnh hưởng, rerun staging units/repro và
gateway; reuse runtime/files/sources/readers/legacy r1 khi inputs liên quan không
đổi. Sau đó12 native signed cases dùng shared fixture mới. Full matrix vẫn CP2.

R2 narrow build10,551s/staging25/nonroot umask repro đều đạt. Gateway tới actual
installed assessment, verifier từ chối invalid_policy1. Rà provisioning fixture:
reader và RAUC dependency build roots private Root, chưa là deployment tools cho
UID21005. Tự duyệt sửa fixture: copy reader binary đã hash pin và runtime .so từ
reader metadata sang Root-owned readonly public tool root của LAB, CA vẫn0600
updater, signer key vẫn root-only; không chmod/mutate các build caches hiện có.
Preflight native signature dưới credentials thật trước gateway rerun; dùng đúng
reader.environment library directory. Không sửa verifier policy, Root/caps/NNP,
không rebuild C++ nếu chỉ Python fixture thay đổi; giữ r1/r2 unit/legacy evidence.

R3 chữ ký/files đã qua nhưng main source.capture_current trả startup5 sau hash.
Chưa có native cause và không nới freshness500ms hoặc retry để che lỗi. Tự duyệt
bổ sung diagnostic code có kiểu cho SourceResult: phân biệt native protected
publisher/startup-file error, giữ error category cũ; chỉ installed report mới có
source_native_error. Failure-only fixture ghi bounded/sanitized publication ages/
service health và thời gian operation, không raw config/secret. Một narrow app/
source-test incremental build rồi gateway retest; reuse staging/runtime/reader/
file tests liên quan không đổi. Nếu source fresh fail thì sửa nguyên nhân, không
nhận known positive khi chưa có full native evidence. C4C2 reliability vẫn mở.

R4 native diagnostic xác nhận publisher age563ms/child evidence607ms sau query
738ms, native window_closed6 tại supervisor_capture; services healthy, ordinary
source cũng startup5. Source review chứng minh Supervisor chỉ publish khi dirty
(ví dụ health tick), interval100ms chỉ cache process proof, không có publication
timer; do đó khỏe nhưng healthy heartbeat dài hơn500ms tạo freshness gap.

Tự duyệt sửa đúng producer: khi opt-in process recorder, publish theo monotonic
100ms riêng dù không dirty; giữ original proof timestamps/cache, health progress
sequence/sample/timeout không renew từ timer, SIGSTOP vẫn stale. Không tăng reader
TTL hay fake progress. Legacy không bật recorder giữ publish rule cũ; production
publication phải ở /run RAM như v3 contract, không tạo100ms eMMC writes. Thêm quiet
child/actual Supervisor loop regression trong supervisor_process_test.py, cập nhật
supervisor technical docs. Python-only nên không C++ build; run process regression
rồi gateway/signed pair, reuse tất cả141 unit/source r4 và legacy còn hợp lệ.
Không tự đóng C4C2 SIGCONT reliability vì chưa chứng minh cùng nguyên nhân.

R5 process timer/legacy/startup tests đạt; main đã ready, signatures/current four
PIDs/startup/ABI basics đều đạt. Reader assessment giữ unknown vì9 missing_format
issues. Source audit chứng minh actual three Manager inventories chứa reset v1,
nhưng C4A model declaration và synthetic requirements thiếu sbk.config.reset.

Tự duyệt bổ sung format reset v1 cho ba Manager owner declarations/fixture và
synthetic requirements (không đổi bytes store/schema), regression fallback reader
cho actual reset format. Installed report thêm owner/format IDs trong bounded
issues để diagnostic không mất nguyên nhân; không bỏ actual reset khỏi inventory
hoặc đổi unknown thành compatible. Build chỉ reader tests + main report bị đổi,
native12 probes linked unchangedcode không rebuild. Reuse all other units/Supervisor
tests r1/r2/r4/r5; chạy gateway/signed pair sau group nhỏ này. Không full matrix.

R6 build reader/main17,472s đạt,35/36 reader cases đạt: old hidden-format fixture
thêm field thứ9 vào site nay đã đủ8, bị parser reject trước assessment. Đổi case
sang polling có capacity, không tăng cap. Rerun reader36 và files40/source22 vì
cùng đọc release-storage fixture vừa đổi (không reuse stale fixture evidence);
runtime19/staging25/Supervisor6 còn nguyên được reuse. Chỉ rebuild reader target,
updater/probes C++ giữ binaries R6/R2/R4 đúng phạm vi unchanged implementations.

## Checkpoint native đã đạt

R7 final source589 SHA24be59453f8185535f5b59a86d20e6f9240a7dbe0bd27b3f1fd61ff509bf8123:
142 unit liên quan,2 Supervisor CTests/6 Python cases, native signed main gateway
104,653s và12 signed-pair cases đạt. Source so lại không đổi, no unit skips;
[báo cáo](ota-installed-catalog-checkpoint.md) phân biệt fresh/reuse/failed attempts
và native/target. Source mới không auto commit/push, docs cuối không build/test lại.
Goal P0 còn active; actual platform/boot/U3D/CP2 còn mở, không grant install hoặc
đóng C4C2 reliability bằng evidence phạm vi khác.
