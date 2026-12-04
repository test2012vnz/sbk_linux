# Native fixed-slot dispatch protocol2

Ngày04/12/2026, triển khai theo [plan](ota-fixed-slot-dispatch-plan.md).
Component đã đạt CP1 host; kết quả thực tế ghi ở cuối. Người dùng yêu cầu
hoàn tất mục này rồi tạm dừng. Chưa bật CLI/profile/capability note cho image,
chưa triển khai global Root owner hoặc coi CP1 là Parent/COW/QEMU/HIL pass.

## Profile và ownership

`rauc_journal_slots::Publisher::Profile::dispatch_v2` là explicit profile mới.
`request(scope,count,profile)` dành riêng `journal-dispatch-marker` và
`journal-dispatch-receipt`,4096payload byte mỗi key. Generic pool tối đa124 để
giữ trần127data+manifest. Profile1 giữ nguyên request/binding v1 và deny writer2;
profile2 dùng binding version2, không tự migrate hoặc reinterpret profile1.
Generic publisher không thể dùng hai key này hoặc publish terminal2/.next.

Store chuẩn bị actual files/extent trước install; adapter bind full scope và
actual journal root/lock như [journal adapter](native-journal-fixed-slots.md).
Marker/receipt giữ original inode riêng, không in-place overwrite, rename,
tạo tên nonce hoặc cấp phát thay thế sau reserve. Payload/capture vẫn bounded.

`rauc_record_publication::DispatchResource` có constructor private chỉ concrete
slot adapter được mint. Không derive fake resource từ JSON/inventory hoặc
always-true lease. Native `Journal::open_mapped_dispatch(generation,recovering,
work)` nhận actual resource, recheck journal descriptors/lease/UID/GID và exact
intent. Hai inventory identities là thông tin resource, không effect permit.
Handle giữ liveness anchor; adapter hủy làm handle fail closed thay vì dereference
raw dangling owner. Stop/session invalidation cũng chặn operation. Getter
published/consumed/capacity chỉ là cached observations cho diagnostics.

`file_device/inode` của DispatchReservation trỏ marker; `receipt_file_*` là
inode riêng. Legacy raw reservation vẫn cùng inode cho hai phase. Mapped
capacity_bytes báo remaining payload8192→4096→0, chưa gồm80byte outer envelope
mỗi record và không tự chứng minh capacity/permission tại thời điểm gọi.
Old raw-bank FD APIs vẫn deny mapped backend, không bỏ qua FD caller cung cấp.

## Thứ tự và phục hồi

1. Native activation intent2 đã durable và bind verified installation.
2. Open actual resource; kiểm strict unused extent. Trước marker, kiểm lại
   ownership/intent/space/actual unused extent và caller work context.
3. Write marker bằng RootJobRecordSession.put, fsync/close/directory confirmation
   thành công rồi đọc lại đúng scope. Chỉ sau return published thì caller có
   thể tiếp tục tới native guard kiểm nguồn/NOR/deadline và Parent grant.
4. Readback/quiescence hợp lệ mới cho terminal receipt vào dedicated inode.
   Receipt có immutable intent hash/observed outcome như codec protocol2 cũ.
   Retry confirm cùng bytes; lỗi sync không được trả thành công.

Work gồm steady-clock deadline, stop token và borrowed admission callback.
Chỉ dùng trong từng call, không giữ admission_context trong resource lifetime.
Header storage publication chỉ phụ thuộc platform và lightweight standard
types; conversion sang storage::FileOperation nằm trong slot adapter.

Adapter project exact marker thành `activation-N-receipt.next`. Marker tồn tại
khi chưa có receipt khiến recovery policy observe-only kể cả chưa gửi grant
hoặc mất ACK. Khi có bound complete receipt, logical view ẩn .next nhưng vẫn
giữ cả marker/receipt physical để audit. Receipt thiếu marker, sai intent,
duplicate raw/generic logical name, partial envelope hoặc unknown record đều
bị từ chối. Không xóa evidence hoặc suy partial/zero đơn độc thành no-effect.

