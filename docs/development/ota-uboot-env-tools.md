# U3D2C — U-Boot fw_env tools trong QEMU

Ngày02/12/2026, theo [plan](ota-uboot-env-tools-plan.md). Đã viết builder hosted
ARM64 envtools từ cùng source/config U3D1. Build4,376s đã đạt,68208 bytes/hash
be70e7dbd17fd07f793d953dc2fa07f0c2bc725343789e5d1100359a5b4ddaf9,
firmware/config không đổi; Linux write chưa kiểm. Không expose writer này cho
updater/Web/IPC hoặc host MTD.

`build-qemu-uboot-env.py --uboot-json FILE --cross-prefix PREFIX --sysroot ROOT --output NEW`
kiểm metadata/source/tool archives/49 distro+local patch hashes, config và actual
firmware. Make chỉ envtools trong private workspace, CC dùng target sysroot; kiểm
ELF AArch64 và firmware/config/source không đổi sau build. Output fresh có cùng
fw_printenv/fw_setenv binary qua symlink, measured compiler/tool/source manifest.
Không thực thi fw_env trên host hoặc tự chọn device từ caller, không host install.

`--env-tools-json FILE` cần native source probe+MTD, dùng measured shared ELF
closure; collision chỉ cùng hash. Guest /run tmpfs2MiB chứa lock/transaction/log
(checkpoint C trước đây dùng1MiB; U3D3 thêm private RAUC/D-Bus state),
fixed readonly /etc/fw_env.config chọn actual MTD offset64MiB/env16KiB/sector256KiB.
Native reader đạt trước writer, BOOT_ORDER đọc qua fw_printenv phải khớp, B ghi
duy nhất SBK_LAB_MARKER=boot UUID qua batch flush, native reader kiểm lại sau;
A/cold restart chỉ đọc. Host kiểm cùng marker, raw CRC/counters/tail/disk hashes.
Checkpoint r2 đã kiểm Linux marker write/readback/reboot, không nhận tool build
đơn lẻ là Linux write pass. [Kết quả và giới hạn](ota-uboot-env-tools-checkpoint.md).
R1 prep đã fail closed trước VM vì dependency loop variable che executable name;
regression nhỏ tái hiện hai binary trùng destination. Đã tách tên biến, thêm tests
hai executable/share libs và conflict-preserves-bytes; r2 đạt12 Python cases và
QEMU35,006s.9 C++ units/probe đúng hash được reuse theo source không đổi, không
rebuild firmware hoặc C++ app. Host raw CRC/marker/counters/tail cùng khớp.
Marker không health confirmation; cần native CRC proof trước writer, fixed LAB
profile và actual NOR readback/reboot. RAUC1.15.2 default backend ghi từng key riêng
và không biết sbk operation/deadline; production cần guarded batch backend/receipt/
quiescence/redundancy, không xem CLI thành effect grant. Parser full-order là
baseline B cũ; [U3D3](ota-rauc-target.md) đã kiểm subset/empty order, đủ disabled
counters/canonical bootname mapping và readonly RAUC RPC/Mark-denied. Chưa mở
RAUC mark-bad/mark-good effect hoặc cấp quyền từ fw_env metadata.
