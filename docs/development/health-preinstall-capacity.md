# Health capacity trước cài slot — hành vi hiện tại

Ngày04/12/2026. [Plan](ota-health-preinstall-plan.md),
[bank/session và journal](health-capacity.md). Component storage, chưa whole-job
OTA authority hoặc boot/power-cut evidence. CP1 host snapshot cuối đạt326native,
UID248 và5actor contract cases. Attempt1 đạt323native+5actor contracts trước
review namespace stage/binding và actual process-death regressions.
Attempt2 build installer đạt, unit compile dừng vì hai EXPECT_THROW cùng dòng
tạo duplicate GTest label. Đã tách dòng, không sửa application behavior; giữ
evidence fail và tiếp tục incremental, không lấy attempt1 cho source mới.

Native generation installer chạy candidate gate như cũ; candidate-only trả về
trước mọi allocation. Sau candidate compatible, tạo private0700 sibling
`/state/health-capacity-<generation>` +owner.lock0600, sync parent; reserve bank
4sessions, trước disarm. Mỗi session6inodes, tổng144KiB, thêm64KiB cho manifest
health tương lai. Một immutable bounded preallocation ledger được ghi/sync/
no-replace trước khi trả handle. Đây không phải bảo đảm directory metadata khi
filesystem full; global namespace/floor/fencing còn phải nối.

`preallocate` kiểm actual Journal next generation sạch, no staging/pending
disarm, required disarm policy và quota gồm6install/activation entries cùng
health budget. Request bind job/release/boot/gen/images/bundle/policy/inventory.
Pre-disarm stamp cho phép target còn attempts; template chỉ validate các trường
install, **không là actual post-disarm intent**. Actual before được lưu riêng,
seal đối chiếu với actual durable disarm.before, actual installed request và
installed receipt thành công/non-recovered. Không suy authority từ template.

`check_pending` đối chiếu inode gốc và EOF0 của các file chưa ghi. FIEMAP phải
xác nhận extent phủ đúng dải bytes đã reserve. Các block ngoài dải này không
bù được phần thiếu hụt. Native installer giữ descriptor của `/state` và kiểm
lại tên `health-capacity-<generation>` cùng journal/owner lock trước disarm,
sát cấp quyền ghi NOR và ngay trước install dispatch. `reopen_preallocated`
chỉ open/check existing namespace, bounded canonical ledger/root/lock/file IDs;
không create/fallocate hoặc sửa missing/foreign/partial evidence.

`seal_installed` dùng chính manifest inode64KiB đã cấp; kiểm actual completed
install và chưa activation, prefix-only resume expected final bytes, fsync,
no-replace rename và parent sync. Không cấp lại inode/extent sau install. Khi
đã seal, `Bank::reopen` đọc manifest version2 chứa SHA preallocation ledger,
so original manifest ID và actual installed scope. Health binding/publication
và wire records giữ B2b.2. Version1 cũ vẫn đọc, nhưng không được coi đã reserve
trước install. Legacy `reserve` từ chối namespace preallocated để tránh fallback.

Trong fixture native, Bank có thể reserve trước disarm, seal và mở lại với
journal fixed-slot. Bank giữ cùng publisher bằng shared ownership để kiểm
install/receipt. Mapped publisher mượn qua raw pointer không đủ lifetime để
mở Bank. Khi store dừng, Bank từ chối kiểm lại tài nguyên.
Trước khi tạo Bank, mapped publisher xác minh cùng install plan, đủ fixed
slots cho disarm/install/activation và original extent của các slot chưa dùng.
Kiểm lại với số record còn thiếu khi chốt, mở lại hoặc kiểm pending Bank.
Journal bật fallback giữ thêm tám generic slots trước khi tạo Bank, để đủ ba
quan sát theo giới hạn boot và giữ biên dung lượng cho lần ghi cuối.
Mapped preflight cũng tính quota 123 tên của fallback từ journal hiện có,
các record install còn thiếu và các role sẽ công bố. Mỗi health session tối
đa bốn tên ở journal: intent, plan, một terminal và tối đa một last-good.
Binding nằm trong Bank. Admission do foreground giữ cần ngân sách riêng.
Thiếu slot hoặc mất extent làm lượt gọi bị từ chối; các tệp đã reserve và
ledger đã publish được giữ để phục hồi.

