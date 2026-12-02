# U3D5B — installed image boot/trial LAB

Ngày02/12/2026, nhóm activation/confirm/fallback theo [plan](ota-installed-boot-trial-plan.md)
đã đạt native/ARM và actual QEMU, [checkpoint](ota-installed-boot-trial-checkpoint.md).
Giữ A/source639 pass riêng, main production admission=false.

RAUC Instance private được dùng chung cho primary-A legacy, activation B và
confirmation B. Journal v2 chỉ nhận action cũ, v3 chỉ nhận primary-B/confirm-B;
không auto migrate hoặc trộn tuple khác version. Wire guard vẫn v3, original
window/pidfd/full-sector preimage/postimage/tail và quiescence giữ nguyên.
Mark-only UID/SID riêng/cap0/NNP; trusted installer Root/mount capability phải
quiesce trước activation, actual FD8 lease được kiểm sau exec. Mark-only không
nhận lease và không giữ SYS_ADMIN.

Root trial coordinator đọc protected strict install receipt v1, đối chiếu actual
O_DIRECT A/B device hashes, native boot/root/NOR và operation lineage. A activation
còn đối chiếu readonly policy; B dùng receipt của install ở boot A trước. Native
probation2s chỉ là LAB fixture, chưa bốn service/full-app health hoặc protected
production release/catalog/job admission. Không nhận grant bool từ client.

Signed runner explicit --trial confirm|fallback cần trial ELF/guard launcher.
Candidate init/mode được đóng vào image trước ký, không host đổi B sau install.
Activation B cho một lần thử; thiếu confirm thì B0 và U-Boot tự boot A. Positive
LAB probation mới actual Mark-good B3, cold restart B2 chỉ đọc historical tuple,
không confirm lại. Expired/foreign-SID/duplicate gates dùng đường Root chung.

Giữ RAM256MiB/hai Ethernet WAN/LAN, private keys không stage.21 C++/20 Python đạt,
native/ARM một nhóm incremental43,776s/51,692s. QEMU confirm109,072s đạt A→B→cold B;
fallback106,814s đạt A→B→A→cold A bằng counters thật, không host sửa slot sau install.
Independent debugfs kiểm install receipt và ba v3 intent/receipt pairs, Root0600/
nlink1, original boot/op/deadline/one-effect. Image B/A/boot/payload hashes khớp.

Legacy75,586s với cùng source mới đạt default Mark-A/journal v2, bảy denial/hai
owner-crash cases qua B→A→A. Đây là compatibility/recovery evidence v2; không đổi
thành actual owner-crash/reply-loss v3 mới. Recovery codec đã giữ version của intent;
actual new-action crash/reply-loss và strict filesystem fault matrix còn mở.

Cold test B không ghi lại chỉ để chứng minh historical receipt không tự cấp grant.
Đó chưa là production boot-health policy: mỗi boot healthy cần fresh health/grant
mới để reset counter, không dùng receipt cũ; fallback A cũng cần health confirmation.
LAB fallback kết thúc ở A_LEFT0, không chứng minh reboot vô hạn. Nhóm C phải kiểm
nhiều reboot liên tiếp với four-service health và config/data pair thật.

Chưa powercut/redundant environment, production isolation/full-app config-data pair
hoặc board. Kernel hiện vẫn shared immutable boot disk; chưa rollback kernel cùng
rootfs. Nhóm C phải chốt kernel/rootfs pairing/layout thay vì cho candidate đổi ABI
âm thầm. Build/test gom cả nhóm; không full matrix mỗi file.
