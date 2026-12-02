# C3C2B — kiểm reader của signed candidate trước inactive write

Phạm vi implementation LAB theo [kế hoạch](ota-root-candidate-reader-plan.md).
Đang triển khai/kiểm thử; tài liệu này không phải bằng chứng QEMU đã đạt.
Không thay production UpdateBackend bằng RAUC CLI development.

## Admission và ownership

Installer Root giữ install lease trong suốt preflight, inactive write và receipt.
Policy LAB3 giữ layout/kernel fields của policy2, thêm `reader_gate:true`, bốn
`reader_denials` image hashes và bảy `reader_bundles` whole-bundle hashes. Cả raw
policy SHA và full bundle SHA đều bind vào request; không chấp nhận một bundle
khác chỉ vì chứa cùng rootfs. Persisted install receipt vẫn version2, không dùng
policy version làm data version. Policy1/2 giữ đường LAB cũ.

Mỗi reader dùng fixed selector trong `valid/badca/tampered/missing/binding/
unsupported/legacy`. Sealed request ở FD6, bounded reply memfd4KiB ở FD7,
inherited lease FD8 và parent pidfd FD9. Request/result là private LAB protocol1,
không là public service IPC. Request có op, boot, selector, policy/current image/
bundle hashes, bundle size và cặp MONOTONIC/BOOTTIME cùng original90s deadline.
Không renew deadline; clock discontinuity vượt5ms bị từ chối. Parent chỉ seal/
đọc reply sau child/process group đã quiesce.

Reader có private mount namespace, parent lifetime và capabilities giới hạn.
Nested fixed mount role giữ cùng namespace/group, không nhận FD6–8. RAUC1.15.2
DEFAULT verification kiểm chữ ký/verity trước readonly mount. Rootfs được truy
cập qua readonly AUTOCLEAR loop và detached ext4 ro+noload; không copy toàn bộ
image256MiB vào RAM/tmpfs, không execute helper của candidate. Chỉ QEMU Root LAB
được dùng mount/device syscalls; native tests không thao tác block device host.

## Tính tương thích và kích hoạt

Signed rootfs phải đúng full image hash/size của fixture policy; image manifest,
kernel và bốn application files phải khớp actual bytes. Helper metadata được
FileView kiểm owner/mode/link/path, actual ELF note và helper digest. Inventory
đọc dưới cùng owner lease phải giữ nguyên từ trước đến sau reader.

First-A install có B disabled và giữ A: ba roles là candidate B, current A và
rollback A. Old B đang bị thay thế không còn là rollback source. Assessment kiểm
stored versions cùng prospective writers, kể cả format hiện chưa có record.
`permits_writes` kiểm thêm actual operation versions: install receipt2,
activation intent/receipt3 và native health admission1/intent4/receipt4/GC1–2/
outcome1. Không để `write:null` hoặc writer range thấp hơn code thực tế vượt gate.

Trước activation, trial helper hash lại actual installed A/B, đọc installed
receipt/policy, mở readonly FileViews và capture inventory mới dưới lease. Gate
`uboot_root_activation_reader_gate` phải đạt trước intent3/NOR write; event cũ của
preflight không thay lần đọc này. Six-format catalog và historical record schema
không đổi. Controlled limited-reader LAB variant chỉ khai GC1 và cũng bị actual
writer check chặn; genuine historical helper thiếu note là fixture khác.

## Lỗi, cleanup và kiểm thử

Semantic denial phân biệt bundle/image/reader/inventory/policy stages. Lỗi spawn,
namespace/loop setup, cleanup, deadline hoặc malformed reply không được tính là
negative fixture đã đạt. Reader đóng FileViews/detached roots/loop trước normal
unmount, active loop/DM bindings phải về baseline. Parent kiểm lại bundle binding
và original deadline sát install dispatch; RAUC service chưa khởi động khi đang
kiểm các negative fixtures.

Native checkpoint build incremental các helper/parser và chạy trực tiếp writer
floor, policy3, memfd framing/seals/scope/deadline plus existing process contracts.
Actual QEMU cần batch sáu denials và một positive; mỗi denial giữ raw B, NOR và
journal inventory, sau đó install/trial/no-effect recovery/fallback/cold reboot.
QEMU target vẫn256MiB/hai Ethernet WAN/LAN, tunnel/board để sau. Kết quả thực tế
sẽ được ghi vào checkpoint/evidence; chưa chạy QEMU của C3C2B tại lúc tạo tài liệu.