Mapped health session đọc install/activation qua fixed-slot publisher và viết
payload vào inode Bank đã dự trữ. Sau `fsync` inode, chính publisher thực hiện
một lần chuyển `no-replace` từ Bank vào tên đích trong journal. Publisher kiểm
owner lock, inode nguồn, nội dung và phạm vi generation, rồi đối chiếu toàn bộ
inode và bytes của tệp trong journal trước và sau khi chuyển. Chỉ chấp nhận
đúng một inode mới tại tên đích sau khi sync cả hai thư mục. Một lượt bị gián
đoạn sau rename làm view hiện tại từ chối phục vụ. Reopen kiểm lại manifest
và inode gốc trước khi xác nhận durability của tệp đã chuyển. Không nhận stage
`.next` từ layout named-file khi dùng writer mapped này.
Bank với mapped journal yêu cầu mount ID của hai directory FD trùng nhau
ngay khi mở Bank và trước rename. `statx(STATX_MNT_ID)` phân biệt các bind
mount có cùng `st_dev`. Mount khác hoặc thiếu thông tin mount làm đường mapped
từ chối. Yêu cầu này áp dụng cho mapped writer; mode5 dùng layout hiện tại.
VMware đã kiểm hai bind mount của cùng inode trả `EXDEV` khi rename. Source
hiện tại đạt 110/110 ca focused, 2/2 actor contracts và 381/381 ca full journal
với quyền đọc giới hạn. Báo cáo tại `build/evidence/mapped-health-mount/attempt2/`.

Kiểm dung lượng thư mục trên Ubuntu VMware dùng hai file ảnh ext4 16 MiB,
block 1 KiB, journal ban đầu dài 1 KiB và Bank có inode đã ghi 4 KiB. Khi ảnh
hết block và còn 4.061 inode trống, `debugfs` báo thiếu block lúc thêm tên
receipt dài dù payload dài 0 byte. Tên mới vắng mặt và inode Bank vẫn giữ
nguyên. Ảnh đối chứng nhận cùng tên và journal tăng từ 1 KiB lên 2 KiB. Báo
cáo tại `build/evidence/mapped-health-directory-space/attempt4/`. Đây là thử
nghiệm trên file ảnh qua `debugfs`; bài nghiệm thu `renameat2` của actor khi
filesystem đang mount còn mở.

Cách ghép này giữ nguyên format record và chỉ được gọi qua publisher đã nối
trong fixture native. Việc rename vẫn có thể cần directory metadata, nên chưa
chứng minh khả năng tiếp tục khi filesystem đã đầy. Generation installer và
mode5 mặc định vẫn dùng layout hiện có.

Native generation install thêm event field `health_capacity_sessions`; mode/
CLI cũ giữ nguyên, chưa advertise health/whole-job capability trên ELF. Bank
ở checkpoint preinstall chưa được nối vào native health foreground; bước nối
[mode5 và checkpoint hiện tại](native-health-capacity.md) đã có source riêng.
Chưa recovery toàn job nếu crash
sau install receipt/trước seal; global issuer/inspection sẽ phải reopen/seal
thay vì cài lại. COW lease vẫn default-deny. Không thay policy mạng/tunnel.

## CP1 host — snapshot cuối

Evidence `build/evidence/health-preinstall/attempt3/` và`uid1/`.75product source
hashes giữ nguyên trong runner, giữa native/UID và actual ELF inspection.
Incremental4default R targets36,404s (chỉ unit TU/link cần rebuild ở attempt3),
**326/326 native**22,132s. Install contract1/1 đạt0,221s; health-owner contract
4/4 đạt0,729s. Đây là host reject/query/strip/note tests, không native NOR
positive admission. UID/GID65534/groups rỗng **248/248**,19,632s, không skip,
cùng test ELF;248 là subset của326, không574case riêng.

21case mới: early physical capacity/original manifest, installed/disarm scope,
armed-target before stamp, source/manifest loss/replacement, unexpected binding/
parallel stage, full existing health recovery,10exception cuts và2actual fork/
_exit/reopen cases. Process death không là power-cut/filesystem recovery proof.

Actual ELF SHA256:

- source-tests: 42a452da77ed741b95da5eacaf3560eb79f5202f6444c7bd9e1dbf0fdda1c7ea
- installer: efe1914d80dac17b3210952e520ff046d3a9a94637ff57457bdaba0da7d3ac1a
- trial: 316cc82efb32d389283f95f0274c6771f9cd85199b97da577365540da7aa10c9
- health-owner: 23006a74d7d5d170e1cc79b9d2a6da7b93e2d2950cd3c65495910750f97e0b43

Cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a;
elf-notes.json và compile-commands.json giữ actual8compile entries. Fixture
dispatch note chỉ ở unit, không native dispatch/health/whole-job advertisement.
Trial/health-owner ELF không đổi nên reuse, không build W variants/images.

Disk guard không dừng, C13.414.535.168→13.379.817.472B, floor3,75GiB và growth
512MiB; không full matrix/ASan/Release/TSan/ARM/QEMU/newCI/commit/push. ASan gom
CP2 khi global flow ghép. Native foreground vẫn chưa dùng bank cho health,
install/dispatch/Root metadata và source/readers/reset/cancellation/floor còn
phải compose trước COW activation. RL09/P0 chưa hoàn thành.