Native complete_activation của profile2 yêu cầu concrete resource và durable
marker cho cả outcome unchanged. No-effect recovery cần actual quiescence rồi
publish marker trước terminal; marker này không gửi grant. Intent không marker
chỉ được retry theo native same-boot/source/reset/readers/window lineage đã có;
storage resource không cấp lineage đó. Callback cut ở adapter chỉ báo sau
directory confirmation, không bịa điểm create/rename hoặc giữa fsync.

## Phạm vi nghiệm thu

Host tests dùng real DurableFiles/extent/inodes, native codecs/Journal/recovery
policy, failure injection và actual writer child exit. Callback continuation
test chỉ chứng minh local return ordering; không phải live Parent grant hay
ghi NOR. Fork test giữ inherited journal owner description ở parent, không là
mất điện hoặc toàn hệ thống owner death. Không nhận host component thành QEMU
A/B, COW foreground hoặc board test. Reader-first/native guard foreground/
global owner+Manager broker/retention/rollover vẫn là bước sau khi người dùng
tiếp tục; CLI đang dùng mode cũ chưa được enable profile mới.

## Checkpoint

`build/evidence/fixed-slot-dispatch/native1/` giữ build failure: common
publication header kéo storage include vào legacy install helper không có
dependency đó. Đã tách lightweight Work/context ở đúng tầng, không thêm
dependency storage cho mọi helper để che lỗi. Native2 terminal exit0:
371Journal tests/no skip,37mapped subset UID/GID65534/groups rỗng đạt/no skip;
ba default legacy LAB actors build thành công (không chạy MTD/NOR trên host).
9steps139,289s; XML62,566s/UID20,779s.831observed source inputs unchanged,
baseline4ELFs copy/verify D trước overwrite. Native cache
960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a;
test ELF72256e7b88f5bb7140882c55d4f42babadbc39833c139caa22966aeeac40add8.
LAB installc93e9607fe24c75cd0f0afa8807bb141b4f665672180e2978c3ba7551750a89f;
health1a4119da67be0a48e395e92ceeb7331d7dd7b37c78791190cc68546a7feaa9bb;
triale94285d1753a892acc72f3a7e8417f0be058d1a703bc163bbc866acd46790f40.
ASan1 terminal exit0:278journal/mapped cases đạt, không skip hoặc sanitizer
diagnostic.3steps121,161s; XML153,143s, wrapper153,696s.831observed inputs
unchanged;3actual TUs của test target có -fsanitize=address,undefined, leak
detection/halt-on-error bật. Không nhận selector compile-commands là full
external dependency closure. ASan cache
9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9;
test ELF9f1ff0d3e6200f6174be9d17b7a64fc42e3cd73caf8bcb53d2fb611de95e3b8f;
runner9ea794c29e3e5891a30e0495c4de24d24c953f01ac57425612aa3a719855f8f3.
Native runner
de5f790b41982b605db93a6ea9333d491a1581ba645f21faefa9fc77de9520d1 được giữ
tại native-checkpoint-runner.py trước sửa selector compile-commands cho đúng
ba TUs của test target (note.cpp còn được compile cho các actors/W variants).
Store/platform source không đổi, tái dùng store34 và platform54 từ checkpoint
trước theo exact inputs/artifacts, không chạy full matrix.
Readonly audit sau native2 xác nhận actual store ELF Debuge90f3417… và
ASandc4914d9… khớp checkpoint cũ; chỉ4observed source đổi (Journal, publication,
slot adapter và native test TU), không thuộc store/platform target.
`reused-store-audit.json` giữ full hashes/comparison, không ghi thành new pass.

Native C8.895.049.728→8.892.575.744B; ASan8.865.447.936→8.841.154.560B,
floor6GiB/growth1GiB không bị kích hoạt. Không timeout/forced cleanup, không
còn live build/test handle. UID/ASan là rerun subsets của371native, không cộng
thành số distinct tests. Chưa ARM/newQEMU/CI/Git/live Parent hoặc production.

Đã tạm dừng theo yêu cầu sau checkpoint này. Khi tiếp tục, dùng global owner
composition plan để nối actual install/source/reset/readers/metadata và native
Manager/Root broker, rồi mới enable mapped foreground/reader-first rollout và
kiểm QEMU256MiB/hai WAN-LAN/cuts/COW/fallback. Không đánh dấu RL09 hoàn thành
từ checkpoint storage dispatch này; không tự commit/push phần dirty hiện có.
