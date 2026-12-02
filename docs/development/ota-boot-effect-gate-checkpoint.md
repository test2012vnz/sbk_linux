# U3D4A — actual guarded NOR checkpoint

Ngày02/12/2026, theo quyền tự động/[plan](ota-boot-effect-gate-plan.md).
[Technical](ota-boot-effect-gate.md). Mục tiêu U3D đầy đủ giữ nguyên: Root admission,
RAUC signed inactive install/trial/health/fallback/data pairing vẫn phải hoàn thiện.

## Source và kiểm thử đã chạy

Evidence `build/evidence/ota-u3d4a-nor-guard/r5/verification.json`,622 source inputs
SHA6d5ad351c6f46d2c3333addf01ea39926f28347d78ecfe607325ba80739700e9,
base commit7be91564e60e81596e955ad0841f7b60a1622ade/worktree uncommitted.
Manifest gồm cả hai local U-Boot patches và packaging .conf. Source/coordinator/
staged ELF hashes không đổi qua checkpoint/audit. Không commit/push/CI mới.

- Native incremental coordinator10,146s/ARM13,305s song song; guarded tool v2 đã
  build từ source clone riêng và được reuse ở r5 vì C/hook/patch/sysroot không đổi.
  Firmware SHA2225b16da3423464ee0a504614ddf8f1f70e35074aa0b315fe1bfa9b24fe4c29,
  .config SHA829d64f0e5c57fb5ccd1ae067e427d9c38e76404bd8cd9f0421203276fd2dd86
  giữ nguyên. Guarded tool68208 bytes SHA2b241b89d79d2e1993343cdc3d082682a29627130a94a24b93b060d1a0bc3fd8.
- Sáu GTest guard clock/boundary và11 native boot-source cases đạt. Ba Python
  CTests/15 cases đạt: tổng32. Không full Debug/Release/ASan/TSan mỗi helper.
- QEMU r5 đạt66,070s, RAM256MiB/MemTotal209348KiB, hai Ethernet đúng MAC WAN/LAN.
  Actual U-Boot/Linux B→A→A, ba boot UUID khác nhau/hai QEMU processes. Đây là
  controlled boot-order transition; không dùng lần này nhận natural exhaustion.
- Boot B: missing/expired/revoked/stale-request/wrong-boot/outside-scope đều denied
  với diagnostic guard và full sector byte-identical. Proposal outside-scope có
  thêm key ngoài ba key đã cho phép; parent từ chối trước effect.
- Positive: durable intent trước permit, một batch đổi order A B+operation/boot
  marker; full candidate sector readback khớp và tail/unrelated variables giữ nguyên.
  Chờ actual child exit rồi ghi/fsync receipt. Harness không dùng exit status làm
  completion ACK; chưa fault mất reply D-Bus thật. Không dispatch lần hai.
- A/cold boot chỉ đọc cùng receipt/operation/origin boot, marker giữ nguyên;
  U-Boot tự giảm A3→2→1/B0. Host raw CRC/order/counters/marker/tail và readonly
  boot/root disk hashes khớp. Journal ext4 riêng16MiB được guest mount/write.
- Readonly RAUC/private D-Bus vẫn đạt status/Mark-denied/cap0/NNP/socket ACL trong
  cả ba boot; profile này chưa mở quyền ghi. Main catalog install=false.

## Audit độc lập journal và các sửa trong đợt

`journal-audit.json`, `journal-intent.json`, `journal-receipt.json` giữ kết quả
debugfs read-only sau cold restart. File journal16777216 bytes SHA
6dc543dd2cb3bebd7548f2344a2ba46a110e7a1a2735c522098563baeda1fafd.
Intent/receipt có cùng operation/origin boot/after digest, one effect dispatch,
readback/quiesced và install_authority=false. Đây là journal LAB, chưa admission.

R1 compile dừng ở typed JSON/string comparison và thiếu private Bison path;
sửa đúng kiểu và dùng tools đã pin, không apt host. R2 build xong nhưng .config
comment compiler đổi do resolve gcc→gcc-13; giữ argv alias gốc, không nới gate.
R3 wire v1 sơ bộ đạt; review thêm binding full candidate sector tail, wire v2
và wrong-boot/outside-scope regressions. R4 đạt61,747s. R5 sửa lifecycle: sau
permit không SIGKILL writer khi join/send outcome chưa rõ, giữ lease/chờ quiesce.
Reuse hook v2, không clone/rebuild firmware hoặc chạy full matrix cho cleanup.

## Gate còn mở

Chưa owner SIGKILL/late old handler/quiescence-recovery hoặc timeout active-erase
fault proof; chưa journal corrupt/malformed production recovery. Thiếu full Root
admission/protected boot/layout publication, RAUC per-operation write integration,
signed inactive image/full-app trial health/config-data pairing, redundant env/
power-cut/HIL/board. PSS của readonly RAUC là mẫu riêng trước writer, không RAM
peak/reservation của updater/full gateway. C4C2 SIGCONT reliability vẫn mở.
Không host block/MTD write, tunnel, auto commit/push hoặc hosted CI mới.
