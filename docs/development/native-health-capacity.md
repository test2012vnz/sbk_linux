# Native health foreground và preinstalled bank

Ngày04/12/2026; [plan](ota-native-health-capacity-plan.md),
[preinstall bank](health-preinstall-capacity.md). CP1 host đạt334native/256UID
và5actor contracts. Không dùng326/248 của mốc trước để nhận pass source này.

Health-owner config version5 dùng generation source và **bắt buộc** preinstalled
health capacity. Shape vẫn format/version/catalog/identity; không fault hook.
Versions1–4 giữ semantics cũ. Chưa đổi image builder/default config hoặc ELF
capability advertisement; chưa positive native/QEMU cho mode5. Native boot/
signed slot images/process/hardware/health/fresh-window/readers và Parent gate
không được thay bằng config hoặc storage proof.

NativeSource mở state directory, existing-only `health-capacity-<generation>`
và owner.lock, required version2 manifest +preallocation binding đúng actual
installed records. Không O_CREAT/fallocate khi reopen, không tạo lại lock hoặc
nhận version1 post-install bank. Giữ duplicate state FD, bank directory/lock,
manifest và role FDs; recheck parent protection/named bank, resource identity/
location/extents trước dùng. Bank destruction chỉ close. Không là source/reset
lease hoặc whole-job namespace ownership.

NativeSource sở hữu bank, mỗi thao tác có local session ngắn hơn bank và Journal
ngắn hơn session. Fresh intent bind trước publish; session mới publish thành
công được giữ trong NativeSource đến hết confirmation, hủy trước bank. Callback
trước grant revalidate bank; sau intent còn kiểm đúng active op và completion
capacity receipt/outcome/last-good. Early health assessment trước intent chỉ
revalidate, chưa là Parent grant. Actual plan/receipt và
last-good dùng original inodes qua Publisher. Recovery dùng committed binding,
không rebind/cấp file khi op thiếu. Native observation và record classification
vẫn do code cũ kiểm; receipt write không tự cấp lại Parent grant.

Recovery ban đầu revalidate bank resources. Preserved-reserved policy ngăn
legacy ungranted intent stage cleanup unlink original inode khi chưa chọn được
session. Pending stage/cancellation chưa hỗ trợ thì dừng giữ evidence; không
xóa để có quota. Completed historical records giữ journal/readers contract,
current bank được kiểm trước quyết định terminal. No-effect plan recovery đi
qua same session; không đi journal version1 tạo file khác.

Mode5 dành generation đã preallocate và rollout có kiểm retained readers;
pending legacy op không có binding không được adopt ngầm. Bank4sessions có
budget hữu hạn; renew/retire sau nhiều boot thuộc global job/cancellation/GC,
chưa được gọi là chạy vô hạn. Admission/fallback records và directory metadata
floor, source/reset/readers/namespace tổng vẫn phải reserve/hold ở global owner.

Checkpoint dùng incremental default R actors +source-tests, native existing-file
tests/UID và host reject/query/strip/note contracts. Host tests của resolver/
publisher không là NativeSource positive (ctor đòi actual ARM guest/boot/images).
CP2 mới ARM/QEMU256MiB/haiWAN-LAN/cold-boot/fallback và sanitizer theo nhóm;
tunnel/board/newCI/Git chưa thực hiện trong component này.

## CP1 host và provenance

Evidence `build/evidence/native-health-capacity/attempt2/`, `uid1/`.
75source hashes unchanged trong runner, UID và inspection. **334/334 native**
35,897s sau incremental4default R targets65,203s (health-owner vàunit TU/link
cần rebuild, các actor còn lại reuse). Install1/1 contract0,219s, health-owner
4/4 contract0,474s. UID/GID65534/groups rỗng **256/256**,37,400s/no skip/cùng
ELF;256 là subset của334, không590cases riêng. Không nhận là actual native
grant, vì host contract chỉ reject/query/strip/note; positive Source cần guest.

8regressions mới: existing-only native bank open, named parent/rename, missing
root/lock/symlink, live lease/unsafe state, reject version1 bank, foreign role,
reserved intent-stage policy, full health publish/reopen/recovery và capacity
lost sau plan. Attempt1 đạt333+5contracts; review thêm active-session hold và
pre-grant recheck +lost-extent regression, attempt2 mới là current snapshot.

SHA256 actual ELF:

- source-tests: 8057bce3c569d636315b26e9f8bce14812e1204056749aac0ce9c2b7efdedb85
- health-owner: 416fc982b38164ce210290cf839540e572b7b4ae742fbe2462bd3204b016cb26
- installer: d7216b2bdaed73fe611aa34a61fb479aab7ad7130620e9b2d54330e2c0bf049e
- trial: 316cc82efb32d389283f95f0274c6771f9cd85199b97da577365540da7aa10c9

Cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
Actual8compile entries và PT_NOTE trong compile-commands.json/elf-notes.json.
Dispatch-capacity note chỉ unit fixture; không native health/whole-job capability
advertisement mới. Native config mode5 source đã nối, chưa image rollout.

Disk guard không dừng, C13.362.151.424→13.357.518.848B; floor3,75GiB/growth
512MiB giữ nguyên. Không full matrix/ASan/Release/TSan/ARM/QEMU/newCI/Git cho
snapshot này. Tái dùng exact UID/ELF inspector runners của health-preinstall,
actual runner SHAs lưu trong checkpoint. Full job source/readers/reset/floor/
namespace/cancellation/admission/fallback resources còn mở; RL09/P0 chưa chốt.
