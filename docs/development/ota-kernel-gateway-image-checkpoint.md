# U3D5C1 — checkpoint paired kernel và gateway files

Ngày02/12/2026. Scope theo [plan](ota-kernel-gateway-image-plan.md),
[technical](ota-kernel-gateway-image.md). Base commit7be91564e60e81596e955ad0841f7b60a1622ade,
worktree chưa commit. R2 khóa647 source/schema/config/script inputs, manifest SHA256
`29b11ce5269b23386ace4fec65e6c3f3e4aff99b62514b06d42a7edaf97d772a`.

## Kết quả đã chạy

Evidence `build/evidence/ota-u3d5c1-kernel-gateway/r2/` chứa exact argv/exit/time,
source-inputs, artifact hashes, package, report và independent-audit.json.
Driver/audit scripts ở thư mục cha; không suy source đã commit hoặc CI đã chạy.

- Native incremental11,699s, ARM18,021s;25 C++ và22 Python cases/5 CTest đạt,
  syntax đạt. R1 ARM build actual four apps200,269s; R2 chỉ rebuild trial helper,
  không full build lại các executable không đổi.
- Package0,920s: bốn ARM service ELFs được install/strip, closure có hash/NEEDED;
  original83.526.040 bytes → installed24.532.912 bytes. Không clone sysroot.
- QEMU confirm181,819s: actual signed install B, activate B, boot B, LAB probation/
  Mark-good B, cold B. UART counters A2/B0→B0→B2; boot UUID đổi mỗi lần.
- QEMU fallback198,315s: actual install/activate B, không confirm, natural A rồi
  cold A; A1→A0. Host không sửa slot/counter sau bootstrap. Đây không chứng minh
  nhiều healthy reboot hơn trial counter hoặc production health admission.
- Cả hai RAM256MiB/hai NIC; mỗi rootfs256MiB chứa kernel riêng và bốn actual ELF.
  Boot disk16MiB chỉ boot.scr; payload fixture148MiB, journal16MiB.

R1 build/unit/package đạt nhưng mke2fs hết block ở payload fixture128MiB, trước
khi VM chạy. R2 sửa size từ actual signed bundles cộng32MiB headroom, không giảm
security check/deadline/RAM gate. R1 diagnostics giữ và output đã dọn theo ledger.

## Kiểm độc lập và provenance

Read-only debugfs/raw audit xác nhận kernel và bốn ELF trong cả A/B đúng manifest,
ELF installed không .debug_info, boot disk không có shared /Image, B bằng signed
candidate và readonly disks không đổi. Protected install receipt v2 đúng report;
ba journal v3 intent/receipt pairs có một effect/operation, deadline≤5s, quiesced,
readback đúng và private root0600/nlink1. Audit không ghi image/journal.

Kernel Image59.140.488 bytes, release6.8.0-151-generic, SHA256
`3e31c5cb47a7327f9186a8a508a245bacf66482fb68cea0f9cea914c36483436`.
Cả A/B cùng kernel package; chưa thử upgrade giữa hai kernel version.

| Scenario | Candidate B SHA256 | Journal SHA256 sau audit |
| --- | --- | --- |
| confirm | 5e9788c5dc3bab79fc3dbe735256a7bc8d14389e2c3cf880d41ce7b63d0e82a2 | 7433f97630a5c20e1e2c602af7183fd6bfdc6ee2e88bb4dd8c264698108bde3b |
| fallback | bf38400e6dbefcd5310253076c63a161a8b35a099567a2de87316ee8a191692c | d73ceee327ccd657d6d8567cb39c1bccd449ae27ae9c86afa187ab3d3af18357 |

Sources/helpers/original and stripped app hashes/closure/modules không đổi qua
audit. All jobs terminal/reaped. Chỉ samples installer: max RAUC PSS7847/7841KiB,
min MemAvailable165876/166776KiB theo confirm/fallback; chưa full-gateway RAM.

## Chưa nghiệm thu

Four running services/Supervisor/IPC/config-data health, protected main target/
admission, fresh healthy confirmation mỗi boot kể cả fallback, RAUC first-write
grant/lease/cancel, actual v3 crash/reply-loss/reconciliation, corrupted-kernel
injection và C4C2 SIGCONT reliability. File hash/boot pass chưa là secure/measured
boot hay production OTA. Chưa CP2 full matrix/CI/commit/push/board/HIL/tunnel hoặc
host block writes mới. C2/C3 tiếp tục theo plan, không đóng toàn U3D5C/P0 từ C1.
