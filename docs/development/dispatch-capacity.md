# Actual dispatch inode và giữ extent cho activation receipt

Theo [B2a plan](ota-dispatch-capacity-plan.md). CP1 native ngày04/12/2026 đạt
252/252, journal subset UID/GID65534 đạt163/163, không skip; contract install1/1.
B1 metadata84 không thay bằng chứng phần journal này. Chưa global whole-job
lease/provider/health reservation, privileged COW foreground hoặc image rollout.

B2b.1 theo [plan phục hồi](ota-dispatch-consumed-recovery-plan.md) đã đạt CP1
host271/271 và UID193/193 ngày04/12/2026. Counts252/163 bên trên là snapshot
B2a. Chưa actual retained recovery backend/whole-job native admission hoặc QEMU
code mới; xem evidence B2b.1 cuối tài liệu.

Journal reserve_activation_dispatch chỉ tạo private resource khi actual durable
intent2 đang pending, chưa witness/receipt. Global owner lease và resource-root/
lock phải protected, distinct directory/same filesystem. Max4 attempt resources,
mỗi file4096B physical extent; immutable manifest bind intent SHA/op/generation
và actual dir/lock/file IDs. Private ctor resource giữ actual FDs/locks; getter
ID/cap/published không là signature/boot/source/readers/reset hoặc NOR grant.

Resource source nằm ngoài journal closed namespace. Factory ghi canonical
marker, truncate về marker bytes rồi reserve beyond EOF bằng FALLOC_FL_KEEP_SIZE,
sync file/locks/dir trước cấp resource. Pre-send kiểm lại manifest/marker/extent,
không ghi/truncate/cấp phát lại, chỉ sync và atomic no-replace move sang
activation-N-receipt.next. Destination directory sync trước source directory;
return published mới cho Parent send. Existing witness vẫn already_recorded/
observe-only. Bỏ data extent bằng truncate0 trước receipt đã được thay bằng
overwrite đầy đủ rồi truncate cuối; payload≤4096 nên dùng extent đã giữ. Marker
bytes/schema2 và receipt1 không đổi; không nhận format readability là proof
capacity-aware recovery backend trên mọi retained slot.

