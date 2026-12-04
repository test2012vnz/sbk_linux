# Archive cohort QEMU cũ để giữ dung lượng phát triển

Ngày04/12/2026, tiếp tục phạm vi dọn build/WSL đã được người dùng ủy quyền.
B2b.1 preflight đo C4.021.714.944B, thiếu floor3,75GiB+64MiB; chưa compile.
Không hạ native/image gate. Kiểm kê thấy /var/tmp khoảng52,35GB allocation,
Debug7,55GB/ASan9,90GB và nhiều cohort QEMU đã dừng. Giữ cache để không buộc
build lại toàn bộ; chuyển cohort cũ sang archive có kiểm tra trên ổ D.

## Phạm vi và an toàn

Chỉ sáu absolute roots dưới /var/tmp: sbk-edge-generation-fallback-r1, -r3,
-r5, -r6, -r7, -r8. Không dùng glob hoặc suy tên từ input người dùng. Root
phải directory thực, resolve đúng /var/tmp/name, không mountpoint/symlink.
Không có tiến trình/open FD/maps/cwd/loop backing tham chiếu. R4 được giữ vì
còn là input protected của checkpoint trước; R9, candidate-reader-r7/r9,
generation-v5-r7, pre-confirm source, caches Debug/ASan/TSan/ARM và source repo
không bị retire. File chứng cứ cũ không bị sửa để nhận kết quả khác.

Archive ở build/archives/ota-cohorts-2026-12-04 trên D, dưới build ignored.
Không upload hoặc Git add archive. GNU tar PAX/sparse và gzip -1 streaming:
không tạo bản raw/tar tạm ở C. Lưu mọi regular payload, symlink/hardlink,
uid/gid/mode/mtime/size và SHA256, không chỉ giữ log/manifest thay actual image.
Kiểm toàn bộ archive qua streaming readback +compressed SHA256, source identity/
size/mtime/ctime và namespace nguyên vẹn. Không đánh đồng dev/inode của file
host sau restore với identity bên trong image; logical bytes của image giữ SHA.

Ba bước tách rời: inventory/hash source và protected current29files; archive+
verify toàn bộ sáu roots; chỉ retire sau mọi archive verified, source stat tree
và29protected hashes còn khớp, không live references. Linux fd-safe rmtree chỉ
trên resolved whitelist; không theo symlink, không block device/NOR/board.
Sau retire kiểm protected hashes và archive hashes lại. Nếu bất kỳ bước lỗi,
không xóa source chưa được verify; archive partial không nhận là backup pass.

Script/evidence: build/evidence/wsl-cohort-archive-2026-12-04/cohorts.py,
inventory.json, archives.json, retirement.json. Đây là filesystem housekeeping,
không build hoặc test OTA. D giữ emergency floor16GiB; C floor2GiB cho chính
streaming housekeeping, không dùng mốc này để cho phép build/QEMU. Native
floor3,75GiB+64MiB và image6GiB giữ nguyên.

## Phục hồi và dung lượng Windows

Archive manifest ghi original root, member metadata/SHA và compressed SHA.
Khi cần rerun cohort cũ, kiểm archive SHA trước, đảm bảo original root chưa tồn
tại và đủ chỗ rồi dùng GNU tar -xpf ARCHIVE.tar.gz --gzip --same-owner
--keep-old-files -C /var/tmp. Chỉ restore archive tự tạo đã verify, không giải
nén vào tree đang chạy; không dùng artifact cũ làm proof source mới.

Retire trả allocation về ext4, chưa phải Windows reclaim. Optimize-VHD cần
token Windows Administrator thực; agent hiện không có. Sau archive sẽ báo
actual bytes và yêu cầu compact bằng script đã có nếu còn cần; không tự di
chuyển distro, xóa VHDX, đổi sparse setting hoặc nâng/giảm disk gate.

Inventory đã đạt5694entries,11.344.322.560B allocation ext4 (~10,57GiB),
17.166.310.871B logical regular bytes;29protected files được snapshot. Kiểm
xattrs toàn bộ5694entries: không có, lưu extended-attributes.json; script chặn
nếu xuất hiện xattrs chưa có preservation codec. Mọi regular file nlink1,
không shared hardlink làm sai accounting.

## Checkpoint thực tế

Sáu archive sparse PAX/gzip -1 đã verify đủ5694member, payload SHA256/size và
uid/gid/mode/mtime/symlink targets, tổng4.125.893.260B (~3,84GiB) trên D.
Retire terminal exit0: ext4 free970.498.248.704→981.842.571.264B, tăng chính
xác11.344.322.560B (~10,57GiB). Sáu original roots đã absent.29protected hashes
và sáu compressed archive SHA256 đều khớp sau retire; không có compiler/QEMU/
tar/gzip live lúc kiểm cuối. Hai helper Python AST syntax đạt;68source inputs
B2b.1 vẫn khớp preflight, không có compile/test ứng dụng mới.

C cuối4.022.829.056B, lần kiểm Windows tiếp4.021.706.752B, chưa tăng do VHDX
dense chưa compact. Không ghi đây là Windows reclaim. before-compact.json pin
retirement SHA,68source hashes, helper hashes và danh sách compact reports cũ;
verify_after_compact.py đòi report complete mới, rootfs rw,29protected hashes/
sáu archive hashes và source nguyên vẹn trước cho build tiếp. Giữ original
compact script, không đổi VHDX setting hoặc distro registration.

Để trả phần vừa retire về Windows C, sau khi đóng công việc WSL khác, cần
người dùng chạy trong Windows PowerShell **Run as administrator**:

```powershell
wsl.exe -d Ubuntu-24.04 -u root --exec /usr/sbin/fstrim -v /
wsl.exe --terminate Ubuntu-24.04
& 'D:\Project\code_linux_v2\build\evidence\wsl-headroom-2026-12-04\compact-ubuntu.ps1'
```

Optimize-VHD yêu cầu token Windows Administrator thực, phiên Codex không có;
không tự nâng UAC. Trong lúc chờ người dùng hoàn tất, agent không gọi WSL.
Chưa có report compact mới, chưa nhận native/image gate đã đủ hoặc B2b.1 pass.

## Người dùng tiếp tục sau compact

Report mới compact-status-20261204-123612.json state complete: VHDX từ
55.123.640.320 xuống45.569.015.808B, giảm9.554.624.512B (~8,90GiB). C trong
report4.106.723.328→13.641.097.216B; actual Windows lúc tiếp tục13.558.370.304B.
Đã có external completion, có thể mở WSL để verify trước build. Lần đầu helper
dừng vì Windows PowerShell ghi UTF-8 BOM; sửa riêng cách đọc compact report
bằng utf-8-sig và ghi SHA helper vào report mới. Không sửa report đầu vào hoặc
lấy syntax/compact pass làm proof application tests; integrity verify đang chạy.

Verify terminal exit0: rootfs rw,29protected files, sáu archive SHA256 và68
source inputs đều nguyên vẹn. C13.528.260.608B, native/image gates đủ. Evidence
post-compact-verification.json, helper SHA
4936d3c3c3e528d9cd3d086ad3f9f0713550733e0668709736be6f12bc5a6564.
Blocker compact đã được giải quyết; chưa application tests/B2b.1 pass từ đây.