Checkpoint component đầu:56 native C++ cases và56 ASan cases đạt, sáu nhóm
contract/verifier native đạt. ARM bốn helper build/strip đạt; default raw note SHA
vẫn46237bbd4b8eac222be7cab5cee8ece15f313dbec092612f8310c6dee42b7e66;
limited reader đo actual note riêng. Bốn app binaries giữ nguyên. Evidence
`build/evidence/ota-c3c-candidate-readers/r1/` và `r2/` lưu lệnh/status/inputs.
R2 đóng gói dừng trước QEMU boot do generic image cap256MiB: sửa chỉ payload
fixture lên≤512MiB và validate size trước thay file, giữ slot cap256MiB; thêm
regression cho cap và symlink. Không phải install/boot pass. R3 dùng lại C++/ASan/
ARM khi chỉ hai Python files thay đổi, rồi đóng gói/chạy QEMU lại theo source pin.
R3 tiếp tục dừng trước boot: payload chứa khoảng369MiB bundle nhưng32MiB headroom
không đủ ext4 metadata/journal. Reader fixture volume dùng512MiB với reserve ít
nhất64MiB, không tăng slot/RAM. Kiểm thêm actual mke2fs với bảy signed bundle của
lượt r3 đã dừng trước khi chạy lại; không chỉ dựa trên unit đã mock mke2fs.

R4 đã boot A nhưng reader lỗi hạ tầng trước inactive write; chưa có denial gate
hoặc install pass. Parent bổ sung bounded diagnostic tails của fixed reader/mount
logs trước thoát, không dump request/credential. Tiếp tục sửa nguyên nhân actual
guest; không hạ policy/namespace/seal/cleanup checks để nhận semantic denial.
R5 diagnostic xác định actual RAUC1.15.2 dùng exact mount leaf `bundle`; code cũ
đã giả định `bundle.*`. Sửa sang exact pinned leaf, thêm native/ASan regression
cho thư mục đó và reject extra entry/symlink. Đây là lỗi source adapter, không
là signature failure; không đổi chain verification hoặc mount flags.
R6 phát hiện read failure lúc mappings teardown. Snapshot adapter giữ errno cùng
path, bỏ loop không còn backing file, retry bounded các transient removal errors
và chỉ nhận hai complete snapshots liên tiếp giống nhau. Lỗi quyền bị reject;
I/O/removal không ổn định trong5s vẫn fail closed. Không bỏ qua mapping lỗi để
nhận baseline. Native/ASan thêm inactive-loop, transient/error và timeout cases.
Đối chiếu primary Linux6.8 [DM sysfs](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-sysfs.c)
và [loop backing attribute](https://github.com/torvalds/linux/blob/v6.8/drivers/block/loop.c):
DM đang tháo có thể không còn mapped object; loop không bound trả backing rỗng.

R7 full QEMU1198,883s đạt sáu denials/valid install/fresh activation rồi
A→B(no-effect)→fallbackA→coldA, tám Root reader gates và hai no-regrant resumes.
Raw audit policy/bảy bundle files/four negative fixtures/actual A/B helper/NOR/
journal/config/identity/SQLite908 samples đạt; audit images unchanged. Replay
từ chối23 corruption cases.328 RAM samples min MemAvailable126768KiB/max all
PSS80730KiB, không là peak/reservation/board guarantee. Evidence r7/checkpoint.json.

Rà chốt tìm late-success edge trong stable_mappings: snapshot thứ hai có thể
đến sau budget nhưng được trả trước check. Regression mới đã fail đúng trên code
cũ (deadline-red/); sửa kiểm deadline trước scan và trước accept, không renew.
R8 build/test đúng phần bị ảnh hưởng rồi chạy integration source cuối. Cập nhật
global report scope để không lặp scope component cũ còn ghi candidate gate mở.
R8 native/ASan10 candidate cases đạt; VM được chủ động dừng để gom thêm kiểm
global cleanup budget trước chạy trọn lượt. Không tính lượt bị dừng là boot pass
hay runtime regression. R9 truyền remaining budget của cùng baseline deadline
vào mọi stable scan, kiểm lại trước chấp nhận baseline; không reset5s mỗi vòng.
Thêm regression scan chậm/late success và budget giảm dần. Budget này dành cho
settling sau normal unmount; original reader authorization90s vẫn kiểm riêng.

R9 đã đạt đủ chuỗi cài đặt, kích hoạt, no-effect, fallback và cold boot trên QEMU
ARM64 RAM 256 MiB với hai NIC WAN/LAN. Đối chiếu ảnh đĩa và journal sau khi VM
dừng đạt. Verifier từ chối 23 ca dữ liệu sửa sai. Số liệu và SHA nguồn có trong
[checkpoint C3C2B](ota-root-candidate-readers-checkpoint.md).

One-shot receipt, repeated/reciprocal OTA, same-boot admission generation,
cross-boot unresolved sector, GC partial origin và redundant NOR/powercut vẫn mở
theo roadmap; không công bố production hoặc repeated-update support từ gate này.