Theo [Linux fallocate(2)](https://www.man7.org/linux/man-pages/man2/fallocate.2.html),
KEEP_SIZE cho phép preallocate beyond EOF mà không đổi logical length. Native
test đã kiểm st_blocks và original inode ở receipt-created boundary; fsync/
process-death không tự chứng minh power-cut/storage HIL. Board/kernel/filesystem
và actual retained recovery helpers còn phải kiểm riêng trước production claim.

Unpublished source/pending manifest chỉ được resume dưới actual no-witness
intent2 +global lease/protected namespace/expected prefix. Committed manifest
không overwrite, missing source khi manifest tồn tại không tạo inode mới;
foreign/alias/mode/root/intent/unknown/quota fail closed. Sau witness move không
xin resource/grant mới; inspect/reconcile actual NOR. Resource-root namespace
retention và reset/GC còn global owner; inode IDs không là anti-reuse token.

ConfigGateOptions required mode cần dispatch directory/lease pair trước effect,
reserve sau durable intent trước Gate; pre-send truyền typed resource. Default
lab legacy path không có whole-job capacity guarantee. Actual lease/provider
vẫn default-deny, không bật Root COW CLI. Chưa ARM/QEMU256MiB/haiWAN-LAN/NOR/
power-cut/board/newCI/Git, tunnel sau.

Resource chỉ được trả khi duplicate đầy đủ các descriptor owner/lease. Kiểm
named inode lại sau file sync, trước move và sau sync hai directory; cùng bytes
nhưng đổi inode không đạt. Đường required truyền resource tới complete_activation
để kiểm manifest/owner và chính inode witness hoặc receipt đã commit. Receipt
kiểm named FD ngay trước rename và sau directory sync; fault thay staging ở khe
file_synced không được commit. Đây là protection của component, chưa thay thế
whole-job owner và consumed-resource recovery qua reboot.

## CP1 host và trace

Evidence `build/evidence/dispatch-capacity/attempt3/checkpoint.json` và `uid1/`:
68 source inputs giữ nguyên SHA256 trong lúc chạy. Native incremental build3
targets96,763s,252 test26,133s; Python install contract1/1 trong0,220s. UID163
test22,935s dùng cùng ELF, groups rỗng, không skip. Đây là subset chạy lại,
không cộng vào252 thành415 ca khác nhau. Factory5cuts, rename5cuts, fork/_exit
5cuts, original inode/extents, foreign manifest/root/alias/quota và late file
replacement đều có regression; không dùng process death làm power-cut proof.

Cache SHA256 `960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a`.
ELF root-reader-source `7185d461386434e752b6bbeb5fcd46ed424b2638dc0f53801f0501c7b59c3207`;
trial `1c2e6f05df14f5fdb002ffe501de3cdca2eba2bd8d8d051c80b3c45c9fa7023b`;
install `c1caf0bc0411a36a46d707de655a76b36ecaee8799f81fd0d82b9d9623433d23`.
Attempt1/2 là checkpoint source cũ249/250 test; không dùng thay attempt3.

C từ4.107.325.440B xuống4.067.323.904B, floor4.026.531.840B/growth64MiB
không bị vi phạm. Sau lượt này chưa đủ floor+64MiB cho build mới; không hạ
floor hoặc chạy ASan/image để ép pass. ASan/UBSan phần B2a gom vào CP2 khi đủ
headroom; B1 ASan84 không chứng minh source B2a. QEMU image vẫn cần6GiB, giữ
256MiB/tối đa2WAN-LAN khi có image; chưa bật COW foreground hoặc chốt RL09/P0.

## B2b.1 — reopen và receipt đã ghi đủ

reopen_activation_dispatch chỉ open existing files dưới actual global lease,
không allocate/write/sync/sửa ledger. Committed manifest phải exact canonical
bytes từ actual intent/root/lock/file IDs, không có manifest.next. Resource ở
đúng một private source, witness hoặc receipt; không có duplicate hoặc thiếu
inode. Private source chỉ canonical marker và đủ extent; marker/partial witness
cũng phải đủ extent. Full canonical staged/committed receipt matching intent
được đánh dấu consumed, capacity_bytes=0. Getter là state mô tả, không authority
hoặc cam kết inode chưa đổi; dùng resource phải kiểm actual FD/path/manifest.

complete_activation với typed resource và canonical full receipt ở staging
kiểm conclusive readback cùng outcome rồi chỉ sync+rename original FD; giữ
raw bytes, mtime, boot và recovered lịch sử. Không rewrite để gắn boot mới;
record lịch sử không là observation hiện tại. Committed receipt cũng chỉ được
trả sau conclusive observation cùng outcome. Nếu marker/partial, cần actual
extent và readback trước overwrite. Không truncate khi write đã tăng EOF đúng
chiều dài; chỉ rút ngắn khi cần. Byte readback trước/sau rename, identity và
global/resource leases được kiểm lại. Legacy call không có resource giữ policy
receipt/recovered cũ; không nâng schema hoặc tự GC ledger.

Root inspection nhận ConfigGateOptions, reject missing/half FD pair trước
native access. Required/reserved paths dùng cả hai pinned FileView capability,
ngoài install reader-floor hiện có. activate chuyển sang inspect phải giữ nguyên
options. No-grant private resource còn nguyên có thể move cùng inode để chốt
receipt unchanged từ actual readback, không Parent send; partial/pre-manifest
private state vẫn recovery-required, không tự tạo lại.

Capability tách bằng PT_NOTE type0x53424b44/name SBKEDGE, exact body
`sbk.edge.qemu.dispatch-capacity:1`. Nó không tăng record version. FileView chỉ
nhận từ actual helper đầy đủ hash/size/note/protection và pinned identities;
RPC/metadata boolean không cấp capability. Unknown body unsupported; duplicate,
empty hoặc oversized descriptor reject. Base-note-only extractor bỏ qua type
mới. Trong batch này chỉ unit fixture emit note bằng macro test riêng; native
helpers chưa advertise vì foreground/global job/health chưa nối đủ. Vì vậy
required COW trên native pair hiện vẫn deny, không công bố native rollout pass.

Regression mới: read-only private reopen/no-effect boot, fork death5cuts lúc
receipt, readonly-finish5cuts/giữ mtime+raw bytes, missing/foreign/alias/extent/
duplicate journal and private state, conclusive readback/quiescence, FD pair,
whole-helper capability binding/unknown/duplicate/bounds. ASan/full matrix gom
CP2; QEMU6GiB gate giữ nguyên, chưa chạy image mới cho source này.

## CP1 B2b.1 host ngày04/12/2026

Evidence `build/evidence/dispatch-consumed-recovery/attempt2/` và `uid1/`:
68source hashes giữ nguyên, incremental3targets129,510s; **271/271 native**
17,382s; install contract **1/1**,0,220s. UID/GID65534/groups rỗng **193/193**
15,245s, không skip và cùng ELF.193 là subset chạy lại, không cộng thành464
test riêng.19case mới gồm fork receipt5cuts, readonly finish5cuts, no-effect/
partial/foreign/FD và ELF capability; old dispatch/install/reader regressions
cùng target vẫn đạt. Attempt1 chỉ preflight bị chặn, chưa compile/test.

Cache SHA `960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a`;
ELF source-tests `cf268c06a59a6c538d789d91d31e7beb5cbec4a5e1419d5d81a375052e961ea2`;
trial `967d9a6379abc746e4dc1b2a33792fe11ac1fdc6253b7092c251aa22fb69f026`;
install `069c096e6a46317909315ae50af9c2fbd5f3b5f62e4f00cac42e5f33757ca5b9`.
compile-commands.json pin actual3fixture compile entries/test macro; elf-notes.json
đọc PT_NOTE trên đúng ELF SHA: fixture có0x53424b44/capacity1, trial không có,
install không có SBKEDGE notes. Không lấy byte string có trong executable hoặc
compile flag riêng làm bằng chứng backend production đã advertise.

Native disk guard floor3,75GiB/growth512MiB không dừng; C trước13.535.535.104B,
sau13.530.718.208B. Sau compact đủ headroom, chưa chạy Release/ASan/TSan/ARM/
QEMU/NOR/power-cut/HIL/board hoặc newCI/Git. B2b.1 chỉ khép component; health
record reservation, global job/source/readers/reset/actual installed binding,
native issuer/foreground và R→W rollout vẫn mở. Không gạch RL09/P0.
