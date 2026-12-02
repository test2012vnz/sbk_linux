# U3D5A — signed inactive install và independent audit đạt

Ngày02/12/2026, tự triển khai theo [plan](ota-signed-install-plan.md). [Technical](ota-signed-install.md)
phân biệt trusted Root installer LAB với Mark-only unprivileged U3D4B và main
updater admission. Chưa chốt toàn bộ U3D/P0 hoặc cài đặt production.

Evidence `build/evidence/ota-u3d5a-signed-install/r3/verification.json` khóa639
inputs SHA256 `f72bc3c3793b5ec86e62f435d006dd8d07c7a43285221f00bb4817a6a3412cce`.
HEAD7be9156 là nền dirty worktree, chưa commit/push. Native/ARM incremental đạt
10,597s/14,656s;18 C++ cases và20 Python cases trong5 CTest đạt, không skip. Shell/
Python syntax đạt. Firmware/RAUC/toolchain reuse; new module package exact SHA pin.
ARM install helper lúc stage SHA256
`733734affe56355dbba10a3482f01cc393bfd8d98a4d3f898efb1d97d0d6a737`.

## Actual QEMU đã đạt

QEMU r3 chạy41,514s, RAM256MiB/hai Ethernet WAN/LAN. Actual U-Boot chọn A, native
root/serial/cmdline/NOR A2/B0/order A B khớp. RTC PL031 cấp UTC1796173508 tại final
report, không chỉnh clock host hoặc bỏ certificate time verification. dm_verity/
dm_bufio/rtc_pl031 modules đúng kernel6.8, SHA và dependency closure được lưu.

Wrong-CA bundle bị signature-verification failure, B hash unchanged; payload sửa
bị từ chối qua đường verity, B vẫn disabled. Valid signed verity bundle được RAUC
Install ghi thật vào inactive B, không dùng harness raw-copy thay backend. Service
quiesce, full O_DIRECT B readback và host disk SHA cùng bằng candidate
`1c2c4b737a728e7bbb4066532424662b0d5d472e4c7b59620ff2848ba48b50ff`.
A SHA `ef5aaba588347ee9884c7f9839c0e5d1c53396dd1e9b0e486dbe45736a03e90f`
và boot/payload readonly hashes giữ nguyên. Native before/after NOR bằng nhau;
host kiểm CRC/counters/tail. Không activation, counter B giữ0.

Guest fsync receipt trong journal ext4 riêng16MiB, operation
f2471aaa8889d7b7a141681881f76b85, boot f14ced54-e40a-4959-a263-1e19ab03618f.
Max sampled RAUC PSS7908KiB/min MemAvailable159156KiB không là full-gateway/install
peak RAM hoặc board reservation. Chưa trial boot/health/fallback mới.

R1 compile fail do explicit JSON string extraction/extra brace, đã sửa trong helper.
R2 guest install đạt nhưng host binding từ chối buffered A hash khác persisted disk.
R3 dùng aligned64KiB O_DIRECT; host/guest hashes khớp và không bỏ comparison.

## Sự cố môi trường và audit sau phục hồi

Sau tất cả step status0/QEMU report export/source check, driver lỗi EIO khi spawn
git trong WSL. Kiểm Windows thấy C chỉ14.409.728 bytes trống; sau WSL ngừng còn
khoảng48MiB. Lần mở WSL sau báo distribution failed to start/E_FAIL. Chưa chứng minh
độ toàn vẹn artifacts trong VHD sau sự cố; không coi driver terminal1 là test pass
toàn checkpoint hoặc âm thầm chạy lại bộ test.

Windows đọc Git HEAD và đối chiếu639 source với frozen manifest: changed0. Reports,
status/log/input manifest đã xuất sang D còn đọc được. Verification lúc bị chặn ghi
`verification_complete=false`, native postrun artifact hash/debugfs audit pending.
Không tự xóa distro hoặc file cá nhân, không di chuyển WSL hay sửa host block.
Đã đề nghị người dùng giải phóng ít nhất5–10GB ổ C/cho vùng tạm được phép dọn.

Sau khi người dùng yêu cầu dọn artifact, C có lại hơn8GiB trống và WSL mở được.
Đã chạy `python3 -B build/evidence/ota-u3d5a-signed-install/resume_audit.py r3`
chỉ đọc source/artifacts/disks/debugfs.639 source không đổi, staged ELF closure/
kernel modules giữ hash, readonly disks không đổi, B bằng candidate; protected
root0600/nlink1 receipt khớp nguyên tuple/report, quiesced/direct readback. Journal
SHA256 `c72e3598f939dce32c4323559dc6a41b495dd7737a3f9c143411b8e17f4ff11c`.
Native helper SHA `4e0661f9a0a44873ba50f9bbf3207fcf433a2b4c2f0a537824988720ba56caad`;
ARM SHA giữ đúng lúc stage. Verification_complete=true; original driver EIO và
step statuses vẫn giữ, không đổi lỗi thành một lượt driver exit0 giả.

Audit sau selective cleanup cũng đạt, current QEMU r3/journal/SDK/binaries còn đủ;
không rebuild/QEMU lại khi inputs/integrity giữ nguyên. [Maintenance](../operations/build-artifact-cleanup-2026-12-02.md)
ghi các bản cũ đã archive metadata rồi xóa. Tiếp theo activation/actual boot trial/
full-app health/fallback/config-data pair theo [plan B/C](ota-installed-boot-trial-plan.md).
Single NOR powercut/production isolation/C4C2 SIGCONT vẫn mở; không full matrix/
CI/board/tunnel mới.
