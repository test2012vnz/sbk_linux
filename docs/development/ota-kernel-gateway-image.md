# U3D5C1 — paired kernel/rootfs và actual service files

Đã triển khai [C1 plan](ota-kernel-gateway-image-plan.md); native/direct/ARM,
hai QEMU scenarios và independent disk audit đạt theo
[checkpoint](ota-kernel-gateway-image-checkpoint.md). Main target/admission và
health của four running services còn mở; package-file hashes không là health proof.

Explicit paired gateway mode dùng rootfs256MiB/slot, boot disk chỉ có boot.scr;
kernel `/boot/Image` thuộc đúng A/B. Nếu load/booti trả lỗi thì thử slot tiếp theo,
reset selected ở mỗi vòng; saveenv lỗi vẫn fail closed. Nhánh lỗi kernel còn cần
fault injection riêng, không lấy probation-failure pass thay cho corrupted-kernel.
RAM vẫn256MiB/hai Ethernet WAN/LAN. LAB policy/
receipt v2 bind layout/kernel hash/release/image bytes; v1 chỉ layout64MiB cũ.
New reader reject mixed version/geometry/fields. Kernel/modules vẫn cùng package
6.8.0-151, không giả một kernel version upgrade hoặc secure/measured boot.

Private package helper CMake install/strip actual RuntimeService/GatewayDevelopment/
Connector/UpdateDevelopment sau build. Bốn compiled ARM ELFs và measured runtime
closure stage vào rootfs trước signature; libmodbus runtime exact package pin,
không clone/mutate SDK/sysroot hoặc chép source/private signer. Strip chỉ bản
installed copy; giữ source artifact trace. Package lab_only=true, không release
production firmware từ development Manager/updater binaries.

Image manifest v1 closed/depth/event/size/duplicate/path/app-set limits. Guest
kiểm O_DIRECT full slot hash với exact size, read-only image files qua openat2
NO_SYMLINKS/BENEATH, UID/mode/nlink/stamp và streaming64KiB hash. Kernel file SHA/
size cùng uname release và bootloader per-slot load log khớp expected package.
Candidate receipt bind kernel B; fallback A dùng manifest của A cùng protected
whole-image digest A, không ép A phải có kernel digest của candidate B.
App-file hashes phải khớp đúng bốn installed binaries, running_services=false.

Actual signed install/activation/boot/LAB confirm/natural fallback/cold restart
đã dùng luồng B trên paired image: confirm A→B→cold B và không confirm
A→B→natural A→cold A. R1 dừng trước VM do ba signed bundles không vừa payload
ext4 128MiB; runner đã tính dung lượng fixture theo actual sizes cộng headroom,
R2 dùng148MiB và đạt. Đây là đĩa fixture chứa cả negative bundles, không phải
quota storage production. Các slot vẫn256MiB, RAM256MiB/hai Ethernet.

Actual four original ELFs83.526.040 bytes thành24.532.912 bytes ở installed copies;
stage cùng runtime closure34.582.528 allocated bytes. Đây là giảm storage/hash I/O,
chưa chứng minh giảm RAM. Libmodbus ARM64 exact pinned package chỉ bổ sung khi
NEEDED yêu cầu; base libc/crypto trong RAUC runtime sysroot giữ quyền ưu tiên.

CP0/CP1 gom native/direct/ARM/package trước hai QEMU scenario, debugfs/raw images
kiểm độc lập; không full matrix mỗi file. 25 C++/22 Python cases đạt. LAB installer
PSS mẫu tối đa7847KiB, MemAvailable mẫu thấp nhất165876KiB; bốn app chưa chạy trong
image này nên đây không phải full-gateway peak/reservation. Giữ kết quả B riêng.

C2/C3 tiếp tục full service startup/IPC/health, protected target/admission,
config-data pairing và fresh healthy confirmation mỗi boot cả fallback A.
Cold no-write chỉ kiểm historical receipt, không phải production boot policy.
Chưa actual v3 crash/reply-loss, RAUC first-write grant, corrupted-kernel injection,
powercut/redundant NOR/board/HIL/tunnel; C4C2 SIGCONT reliability vẫn mở.
