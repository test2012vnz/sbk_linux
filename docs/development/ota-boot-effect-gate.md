# U3D4A — Guarded NOR primitive trong QEMU

[Nhóm B](ota-rauc-effect.md) đang đổi current source sang hook v3/journal v2 để
thêm requester lifetime, crash/recovery và RAUC write path. Evidence A bên dưới
là baseline đã chạy; không phải test pass của source B đang triển khai.

Theo [kế hoạch](ota-boot-effect-gate-plan.md), nhóm A đã đạt native/ARM và actual
QEMU [checkpoint](ota-boot-effect-gate-checkpoint.md) với wire v2. Chưa có production
grant. Main catalog vẫn install=false; signed install/health/RAUC write path
và full target admission là các bước bắt buộc còn mở của U3D, không đổi mục tiêu.

## Boundary thực và provenance

`build-guarded-uboot-env.py` clone source/build U-Boot LAB đã pin vào fresh /var/tmp,
thêm local guard C/header/patch có SHA và build riêng envtools. Không sửa firmware
workspace/SDK cũ, không host execute fw_env. New metadata khác unguarded tool;
package kiểm source/firmware/sysroot/hash và measured ARM64 ELF closure.

Patch chặn file temp/write, UBI, redundant flags và unsupported geometry trước
đường ghi. Chỉ NOR128MiB/erase256KiB/env16KiB/offset64MiB của QEMU LAB được hỗ trợ,
không mở backend cho board/model khác. Hook còn kiểm LAB rootfs marker/QEMU DT,
actual MTD char/ioctl geometry, root-owned fd, inherited parent channel/owner lease.

Private wire v2 chỉ giữa fixed LAB parent/child, native little-endian Linux ABI;
không public IPC hoặc file config cấp quyền. FD3 là SOCK_SEQPACKET riêng, parent
kiểm SCM_CREDENTIALS/PID/UID thực, child kiểm SO_PEERCRED/getppid. FD4 chứa script
memfd đã seal, chỉ ba key được parent admit trong proposal: BOOT_ORDER và hai LAB
marker. Parent so toàn variables/CRC, không log/export environment. FD6 pin owner
flock tới child exit; spawn đóng FD không liên quan. Marker/fixture không là signed
release admission hoặc proof đủ job/hardware/config/data của sản phẩm.

Hook giữ request SHA/operation/original MONOTONIC+BOOTTIME/deadline≤5s/suspend≤5ms,
boot UUID; không đọc global grant hoặc gia hạn theo receive time. Kiểm live trước
unlock, rehash toàn erase sector và kiểm lại ngay trước first MEMERASE. Sector tail
đã đọc để restore phải cùng preimage, không chỉ environment16KiB. V2 còn bind SHA
của toàn candidate sector buffer vào proposal, để parent kiểm chính tail buffer
sắp restore; preimage còn nguyên không tự chứng minh buffer đã đọc trước đó đúng.
Wire v1 checkpoint sơ bộ không được reuse cho source v2. Khi erase bắt đầu,
tool finish flush rồi parent resolve/readback; hết hạn sau effect không chứng minh
đã hủy và không dùng làm lý do bỏ dở restore. Đây là cooperative syscall boundary,
không hard realtime hoặc chống attacker full root.

## Intent, receipt và boot

QEMU thêm journal ext4 file image16MiB riêng (/dev/vdd, serial SBKLAB-journal),
chỉ guest mount/write tại /state. Boot/root A/B vẫn readonly, RAM256MiB/hai NIC.
LAB parent tạo/fsync bounded exclusive intent trước gửi permit, kiểm lại native
view sau I/O. Valid batch đổi order B A→A B cùng operation/boot marker trong một
flush; không đổi tries hoặc khẳng định health. Parent chờ/reap child trước readback,
cố ý không dùng exit status làm completion ACK (chưa cắt reply D-Bus thật);
exact proposed environment+unchanged sector tail
mới cho phép fsync receipt. Không dispatch lần hai để thử lại khi mất ACK.
Sau khi đã gửi permit, kể cả send outcome không rõ hoặc join timeout, cleanup
không SIGKILL writer; giữ lease và chờ quiesce. Khi chưa grant mới được kill child
chờ request. Availability/owner crash/reconcile vẫn phải kiểm ở phase kế tiếp.

Missing/expired/revoked/stale-request/wrong-boot/outside-scope scenarios phải có guard-specific denial và
byte-for-byte full sector không đổi. A/cold boot chỉ đọc receipt/markers, boot UUID
gốc phải khác boot hiện tại; counter advancement vẫn do actual U-Boot. Host raw
CRC/order/counters/marker/tail/readonly hashes là oracle độc lập. Vì order được
chủ động đổi, mode này không nhận B→A là natural tries-exhaustion fallback proof;
U3D1/U3D3 baseline giữ evidence exhaustion riêng.

Chưa crash owner/lease recovery proof, redundant environment/power-cut-safe write,
Root durable production journal/complete admission hoặc protected RAUC operation
instance. Các giới hạn này giữ mở, không lấy LAB receipt qua reboot làm OTA hoàn tất.

Journal này là fixture của owner LAB, chưa một production journal parser/recovery
đã nghiệm thu trước corrupt/malformed/namespace replacement. Không lấy record để
khôi phục install grant. Sáu denial đã kiểm trước effect; post-grant cancellation,
owner death và timeout khi erase đang active còn cần fault injection riêng. R5 sửa
cleanup không kill sau permit; successful write/readback/reboot đạt, chưa nhận
những fault chưa chạy là đã pass. C4C2 SIGCONT reliability vẫn mở.

## Build/chạy và checkpoint

Chỉ LAB/test targets, không install guarded tool/coordinator vào production component.
`cmake --build NATIVE_BUILD --target sbk-edge-boot-effect-lab sbk-edge-boot-effect-tests`
và `NATIVE_BUILD/tests/sbk-edge-boot-effect-tests` kiểm sáu clock/boundary cases.
ARM chỉ cần build `sbk-edge-boot-effect-lab`; dùng cùng SDK/ABI của guest.

```sh
python3 tools/ota/build-guarded-uboot-env.py \
  --uboot-json "$UBOOT_JSON" --sysroot "$RUNTIME_SYSROOT" \
  --cross-prefix "$CROSS_PREFIX" --output "$NEW_PRIVATE_OUTPUT"
```

Output phải fresh /var/tmp, recipe dùng pinned Bison/Flex riêng và compiler alias
gốc để cloned .config khớp byte. Make chỉ envtools; firmware/config gốc giữ hash.
Đưa `--guarded-env-json FILE --boot-effect-lab ARM_ELF` vào runner U-Boot, cùng
native probe/runtime sysroot/MTD/envtools flags. Bốn RAUC flags optional theo U3D3;
checkpoint A dùng cả readonly RAUC để kiểm composition. Package guard/source/hook/
wire/patch và ELF closure phải hash đúng, old metadata wire v1 không được reuse.

R5 giữ622 source inputs,32 native/Python cases và QEMU66,070s đạt; reuse guarded
tool v2 khi chỉ coordinator cleanup đổi. Sáu denied scenarios giữ nguyên full
sector, một granted batch và receipt/operation giữ qua ba boot. Host debugfs
read-only kiểm intent/receipt trực tiếp trong journal16MiB sau cold restart,
khớp operation/boot/after và một dispatch; không mount/ghi host block device.
Đây là component checkpoint, chưa full gateway/RAM peak hoặc full matrix/CI.
