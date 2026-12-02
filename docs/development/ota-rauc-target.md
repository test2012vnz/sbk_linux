# U3D3 — RAUC ARM64 trong QEMU

Ngày02/12/2026, đang triển khai theo [plan](ota-rauc-target-plan.md). Source hiện
có subset/empty BOOT_ORDER với đủ counters, canonical slot↔bootname mapping và
custom handler chỉ đọc. Native/ARM build và actual RAUC/private D-Bus trên guest
đã đạt [checkpoint U3D3](ota-rauc-target-checkpoint.md). Root effect grant còn mở;
status/Mark-denied không chứng minh signed inactive install hoặc health confirm.

Target policy `rauc_qemu_service` tham chiếu source pin RAUC1.15.2, role riêng
readonly-service; giữ historical source policy của host verifier để không phá
metadata đã pin.27 Ubuntu ARM64 dependencies khóa exact version/hash trong
packaging/ota/qemu-rauc-dependencies.json từ signed archive metadata. Sysroot mới
copy base ABI rồi extract private packages, không sửa SDK/toolchain/apt host.

`prepare-rauc-target.py --host-tool-json FILE --base-sysroot ROOT --cross-prefix PREFIX --packages DIR --output NEW`
kiểm source/tool/manifest/package version/hash, data-only source extraction bounded;
cross/native pkg-config wrappers riêng để codegen dùng host và link dùng ARM64.
Build service=true/create-network-streaming=false/JSON enabled; chỉ chạy --version
qua qemu-user trên host. Không installer/mount/slot writes trên host hoặc signing
private key trong target. Metadata không grant install dù service binary có API.

R1 configure đã fail ở compiler sanity: GCC relocated prefix chọn libc linker
script từ original SDK ngoài new sysroot nên absolute /usr/aarch64-linux-gnu paths
không được rebase. Recipe nay ưu tiên new sysroot cross-lib directory/rpath-link;
không sửa linker script/SDK host. R2 dùng fresh root kiểm recipe, không app matrix.

R2 target build đã đạt: configure9,256s/build7,954s/qemu-user --version0,065s,
RAUC binary SHA7b5d42174d6150fa528bdb29b8d97b2fd928229c8936348ade618eb367716d2c.
Native/ARM probe và handler vẫn build bằng SDK cũ; runtime closure dùng new sysroot,
được stage cùng measured ELF/interpreter/NEEDED và chạy thực cả ba guest boot.
fw_env được build riêng4,644s với new sysroot; firmware/config U-Boot không đổi.
Ubuntu OpenSSL3.0.13 LAB runtime không đổi lựa chọn TLS/crypto production của dự án.

Profile LAB v2 là file riêng qemu-nor-boot-source-v2.json: id canonical, bootname
U-Boot, serial thực được map rõ. Prototype profile v1 không tự upgrade/fallback;
không migration Manager config/data hoặc đổi canonical slot ID đã phát hành.
Order subset/rỗng không bỏ counters của disabled slot, không biến unavailable
thành zero. Handler get-current khác get-primary (booted last trial có thể LEFT0),
get-state là bootloader availability, không health proof; mọi set command từ chối
trước đọc profile/device. Vẫn chưa Root publication/bootstrap production.

## Guest service và giới hạn quyền

`qemu-rauc-system.conf` khai báo custom backend, rootfs.0/A/vdb và rootfs.1/B/vdc,
readonly=true cho cả hai; activate-installed=false. Data/status ở /run tmpfs2MiB,
public CA riêng tại /etc/rauc/lab-ca.pem. Rootfs/boot images đều QEMU readonly.
`qemu-rauc-dbus.conf` chỉ private Unix socket, EXTERNAL auth, bounded connections/
messages/FDs, mặc định deny và chỉ UID0 được dùng. Không bind TCP/public bus.

Launcher `sbk-edge-rauc-process-lab` chỉ có ba role cố định dbus/rauc/denied, kiểm
marker rootfs và QEMU device-tree trước exec, clear env rồi đặt fixed paths. D-Bus/
RAUC có UID0 nhưng CapPrm=CapEff=0, NoNewPrivs=1; các kernel values được đọc lại
từ actual process. Vì đây là LAB boot-source đọc root-owned MTD, chưa chuyển thành
production service sandbox hoặc cấp raw device cho updater UID21005. UID65534
probe bị EACCES ở socket path0700; đây là OS ACL, không API RBAC regression.

Guest gọi actual RAUC status qua D-Bus, đối chiếu JSON booted/primary và từng slot
với native root/UART counters. Khi B đang chạy LEFT0, booted=B nhưng primary=A,
boot_status của B là bad; không gọi bad là runtime health failure. Actual D-Bus
Mark-good phải đến handler và bị từ chối exit3, không nhận usage/network error
thành denial. SHA256 raw environment trước/sau RPC phải bằng nhau, native reader
kiểm lại; host kiểm CRC/counter/tail/marker sau reboot/cold restart độc lập.

dbus-daemon có cảnh báo không nâng fd limit lên65536 khi đã xóa capability;
bus/RPC vẫn chạy, giữ message/connection/FD caps của profile. Không thêm lại
capability chỉ để bỏ cảnh báo. PSS/MemAvailable là mẫu đo với bare boot+RAUC,
chưa bao gồm toàn gateway, install peak hoặc reservation RAM của board.

## Build/chạy nhóm

Native build targets `sbk-edge-boot-source-tests sbk-edge-boot-source-probe
sbk-edge-boot-handler-lab sbk-edge-rauc-process-lab`; ARM build ba lab executables
cùng ABI. CTest `ota-qemu-boot-format`, `ota-qemu-mtd-modules`,
`ota-boot-handler-contract` giữ regression trực tiếp, không chạy full matrix.
RAUC target recipe ở trên, fw_env recipe theo [U3D2C](ota-uboot-env-tools.md).

Thêm bốn cờ vào native-source QEMU runner: `--rauc-target-json FILE
--boot-handler ARM_ELF --rauc-launcher ARM_ELF --rauc-keyring PUBLIC_PEM`.
Phải có đủ bốn và native source probe/MTD; env-tools optional chỉ LAB marker.
probe-sysroot phải đúng new target runtime metadata; envtools metadata cũng phải
đúng sysroot đó. Machine ID riêng của lần prepare, giống nhau ở A/B, được ghi
trong inputs. Không stage private signing key hoặc dùng image cho board thật.
