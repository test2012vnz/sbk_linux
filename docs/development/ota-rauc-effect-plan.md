# U3D4B — RAUC custom backend, peer lifetime và recovery

Trạng thái02/12/2026: đã triển khai và đạt [checkpoint B](ota-rauc-effect-checkpoint.md)
trên source632; U3D/P0 và signed inactive install vẫn mở.

Ngày02/12/2026, tự duyệt theo quyền P0 active. U3D4A đã có actual guarded NOR
write/readback/reboot,32 direct cases và6 guest denials; chưa owner crash hoặc
RAUC write path. Các jobs A terminal0, source622 là baseline riêng. Giữ mục tiêu
signed inactive install/trial/full-app health/data pairing sau nhóm này, không
đóng U3D hoặc production authority bằng LAB grant.

## Nhóm triển khai trước checkpoint

1. Refactor private LAB writer helpers để coordinator và Root RAUC broker dùng
   chung một đường gated batch, không sao chép engine hoặc tạo grant từ JSON.
   Wire v3 thêm inherited cancellation pidfd FD5: original requester chết thì
   hook chặn trước first erase. Giữ original clocks/deadline/request/boot/full
   sector binding/lease; sau first erase vẫn finish/resolve, không kill mù.
2. Journal LAB v2 closed format/fields/types/hex/UUID/clock bounds, duplicate/depth/
   size guards; Root-only regular/single-link files qua pinned directory. Version1
   prototype không tự upgrade hoặc nhận cached record thành permit. Unit corrupt/
   duplicate/unknown version/tuple/overflow và actual protected file checks.
3. Actual guest faults: owner chết khi fw_env bị stop trước permit, lease chỉ còn
   ở child phải chặn owner mới tới khi child quiesce; owner exit sau write/readback
   trước receipt, owner mới acquire/reconcile exact same-boot postimage sau expiry
   rồi persist receipt mà không dispatch lại. Wrong boot/preimage/partial state
   không cấp grant. Strict journal/recovery chưa là production admission.
4. RAUC instance riêng theo operation: Root tạo directory/config/backend wrapper
   không group-write, spawn service SID riêng/UID LAB riêng theo operation/cap0/NNP.
   Pool UID21100..21115 được reserve một lần mỗi boot, không chung updater21005
   hoặc tái dùng UID của instance cũ. Custom client chỉ
   gửi command/bootname qua private Unix seqpacket; Root kiểm SO_PEERCRED,
   SO_PEERPIDFD liveness và SID của RAUC instance đã pin, không caller timestamps
   hoặc caller admitted bool. Không dùng global grant có thể bị handler cũ lấy.
5. Original Root window được tạo trước khi gọi actual D-Bus Mark, không lúc handler
   nhận request. Read commands trả native boot view; chỉ set-primary A trong LAB
   fixture được cấp, scoped batch order/A tries/operation+boot markers. Wrong-session
   cùng UID và expired Mark phải fail trước writer. Positive Mark qua RAUC/custom
   client/Root/fw_env/readback/receipt; duplicate/recovery không write lần hai.
   Readonly RAUC profile hiện có giữ nguyên, không âm thầm mở quyền.

## Phạm vi và tương thích

tests/lab boot_effect helpers/coordinator, strict journal và RAUC client/broker/
launcher; tools/ota hook/wire/recipe provenance; tests/unit/update và process
regressions/CMake; tools/qemu package/runner và guest script; technical/README/
SESSION/evidence. Source still private LAB, không thêm Linux syscall vào domain
hoặc cấp admission trong main update-agent. Giữ config file/owner Manager và
history Connector, không user UI/AGENTS/unrelated edits.

V3 hook và client dùng pidfd; SO_PEERPIDFD cần kernel6.5+, guest pin6.8 đáp ứng.
Profile board/kernel cũ chưa được chấp thuận hoặc tự fallback PID-number-only.
New Root lab journal version2, fresh journal image; v1 evidence không chuyển
thành v2 pass. Kernel/ABI/runtime metadata phải hash đúng, tool v2 không reuse khi
hook/wire thay. Không host block/MTD/mount writes, board/tunnel/commit/push mới.

## Kiểm thử

Gom cả nhóm trước incremental native/direct unit/process, ARM helper/hook build,
actual QEMU256MiB/hai Ethernet WAN/LAN. Journal ext4 file16MiB chỉ guest write,
boot/root disks readonly. Host độc lập raw NOR/CRC/counters/tail và debugfs
read-only intent/receipt sau cold restart. Reuse RAUC binary/U-Boot firmware/sysroot
khi inputs không đổi; không full Debug/ASan/TSan mỗi helper. CP2/full-app và
sanitizer boundary/concurrency gom khi actual install/admission integration ổn.

C4C2 SIGCONT reliability, redundant NOR/power-cut-safe layout, full admission/
signed rootfs install/real trial health/fallback/data schema pair vẫn mở. Các
positive LAB operations không phải chữ ký/admitted state hoặc board guarantee.
