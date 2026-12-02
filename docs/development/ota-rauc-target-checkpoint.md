# U3D3 — RAUC ARM64/private D-Bus trong QEMU

Ngày02/12/2026, tự duyệt theo quyền P0/[plan](ota-rauc-target-plan.md).
[Technical](ota-rauc-target.md). Đây là actual read-only service checkpoint;
effect grant, signed inactive install/trial/health/data pairing còn mở.

## Kết quả

Evidence local `build/evidence/ota-u3d3-rauc-target/r3/verification.json`,616 source
inputs SHA11cda744baf9db7cc985477fbf78265276ae2d160dbd777a40c3198ec487a650,
base commit7be91564e60e81596e955ad0841f7b60a1622ade/worktree uncommitted. Source
manifest có cả local U-Boot patch và packaging .conf; source/artifacts không đổi
trong checkpoint. Không tự commit/push hoặc dùng CI cũ làm evidence source mới.

- Native Debug group18,032s và ARM group27,107s chạy song song, chỉ targets bị ảnh
  hưởng.11 C++ units đạt: subset/empty order, đủ disabled counters, canonical map,
  invalid policy/CRC/duplicate/limits và guard boundaries.
- Ba Python CTests/15 cases đạt (7 boot-format,5 module/staging,3 handler/process).
  Tổng26 cases. Native/ARM/tests r1 được reuse sau hai sửa guest assertion/logging,
  source C++/CMake/dependency/fixtures không đổi; không rebuild app/sanitizers.
- RAUC1.15.2 target build từ source pin và27 exact Ubuntu ARM64 packages đạt,
  sysroot mới không mutate SDK/apt host. qemu-user chỉ --version, không host service/
  install. fw_env rebuild cùng runtime sysroot, firmware U3D1 hash/config giữ nguyên.
- QEMU r3 đạt56,555s: actual U-Boot/Linux B→A→A, ba boot ID khác nhau, RAM256MiB,
  hai Ethernet đúng MAC WAN/LAN; hai QEMU process và NOR persistence qua cold restart.
- Cả ba boot: RAUC D-Bus status khớp actual boot/root/native source; primary=A dù
  boot đầu đang chạy B hết tries. Mark-good đi qua RPC và bị custom backend từ chối
  exit3; raw environment SHA giữ nguyên trước/sau RPC. UID0/CapPrm0/CapEff0/NNP1
  của RAUC và D-Bus được kiểm; UID65534 bị EACCES vào private socket.
- Marker chỉ B ghi một lần qua fw_env; A chỉ đọc. Host raw NOR CRC/counters/tail/
  marker và boot/root images readonly hashes giữ đúng. Canonical slot-a/b map theo
  bootname+actual root serial, không vector order; reordered policy probe đạt.

| Boot | RAUC PSS KiB | D-Bus PSS KiB | MemAvailable KiB |
| --- | ---: | ---: | ---: |
| B | 8230 | 2686 | 172576 |
| A fallback | 8230 | 2686 | 173808 |
| A cold restart | 8228 | 2684 | 174688 |

MemTotal209348KiB. Đây là bare boot+service samples, không full-app peak/install
budget/reservation hoặc bảo đảm board256MiB. Native và QEMU evidence tách riêng.

## Các lỗi đã xử lý và phần còn mở

Target recipe r1 fail compiler sanity do linker script ngoài sysroot mới; đã ưu
tiên cross-lib/rpath-link trong recipe, r2 fresh target build đạt. Không sửa SDK.
Guest r1 diagnostic marker làm controller kill trước log, đã đưa marker sau logs.
Guest r2 RPC/denial đã đúng nhưng assertion dùng câu lỗi của get, trong khi set
dùng GSubprocess wait-check và trả "Child process exited with code 3". Sửa assertion
đúng contract, giữ yêu cầu handler-specific denial; r3 đạt, không nới quyền.

Single environment chưa power-cut-safe/redundant; signature bundle/verity,
Root per-operation grant/original deadline/guard ngay trước erase, durable intent/
readback/reconcile/lost ACK/quiescence, full apps/data rollback pairing và target
layout publication chưa được chứng minh. Main catalog vẫn unknown/install=false.
C4C2 SIGCONT reliability còn mở. Không full Debug/Release/ASan/TSan, full gateway,
hosted CI, board/HIL, tunnel, host block/MTD writes hoặc auto commit/push mới.
