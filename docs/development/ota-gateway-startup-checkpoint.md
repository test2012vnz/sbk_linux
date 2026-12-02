# U3D5C2A — checkpoint gateway composition

Ngày02/12/2026, theo [plan](ota-gateway-startup-plan.md) và
[technical](ota-gateway-startup.md). Đạt phạm vi C2A instruction-clock composition;
không đóng toàn C2/U3D/P0 hoặc production authority từ trạng thái này.
Base commit7be91564e60e81596e955ad0841f7b60a1622ade, worktree chưa commit/push.

## Đã kiểm

Evidence `build/evidence/ota-u3d5c2a-gateway-startup/` giữ source manifests,
exact argv/exit/time/logs và reuse metadata. R8 khóa650 inputs SHA256
`f757041b4ce53a4d403eb2fb4f34a89690e332e85b080e33f310887aac0ff4e5`.

- R1 grouped native8,687s/ARM11,395s đạt; chỉ reconfigure và link hai lab helpers,
  bốn service binaries không đổi. Các revision sau dùng lại build này khi source/
  dependency/CMake liên quan không đổi, không full build/sanitizer matrix mỗi sửa.
- R8 direct Python20 cases/3 CTest đạt1,071s, shell syntax đạt. Package v2 đạt2,975s,
  actual four stripped ARM ELFs giữ hashes C1, thêm measured Python/fixture closure.
- Native composition mới source R8 đạt10,343s: actual bốn process/UID/cap0/NNP,
  polling→ZeroMQ→IEC1042,5kW, main file-backend health và live storage catalogs.
  Existing startup scenario đạt ở R6 (31,72s), source launch vẫn cùng bytes; chỉ
  module coordinator mới thay nên reuse baseline, không nhận một lượt fresh2/2.
- R6 source trước đó native2/2 đạt41,954s, kiểm shared launch/cleanup path bình
  thường. Chưa dedicated failure cleanup fault test hoặc sanitizer boundary mới.

## Lỗi đã gặp và trạng thái QEMU

R1 mới thiếu maintenance config khi provisioner bật process evidence; đã thêm
reset/maintenance setup hiện có, không nới Supervisor policy. R2 package vướng
stdlib symlinks absolute/relative; materialize từ extracted package root, không
follow host /. Có regression escape/cycle/conflict/private umask. R3 strip helper
thiếu scoped host SDK library path; sửa riêng tool environment, không global env.

R4 QEMU Manager không provision: volume journal-only16MiB không đáp ứng16MiB
free-space floor. Full-gateway profile chuyển data/journal64MiB, giữ floor/quota.
R5/R6 wall-clock TCG Manager chạy nhưng Runtime IPC không ready. R6 metadata
quyền socket/key/group đúng, diagnostic Python child timeout; chưa kết luận root
cause đầy đủ hoặc công bố wall-clock pass. Existing gateway U3C3B4 thực dùng
icount shift0/sleepoff trên cùng kernel6.8.0-151.

R7 explicit instruction clock chạy actual four services, native updater health,
telemetry/catalog ban đầu và đi qua signed install/trial actions; test dừng ở
single storage-catalog capture sau actions trả unavailable. Chưa là whole QEMU
pass. R8 bổ sung bounded fresh capture retry3s (RPC/TTL500ms giữ nguyên), LAB
archive512 records với page/cache caps cũ, phase logs và bounded per-boot host
watchdog300s mỗi bounded boot. R8 đã đạt cả hai scenario và independent audit;
không giữ một first unavailable thành stale successful view.

## R8 actual QEMU và independent audit

Confirm426,171s: actual A signed install/activate B→B/LAB confirm→cold B.
No-confirm479,862s: A install/activate→B chủ động không confirm→natural A→cold A.
Bảy boot UUID mới; mỗi boot kernel đúng slot, actual bốn compiled ELF/UID riêng/
cap0/NNP, LAN gate closed trước cấp IP, WAN listener deny và telemetry IEC1042,5kW.
Các primary/polling/time store version/content/schema, identity và archive branch
giữ nguyên qua A/B/cold. Không đổi RAM256MiB hoặc số Ethernet2.

Independent read-only debugfs/raw audit: B đúng signed candidate, A/boot/payload
không đổi; kernel/bốn ELF đúng trong A/B, không shared Image hoặc debug_info.
Private install receipt v2 và ba intent/receipt v3 pairs có one effect/readback/
quiesce/deadline≤5s đúng origin boot. Owner UID của ba stores21001 và archive21003,
raw store IDs/epochs/identity SHA khớp live catalogs. SQLite user_version1/
quick_check/lineage/259 confirm và274 fallback records đạt. Không ghi image/journal.

| Scenario | Boots / RAM samples | Min MemAvailable KiB | Max all-process PSS KiB | Journal SHA256 |
| --- | --- | --- | --- | --- |
| confirm | 3 /87 | 126808 | 78999 | c246501f1b6c3f75840d68d7a6a7126df5c8fef5176fa606f41f6fbc4093aa7d |
| no-confirm/fallback | 4 /98 | 127444 | 78931 | 65fba4e6a5e8d74c67c355978d0f69b807251c7e2056810328b8a92b92a0a999 |

Candidate SHA256 confirm `e1b1ff1ba0838d57088d61efc8164cb40fd3ab6f899ba34ad7ccafcd2f0938c5`,
fallback `bfca20c0222d06c014188614a666be7b6d0c20ece7ae60beaabf965cd988acd8`.
Package boot manifest666 unique files/45.958.782 logical bytes có overlap với
existing service closure; không là RAM estimate hoặc45,96MB overhead riêng.

verification.json, independent-audit.json, gateway-independent-audit.json và
checkpoint-complete.json ở r8 khóa source650/helpers/module/runtime/package/original
simulator hashes không đổi. Jobs terminal/reaped; không build/test lại khi chốt docs.
Chưa riêng swap/OOM gate/peak reservation, replay cursor/ACK mới, cross-version
data migration/rollback hoặc many healthy reboots sau trial counter.

Không suy instruction-clock pass thành wall-clock/board timing; physical timing,
full-app RAUC grant và main install authority vẫn false. C2B còn protected boot/
layout/main target/admission, fresh actual confirmation mỗi healthy boot kể cả A,
first-write boundary/cancel/lease và v3 crash/reply-loss/reconcile. C4C2 SIGCONT,
powercut/redundant NOR/full matrix/board/HIL/tunnel/CI/commit/push vẫn mở.

## Retention

Theo maintenance retention, archive bounded logs/public metadata/NOR sector rồi
dọn r4/r5 confirm/keys và package r2/r3/r4/r5, tổng5.034.401.792 allocated bytes.
Giữ latest failing wall r6 và current r8, C1 pass/caches/toolchain/evidence.650 inputs
không đổi trước/sau, không export signer private keys hoặc restart live QEMU.
Ledger ở `retention-r7/`; không coi VHD logical free là physical C reclaim.
Sau r8 audit đạt, dọn tiếp r7 confirm/keys/package thêm2.509.725.696 bytes theo
retention-r8 ledger; public evidence giữ, không export keys. Hai đợt C2A dọn
7.544.127.488 allocated bytes, không sửa nguồn ứng dụng hoặc restart job.
