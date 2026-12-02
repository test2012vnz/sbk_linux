# U3D2B — Linux đọc actual root và NOR environment

Ngày02/12/2026. Theo [plan](ota-linux-boot-source-plan.md)/[technical](ota-linux-boot-source.md),
checkpoint component native+ARM/QEMU đã đạt. Đây là read-only source, chưa full OTA.
Evidence ignored `build/evidence/ota-u3d2-native/r1/verification.json`, source-inputs,
unit-native.json, inputs/report/ELF/UART/commands và build/test logs.

Source603 inputs SHA82de9c011abb9f07ba7624c810a9948a96ce3b6b3b78bebbd5336268526e3a1a,
HEAD7be91564e60e81596e955ad0841f7b60a1622ade, chưa commit/push/CI mới. Job75505 và
hai build jobs đều terminal0, input manifest/ARM binary/libs rehash không đổi.

| Kiểm tra | Kết quả thực chạy |
| --- | --- |
| Native incremental group | Hai target reader tests/probe,17,867s; warnings-as-errors |
| ARM64 component/probe |48,298s chạy song song native, ELF AArch64 đúng |
| C++ trực tiếp |9/9 pass, không disable/skip,0,028s test body |
| Python CTest |2/2 pass chứa10 cases,1,623s wall; không full suite |
| Firmware |Reuse U3D1 exact binary/config/49 distro+1 LAB patch, không rebuild |
| QEMU |32,890s gồm prep, hai processes/ba boot B→A→A,256MiB/hai NIC |
| Actual source |C++ reader trong mỗi boot thấy đúng root st_dev/sysfs serial/cmdline và cùng boot UUID với kernel oracle |
| NOR |Root-owned char MTD/0.flash/128MiB/erase256KiB, offset64MiB/env16KiB, MEMGETINFO và CRC đúng |
| Boot counters |C++/UART/raw host readback khớp B(A3/B0)→A(A2/B0)→A(A1/B0) |
| Lifetime guards |Sai geometry/root serial bị chặn; original cancellation không bị token mới bỏ qua; expired view không revive |
| Persistent image checks |Host raw CRC/tries/tail đúng sau hai exits, readonly disk hashes không đổi |

Probe release ARM330032 bytes SHAea116c93f5f8d0567ef9114b426758fce6ddad06461c05d72c8a074155bf2f91;
native Debug SHA848c3f980c0310ca909b3f99410d627a6655528f65bd37bda5d341a3d609cc31.
ELF closure6 libs được đo/hash và staged đúng ABI (loader/libc/crypto/gcc_s/m/stdc++),
không lấy executable cùng tên từ host. Hai root images64MiB cho probe/libs, không
tăng RAM; MemTotal209344..209348KiB bare guest không là ngân sách full gateway.

Factory chỉ giữ whitelisted order/counters, FD và original context/window; SHA
environment chỉ nội bộ, không export raw variables. CRC không xác thực signer.
Chưa chứng minh writer lock/remote effect grant, installed dm-verity, security
counter, redundant/power-cut environment, shared data migration, full services
hoặc board/HIL. Profile Root-owned của probe là LAB fixture, chưa protected
production enrollment hay authority publication cho updater UID21005.

Target catalog/install_authority=false giữ nguyên. Bootname A/B phải map rõ với
canonical deployment slot qua protected profile trước integration, không renumber
slot ID cũ. Tiếp theo one-owner privileged grant/readback/RAUC target và actual
inactive install/trial/health/fallback cùng config/data pairing. C4C2 SIGCONT
reliability vẫn mở. Không full Debug/Release/ASan/TSan/app matrix/CI/board/tunnel
mới trong checkpoint này; sanitizer parser/lifetime và full integration gom CP2.
