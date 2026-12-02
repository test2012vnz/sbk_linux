# U3D4B — RAUC Root broker và recovery

Ngày02/12/2026, [checkpoint B](ota-rauc-effect-checkpoint.md) đã đạt native/ARM
và QEMU theo [plan](ota-rauc-effect-plan.md). [A](ota-boot-effect-gate-checkpoint.md)
là evidence v2 hook/v1 journal riêng; B dùng wire v3/journal v2 và có kết quả riêng.
U3D/P0 giữ active, main catalog install=false; chưa signed inactive image/full-app
health/data pair.

## Ownership và đường effect

RAUC vẫn là backend OTA, core/domain không thêm syscall Linux. LAB Root broker
giữ global owner lease, protected intent/receipt và per-operation config. RAUC
service chạy SID riêng/UID riêng21100..21115/cap0/NNP, chỉ sở hữu status/data tạm
trong operation directory. UID reserve một lần mỗi boot, không chung updater21005,
không tái dùng cho instance sau. Đường này chưa production UID allocator/config.

Native custom client UID service chỉ gửi command/bootname và operation ID. Root
không nhận caller timestamps/admitted/release/config/data digest để cấp quyền.
Unix seqpacket payload≤512B, backlog4,≤128 requests/instance; Root kiểm peer UID/
GID, SO_PEERCRED và SCM_CREDENTIALS cùng PID, SO_PEERPIDFD còn sống, SID thuộc
RAUC instance đã pin. Handler cũ không được đọc global grant hoặc nối vào job mới.
Kernel SO_PEERPIDFD yêu cầu6.5+, guest pin6.8; không fallback PID-number-only.

Per-operation directory/config/backend wrapper Root-owned không group-write,
data directory thuộc UID service. Read commands đọc native kernel/NOR snapshot;
chỉ set-primary A của fixture được cấp scoped batch (order A B, A tries3 và hai
marker). Không generic privileged exec/socket API hoặc production admission.
Readonly RAUC profile U3D3 giữ nguyên. Slot images vẫn readonly, Mark không install.

Original Root operation window được tạo trước actual D-Bus Mark, không khi handler
đến hoặc khi spawn fw_env. Expired Mark từ chối trước writer; duplicate cùng
operation trả readback receipt, không dispatch lại hoặc gia hạn deadline. Những
quyết định này là LAB fixture, chưa eligibility từ full signed target/catalog.

## Lifecycle và wire v3

Root/fw_env trao đổi private wire v3 trên FD3, sealed script FD4, cancellation
pidfd FD5 và owner lease FD6. Requester chết trước first erase làm hook từ chối,
cùng original clock/boot/preimage/candidate-tail checks. Sau first erase finish/
resolve thay vì kill mù. V2 không được silently nhận như v3 khi thiếu pidfd.

RAUC/unprivileged helpers không nhận global flock descriptor vì có thể unlock
cùng open-file description. FD9 chỉ là parent pidfd, không authority/owner lease;
launcher kiểm expected parent trước/sau UID drop và PDEATHSIG. Root giữ lease khi
service chạy, fw_env riêng giữ FD6 khi effect có thể pending. Normal teardown chờ
RAUC groups quiesce; physical writer ở group Root riêng, không bị kill cùng RAUC.

## Journal v2 và recovery

Private LAB records≤4096B, closed formats/version/action/fields/types/hex/UUID/
clock budget, duplicate/depth/event limits. Root đọc regular/single-link/UID0/
private mode qua pinned directory, kiểm size/stamp trước/sau. Không tự migrate
journal prototype v1, không khôi phục grant/health từ record hoặc receipt cache.

Hai fault scenarios đã kiểm actual guest: owner SIGKILL khi fw_env đang stop
trước grant (lease còn ở child phải ngăn owner mới); owner exit86 sau actual flush/
readback trước receipt, owner mới acquire lease và reconcile exact same-boot
postimage sau original deadline. Recovery chỉ fsync receipt/readback, không gọi
writer lần hai; preimage/wrong boot/partial state không được cấp quyền mới. Receipt
reconciled có observed_exit=null, không bịa ACK/exit code của process đã mất.

Boot sau đọc historical tuple/markers, không re-confirm chỉ vì boot UUID mới.
Kernel/U-Boot counters và host raw NOR/debugfs audit độc lập vẫn bắt buộc. Đây
không là power-cut atomicity, redundant environment hoặc production recovery.

## Kiểm thử và giới hạn hiện tại

Native incremental và ARM helpers đã build; 26 C++ và19 Python cases đạt. QEMU
256MiB/hai NIC chạy B→A→A trong73,541s: bảy denial, hai owner-crash cases và actual
RAUC Mark qua custom client/Root broker/guarded writer/readback/fsynced receipt.
Duplicate cùng operation không write lại, expired Mark và foreign SID cùng UID
bị từ chối. Independent read-only debugfs/raw NOR audit xác nhận ba record pairs,
private modes, CRC/markers và readonly disks. Journal ext4 file16MiB chỉ guest
write. Reuse RAUC/U-Boot/sysroot; hook v3 đã rebuild và khóa provenance riêng.

Pool UID16 và upstream RAUC runtime path `/run/rauc/slots/active` chưa là production
isolation: service không có quyền tạo global path này, có warning không fatal trong
LAB. Không mở global runtime directory để che warning. Fault sau flush/readback
không phải mid-erase power cut; chưa thực hiện fault làm mất D-Bus reply. Parser
negative cases không thay toàn bộ filesystem corruption/permission fault matrix.
Các PSS mẫu của readonly service không là install/full-gateway peak RAM.

Main updater/Root full admission, signed inactive install/trial/fallback/data
pairing, full gateway/install peak RAM, sanitizer/full matrix/CI/board/HIL vẫn
mở. C4C2 SIGCONT reliability còn mở; không tự commit/push, tunnel hoặc host block
device writes. Functional pipeline không được kết luận hoàn tất từ prototype.
