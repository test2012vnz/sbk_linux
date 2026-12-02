# U3D5B — signed installed-image boot và LAB trial/fallback

Ngày02/12/2026, [plan](ota-installed-boot-trial-plan.md)/[technical](ota-installed-boot-trial.md).
Chốt evidence cho activation/installed-image boot/LAB probation/confirmation/natural
fallback/cold restart. U3D/P0 và full production admission vẫn mở.

## Source và kiểm thử

`build/evidence/ota-u3d5b-installed-trial/r1/verification.json` khóa643 inputs SHA256
`e9e1a0147391d9a9da3aef3288981588f2af6c0fa3952c409a858882440bf7d1`.
HEAD7be9156 là nền dirty worktree, không commit mới. Common Instance/private
install support được extract dùng chung; new journal v3 nhận riêng hai action B,
v2 giữ action cũ, wire guard vẫn3. Trusted installer lease FD8 được kiểm thực sau
exec; Mark-only giữ UID riêng/cap0/NNP và không nhận lease/SYS_ADMIN.

Native incremental43,776s/ARM51,692s song song,21 C++ cases và20 Python cases qua
5 CTest đạt, shell syntax đạt, không skip. Cả nhóm build/test đạt lượt r1; reuse
U-Boot/RAUC/sysroot/guard tool đúng inputs, không full matrix sau từng file.

## Actual QEMU và độc lập

Hai scenario riêng, mỗi VM RAM256MiB/hai Ethernet WAN/LAN. Candidate init/mode
được ký trước install, B chỉ được RAUC ghi trong guest; host không tráo image hoặc
setenv sau initial bootstrap.

| Scenario | Slot sequence và bootloader counters | Kết quả |
| --- | --- | --- |
| Confirm109,072s | A(A2/B0) → B(A2/B0), Mark-good B3 → cold B(A2/B2) | Fresh LAB probation rồi scoped Mark/readback/receipt; cold boot không write lại |
| Fallback106,814s | A(A2/B0) → B(A2/B0), không confirm → A(A1/B0) → cold A(A0/B0) | Natural fallback qua U-Boot, không host chuyển slot |

Mọi boot có UUID mới, native root/canonical slot/serial/NOR khớp UART. Wrong CA và
payload tamper vẫn bị actual installer từ chối. Full O_DIRECT B SHA bằng candidate;
A/boot/payload readonly hashes giữ nguyên. Expired window/foreign SID/duplicate
kiểm ở activation và confirmation, mỗi positive operation dispatch một batch.

Confirm candidate SHA `9cd6b860650c4a69f4a5e55479379b0173d9433bd70f01d2e456738d0a55c9c9`;
fallback candidate SHA `63ae57696b34b06f8b65836a84f95e4c597d4114c7c6bb1fe87d42a1b309e608`.
Hai hash khác nhau vì mode/init fixture nằm trong signed image, không đổi bytes
sau signature để tạo branch. Không nhận fixture đó là signed product manifest.

`independent-audit.json` đọc debugfs readonly: install receipt v1 khớp report,
hai v3 pairs ở confirm/một pair ở fallback, private root0600/nlink1, đúng action/
operation/origin boot/after/deadline≤5s, readback/quiesced/one-effect/observed_exit0.
Journal hashes không đổi sau audit: confirm
`d98fd1ad6e2379bc4e6ba0c4ece6296e597dc4497b706bea66abe4b5130647c0`, fallback
`af5f6c27dd0990f4aa84d3e1f77565a328fb2a81610d3de473e30022bf04362a`.
Source/artifact/closure/modules đều không đổi. Audit không coi receipt.after bằng
final NOR sau bootloader đã giảm counter; UART/native/final CRC/marker checks là
bằng chứng riêng cho các bước boot hợp lệ.

## Compatibility và phần còn mở

`legacy/verification.json` dùng cùng643 inputs, QEMU75,586s đạt Mark-A/journal v2,
bảy denial/hai actual owner crash/recovery cases và B→A→A. Default A vẫn đúng sau
refactor. Chưa actual owner-crash/reply-loss v3 mới; không lấy codec pass/v2 fault
pass thay test đó. Mọi build/QEMU/audit job terminal0/reaped.

LAB probation chỉ native boot/root/image observations2s, chưa full-app health,
protected release/catalog/job/maintenance admission hoặc config-data pairing.
Cold historical read không tự cấp grant mới; production mỗi boot healthy phải
có fresh health confirmation để tránh hết counter. Fallback LAB kết thúc A0 và
không chứng minh nhiều reboot ổn định. Kernel còn trên shared boot disk, chưa
paired kernel/rootfs update/rollback. Những mục này phải nối ở nhóm C, không mở
main install authority từ các flag LAB đã đạt.

Powercut/redundant NOR/board/HIL/tunnel còn để sau; C4C2 SIGCONT reliability vẫn mở.
Chưa full Debug/Release/ASan/TSan/hosted CI/commit/push mới, chưa full-gateway peak
RAM. Không host block/mount writes hoặc user UI/AGENTS changes. Giữ mục tiêu đầy
đủ U3D/P0 và [plan B/C](ota-installed-boot-trial-plan.md).
