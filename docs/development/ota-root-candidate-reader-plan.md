# C3C2B — signed candidate reader gate trước inactive write

Chuẩn bị ngày02/12/2026 theo quyền tự triển khai P0; source đang triển khai và
kiểm thử theo [technical](ota-root-candidate-readers.md). [C3C2A](ota-root-slot-reader-plan.md) chỉ gate native health journal
sau install; không thể dùng kết quả đó làm bằng chứng install admission.

## Điều kiện đã khảo sát

RAUC local được pin1.15.2 commit4fb7c798d6ae412344fb8f8d310d773046af3441.
Source main.c:2483–2529 cho thấy CLI mount gọi check_bundle với DEFAULT rồi
mount_bundle, không tắt verify/time; command được upstream ghi dành development.
DM/loop mappings tự remove khi normal unmount; cần private namespace/lifecycle
và cleanup/reap thật, không coi exit của CLI là đã giải phóng mounts.
Đây là đường spike LAB, không chọn CLI development làm production backend API.

## Mục tiêu và cách triển khai

1. Thêm fixed reader role vào installer LAB, Root/QEMU guard trước mọi device/
   mount operation. Private mount namespace riêng, pinned parent/pidfd và same
   install lease; fixed local bundle/keyring/config, bounded IPC/result, không
   nhận arbitrary URL/path/argument hoặc execute candidate helper.
2. Dùng actual RAUC verify+mount signed verity bundle, readonly loop cho rootfs
   image, ext4 ro+noload view và FileView/ELF parser hiện có. Bind exact full
   candidate image bytes/SHA/compatible/layout/kernel tới protected policy và
   actual signed content. Không copy image256MiB vào RAM/tmpfs; stream64KiB.
3. Capture current và rollback target từ actual readonly slot sources; derive
   roles từ current boot, B-disabled/install policy và slot được giữ lại sau
   write. Phải ghi rõ fallback sau update, không tự tráo inactive slot đang bị
   thay thế thành một fallback source giả hoặc bỏ required role.
4. Under same owner lease, capture Root inventory và all prospective writer
   ranges, gồm install receipt và activation writers. Gate trước mọi inactive
   write. Unknown/mismatch/legacy-not-declared phải deny; quiesce reader/mounts
   trước RAUC installer ghi B. Revalidate artifact/job scope sát dispatch; không
   check một file rồi cài file khác hoặc renew original authorization window.
5. Actual QEMU negative missing/unsupported reader/hash/note/schema/key/tamper
   phải giữ raw inactive slot/NOR/Root versioned journal; positive giữ cùng source
   bound tới bytes đã cài, rồi trial/health/rollback như C3C2A. Native fixtures
   chỉ proof parser/transport, không thay signed candidate mount/runtime evidence.

Phạm vi dự kiến: rauc_install_lab/support/policy, reader source adapter cho signed
bundle role, packaging/fixture/coordinator/host verifier, focused tests và technical/
SESSION/checkpoint. Chốt wire/schema/migration cụ thể sau spike mount pinned RAUC,
trước source thay format. Không sửa shared data/fallback slot để làm gate xanh.

## Các gate của OTA thường xuyên vẫn phải hoàn thành

Installer LAB hiện là one-shot: signed-install-receipt.json tạo O_EXCL, chưa là
generation transaction cho lần OTA thứ hai. Native health admission keyed theo
boot, digest bind full A/B; thay inactive image trong cùng boot làm scope khác,
không được tái dùng admission cũ hoặc thay receipt sau khi đã ghi mà không recovery.
C3C3/production cần job/release generation identity, atomic install receipt/intent,
reader-first bridge khi đổi schema và actual reciprocal-update/reboot proof.
Không công bố hỗ trợ OTA lặp lại chỉ từ một lần install/trial pass. Cross-boot
unresolved sector, GC partial origin, redundant NOR/powercut, production security/
health/storage-pressure policies còn trong goal P0, không bị bỏ khỏi nghiệm thu.

## Thiết kế triển khai chốt trước source

Policy LAB version3 kế thừa paired policy2, thêm required reader_gate:true,
reader_denials exact missing/binding/unsupported/legacy image SHA và reader_bundles
exact seven fixture bundle SHA. Exact full-bundle digest ngăn kiểm một signed
content rồi install content khác có cùng rootfs image. Receipt vẫn
version2: policy version không tự trở thành persisted receipt version. Không đổi
Root six-format catalog hoặc migration data trong bước này. Policy1/2 paths giữ
phạm vi cũ; native health-owner runner bắt buộc tạo policy3, không có CLI bỏ gate.

Reader role là child của đúng installer, fixed selectors; FD6 sealed request,
FD7 reply memfd4KiB, FD8 same owner lease, FD9 parent pidfd. Request bind op/boot/
readonly bundle/current-image/policy hashes và original90s window. Parent chỉ nhận
reply đã seal sau child/group quiescence; lỗi launcher/cleanup không là semantic
denial. Nested RAUC mount role cùng process group, PDEATHSIG/pidfd, không được
nhận request/reply/lease fds. Private namespace ngăn mount thay đổi service khác.

Child dùng RAUC DEFAULT verify + readonly verity mount, readonly AUTOCLEAR loop
cho rootfs.ext4, detached ext4 ro+noload và FileView. So full candidate bytes/SHA
với đúng fixture policy, current A hypervisor-readonly đã hash bởi parent. Sau
kiểm floor/writer requirements, đóng file/detached views/loop rồi normal unmount
bundle; active loop/DM bindings phải về baseline trước reply. Không copy image
vào tmpfs/RAM, không execute helper trong candidate.

First-A install có B disabled0 và A được giữ lại: roles candidate=new B,
current=A, rollback target=A sau write. Old B bị thay thế không được xem như
rollback source còn tồn tại. Activation helper phải đọc lại actual A/B/receipt/
policy và gate dưới lease trước intent3/NOR write; không chỉ tin preflight event.

Bổ sung require_writes cho actual operation versions, không để write:null hoặc
declaration understate làm code vẫn ghi version khác. Native health yêu cầu
admission1/intent4/receipt4/outcome1/GC1–2; install receipt2 và activation intent/
receipt3 được kiểm riêng. Controlled LAB reader-1 variant khai/áp dụng GC1 ceiling
để thử unsupported declaration; phân biệt với historical binary C2B2B thiếu note.

Actual signed fixture batch gồm wrong CA, corrupted verity, missing metadata,
wrong binding, limited reader và genuine legacy helper. Mỗi semantic denial phải
có đúng stage/source proof, giữ inactive B/NOR/versioned journal; positive mới
được dispatch RAUC install. Host packaging giữ bounded bundle volume≤512MiB,
không đổi RAM256MiB/hai Ethernet. Test theo component trước một QEMU batch; nếu
mount/loop assumptions sai thì sửa trước codec/authority closure, không nới gate.

Khi actual reader trả lỗi hạ tầng, parent xuất tối đa4KiB cuối mỗi fixed reader/
mount log trước thoát; không coi generic child exit là lý do signature denial.
Logs chỉ chứa lỗi LAB/public certificate metadata, không request/credential dump.
Điều này cần để lỗi trong private namespace không mất diagnostics khi guest dừng.

Rà soát chốt sau R7 yêu cầu stable mapping scan kiểm cùng original deadline cả
trước I/O và trước chấp nhận hai snapshot bằng nhau; không accept late success
hoặc renew budget khi scan cuối chậm. Có targeted red/green regression trước
chạy lại source cuối; global LAB report scope phản ánh candidate gate đã đạt,
không giữ nhầm câu install gate còn mở của report component trước đó.
