# U3D4B — checkpoint RAUC Mark và owner recovery

Ngày02/12/2026, phạm vi tự triển khai theo [plan](ota-rauc-effect-plan.md) và quyền
P0 active. [Technical](ota-rauc-effect.md) mô tả ownership, wire v3/journal v2,
peer lifetime, original deadline và giới hạn LAB. Main catalog install=false.

## Source và artifact

Evidence local `build/evidence/ota-u3d4b-rauc-effect/r4/verification.json` khóa632
inputs SHA256 `65e21d5ba724d4adbee5a0ebf9c62e23c1faf4fe152d3d89784d75717d1761b4`.
HEAD7be9156 là nền đang có dirty worktree, không phải commit của checkpoint này.
Native incremental11,670s và ARM16,630s; pinned RAUC1.15.2/U-Boot2025.10/sysroot
reuse khi inputs không đổi. Guarded envtool v3 build riêng, ELF SHA256
`08b14748a1b56c5fcaec6fb266b7cf7183ae205dfec9883388f13f979642f959`.
Wire v3 yêu cầu cancellation pidfd, không nhận client v2; LAB journal v2 dùng fresh
image, không tự migrate prototype v1. Firmware/config U-Boot gốc không đổi.

## Kết quả thực tế

26 C++ cases (guard/journal/peer15, native boot source11) và19 Python cases trong
bốn CTest đạt, không skip. Driver `run_checkpoint.py` gom nhóm build/test; không
full Debug/Release/ASan/TSan sau từng sửa nhỏ.

QEMU actual U-Boot→Linux B→A→A/cold restart đạt trong73,541s, RAM256MiB/hai NIC
WAN/LAN. MemTotal209344..209348KiB là guest kernel report, không RAM reservation.
Boot/root disks readonly, journal ext4 guest16MiB và NOR envstore được guest ghi.

- Bảy denial trước effect: missing/expired/revoked/stale/wrong-boot/outside-scope/
  requester-exited. Full sector giữ nguyên khi từ chối.
- Owner SIGKILL trước grant trong khi writer dừng: inherited lease chặn owner mới
  tới khi writer quiesce. Owner exit86 sau write/readback, trước receipt: owner mới
  reconcile sau original deadline, không gọi writer lần hai.
- Actual RAUC D-Bus Mark đi qua native custom client→Root broker→guarded fw_env.
  Root kiểm peer credentials/pidfd/SID; expired window và foreign SID cùng UID bị
  từ chối. Positive instance UID21101/cap0/NNP; duplicate operation không write lại.
- Sau reboot, boot UUID mới, historical operation/origin markers vẫn khớp; không
  cấp grant lại. Native source/root/UART/NOR CRC/counter/tail nhất quán.

Independent audit `r4/independent-audit.json` đọc debugfs readonly và raw NOR,
kiểm632 inputs/eight binaries không đổi, ba intent/receipt pairs root0600/nlink1,
operation/boot/action/postimage và one-effect. Chỉ recovery receipt có
`reconciled=true, observed_exit=null`; không bịa ACK. Journal SHA256
`77ff841757f48965997fb3448984b4f725cae635662c6863ae46564a9c126a28` giữ nguyên sau
audit; boot/root hashes giữ nguyên. Các runtime directory0755 và NSS files0644
đúng cả khi host runner umask077.

R1 sửa warning-as-error formatting trong strict parser. R2 phát hiện staging dirs
0700 theo umask host, sửa explicit public modes và thêm regression. R3 phân biệt
D-Bus connection authorization với send/own policy; chỉ cho UID0/current operation
kết nối. R4 đạt bằng artifacts rebuild, không nới deadline hoặc cấp quyền global
runtime path để chữa triệu chứng. Tất cả build/QEMU jobs terminal/reaped.

## Còn mở

Đây là LAB scoped Mark/recovery, không signed inactive rootfs install, protected
production admission, full-app trial health/config-data pair hoặc board guarantee.
Chưa mid-erase powercut/redundant env, actual D-Bus reply-loss fault, full corruption
fault matrix hoặc full-gateway/install peak RAM. UID pool/per-operation runtime
isolation và upstream `/run/rauc/slots/active` warning cần production design.
SO_PEERPIDFD yêu cầu kernel≥6.5; QEMU pin6.8, không fallback PID-only.

C4C2 SIGCONT reliability vẫn mở. Không full matrix/hosted CI/commit/push/board/HIL/
tunnel hoặc host block/MTD/mount writes mới. Bước tiếp theo là cài signed image
vào inactive slot, actual boot trial/health/fallback và cặp software/config/data;
không chốt toàn bộ U3D/P0 từ Mark primitive.
