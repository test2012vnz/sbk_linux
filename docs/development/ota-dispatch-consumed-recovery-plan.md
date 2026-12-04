# RL09 B2b.1 — mở lại dispatch resource đã chuyển sang journal

Ngày04/12/2026, tiếp nối [B2a CP1](dispatch-capacity.md), thuộc P0 tự động
đã được người dùng ủy quyền. CP1 host B2b.1 đã đạt271native/193UID và contract
install1/1; đây không là complete global job/native foreground hoặc QEMU.
Không tự commit/push; global native install authority vẫn default-deny.

## Mục tiêu và khoảng trống

B2a chỉ resume resource còn private, trước witness. Sau process death/reboot,
source.reserve mất vì đã move thành receipt.next/json; không được gọi factory
để tạo inode thay thế. Cần read-only reopen theo immutable manifest, giữ đúng
original inode/global lease/resource lease và phân biệt capacity còn pending
với receipt đã tiêu thụ capacity. Serialized dev/inode không là install grant,
native boot/readers/reset/source/signature authority hoặc anti-reuse token.

Ftruncate sau full write có thể trả phần extent sau EOF cho filesystem. Không
suy st_blocks đủ4KiB mãi sau khi receipt đã được ghi. Trường hợp full canonical
receipt đã nằm ở staging nên hoàn tất cùng bytes/inode bằng sync+rename;
không rewrite chỉ để thay recovered/boot khi đang phục hồi một record có sẵn.
Receipt lịch sử được giữ nguyên; actual boot/NOR vẫn phải conclusive và cùng
outcome, không coi observation cũ là dữ liệu boot hiện tại.

## Phạm vi và triển khai dự kiến

1. Journal thêm recovery factory riêng, nhận actual latest intent2 và protected
   resource-root/lease. Chỉ open existing files; không O_CREAT/fallocate/write/
   truncate hoặc sửa ledger. Manifest committed phải tồn tại, staging manifest
   không tồn tại; đúng một private source, witness hoặc receipt. Private source
   chỉ reopen nếu canonical marker/extent nguyên vẹn và actual no-witness.
   Reconstruct expected canonical ledger từ actual intent/root/lock/file IDs
   rồi so raw bytes, kiểm namespace/quota/mode/nlink/FD identities trước return.
   Resource trả về là published, không cho regrant. Marker/partial receipt cần
   kiểm extent còn đủ; receipt terminal đã consumed không được quảng cáo là
   reservation chưa dùng. Foreign/missing/ambiguous state fail closed.
2. complete_activation khi có actual typed resource và full canonical staged
   receipt, matching intent + actual conclusive readback cùng outcome, chỉ sync
   original FD rồi rename no-replace/sync dir; trả đúng receipt đã tồn tại.
   Incomplete marker/partial chỉ được overwrite sau readback như contract hiện
   tại, với actual extent còn đủ. Tối ưu bỏ ftruncate khi full write đã tự tăng
   EOF đúng payload length; chỉ truncate khi thật sự phải rút ngắn. Không cấp
   phát thay thế ở đường phục hồi và không bỏ witness để tạo lại.
3. Nối vào inspection của Root actor bằng options rõ ràng; required recovery
   thiếu resource/manifest hoặc current/retained backend chưa capacity-aware
   phải deny. Legacy path giữ behavior cũ; không âm thầm bật COW CLI/image.
   Không gộp format readability2 với capability capacity/recovery thực tế.
4. Test factory/dispatch/receipt cuts, process death/reopen bằng actual namespace;
   full staged receipt giữ raw bytes/mtime/inode qua boot và không rewrite;
   partial/missing source/wrong ledger/root/lock/file/alias/extent và no-regrant.
   Chỉ regular temp files, không NOR hoặc block device của host.

Files dự kiến: tests/lab/rauc_install_journal.hpp, rauc_activation_guard.hpp,
tests/unit/update/rauc_install_record_test.cpp, technical dispatch-capacity và
activation-dispatch-recovery, SESSION. Tách helper/test nếu cần nhưng giữ scope
component. Wire intent2/receipt1 và namespace journal không đổi; chỉ thêm typed
resource behavior có option. Không migration phá hủy hoặc tự GC ledger.

Capability backend được tách khỏi range của record bằng PT_NOTE riêng, body
`sbk.edge.qemu.dispatch-capacity:1`, type0x53424b44/name SBKEDGE. Parser bounded
đọc optional note, unknown body không được cấp capability; duplicate reject.
Old base-note reader bỏ qua type mới. FileView lấy capability từ actual pinned/
hashed helper, required inspection kiểm cả current và retained helper; không
nhận boolean từ RPC. Chỉ unit fixture advertise note trong batch này; native
Root helper chưa advertise trước khi foreground/recovery resource wiring đủ.
Không nâng version record để giả capability. Bổ sung files rauc_journal_readers,
rauc_reader_source, rauc_root_reader_note, tests/CMakeLists và root_reader_source
tests; không bật feature trên native helper hoặc COW CLI bằng macro mặc định.

Required inspection khi no-grant/source còn private sau boot chỉ được ghi
no-effect từ conclusive readback: move cùng inode thành witness bảo thủ rồi
receipt unchanged, không có Parent send. Partial/pre-manifest private resource
không được sửa hoặc tạo lại; cancellation/recovery lineage vẫn bước B2c.
Published/consumed là trạng thái resource, getter capacity_bytes trở0 khi đã có
full receipt, không quảng cáo capacity chưa dùng từ record terminal.

## Checkpoint và phần còn lại

Gom code/regression trước incremental native Root reader/source +trial/install
targets, UID65534 journal subset; dùng lại B2a evidence cho source chưa đổi.
Full matrix/ASan/TSan gom CP2, không chạy lại từng chỉnh sửa. Preflight native
floor3,75GiB và growth budget64MiB; chưa đủ thì tiếp tục review/plan, chưa nhận
code pass hoặc hạ floor. Image/QEMU cần6GiB; cấu hình256MiB/tối đa2WAN-LAN.

Sau compact report123612 và integrity29protected/6archives/68source đạt, C còn
13.528.260.608B. Lượt native tiếp theo giữ floor3,75GiB, tăng growth budget
có giới hạn lên512MiB để chứa object/link tạm sau VHDX đã reclaim các block
trống. Không build thêm variant/full matrix hoặc thay image6GiB gate; runner
ghi actual budget/free/commands/source/artifact hashes để audit. Attempt1 vẫn
giữ preflight64MiB đã bị chặn, không sửa evidence cũ để nhận pass.

Sau B2b.1 còn health record capacity, global job ledger/actual installed and
retained readers/reset/source hold composition, native lease issuer, foreground
và R→W rollout. Reopen resource một mình không đóng B2 hoặc RL09/P0. Cold boot/
fallback/install tiếp trên QEMU và power-cut/HIL/board ghi riêng; tunnel sau.

Checkpoint thực tế: attempt2 build3targets129,510s, native271/271 trong17,382s,
contract1/1 trong0,220s; uid1 cùngELF193/193 trong15,245s/no skip;68source inputs
không đổi. PT_NOTE inspection xác nhận fixture-only capability, không tự bật
native helpers. Xem [technical](dispatch-capacity.md) cho hashes và giới hạn.
