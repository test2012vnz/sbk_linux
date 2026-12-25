# U3D3 — RAUC ARM64 trong QEMU

Ngày02/12/2026, đang triển khai theo [plan](ota-rauc-target-plan.md). Source hiện
có subset/empty BOOT_ORDER với đủ counters, canonical slot↔bootname mapping và
custom handler chỉ đọc. Native/ARM build và actual RAUC/private D-Bus trên guest
đã đạt [checkpoint U3D3](ota-rauc-target-checkpoint.md). Root effect grant còn mở;
status/Mark-denied không chứng minh signed inactive install hoặc health confirm.

## Cross-build ngoại tuyến trên Ubuntu VMware

Ngày 05/12/2026, RAUC 1.15.2 build thành công trên Noble x86_64 với source lock,
27 gói đích, cùng role và cờ Meson của recipe target. Bản recipe tạm giữ
`needs_exe_wrapper=true`, bỏ `exe_wrapper` và bước chạy `rauc --version`.
Đối chiếu version từ Meson và `config.h`. SHA của binary RAUC trùng artefact
ARM64 R2. Recipe guest dùng `rauc --version` để xác nhận trên ARM64.
[Meson cross compilation](https://mesonbuild.com/Cross-compilation.html).

Đối chiếu `DT_NEEDED`, interpreter, SHA và các yêu cầu GNU symbol-version của
RAUC/D-Bus bằng `readelf`. Thêm tám gói thư viện ARM64 vào sysroot LAB theo chỉ
mục APT đã ký, gồm các phụ thuộc của `libsystemd` và `dbus-daemon`. Sau khi bổ
sung, RAUC có 16 file ELF trong closure và D-Bus có 17, mỗi nhóm gồm binary và
interpreter. Kiểm khớp 37 và 39 quan hệ version tương ứng.
[Báo cáo ABI](../../build/evidence/native-arm64-rauc-offline/attempt1/version-needs.json).

Metadata `sbk.edge.rauc-target-offline` tách riêng với format guest. Cache
`~/work/sbk-arm64-rauc-offline` trên VM giữ ELF, sysroot, gói bổ sung và báo
cáo. `target_version_run`, `guest_service_verified`, `effect_grant_verified`
và `install_authority` đều là `false`. Còn kiểm chạy trên ARM64, D-Bus trong
guest, boot/NOR và cài/rollback thực tế.
[Manifest evidence](../../build/evidence/native-arm64-rauc-offline/attempt1/reports.sha256).

## Artifact Manager registry v3 trên VMware

Checkpoint ngày 05/12/2026 build Release ARM64 bằng toolchain compile-only
đã có, với overlay CMake riêng được lưu trong evidence. Bộ LAB current,
fallback và candidate có Manager đã strip giữ cả reader v1/v2 và note
độc lập `sbk.config.branch-registry:3`. Các helper Root giữ note lineage
checkpoint v2 và lệnh thu hồi của cùng source snapshot.

Audit giải nén bốn ảnh ký, đối chiếu raw hash, kernel, BOM, executable và
metadata reader. Probe native kiểm chữ ký, component thực trong bản sao
private và reader v3 của cặp current/fallback. Đảo vai trò slot vẫn dùng
cùng hai reference generation 0 ngoài raw image. Fallback âm tính gỡ riêng
note v3 vẫn qua chữ ký và component, rồi dừng ở gate reader.

Fixture dùng UID 1000 sau khi xóa capability, kho staging 0700 và CA
0600. Mode bản sao executable loại bit ghi nhóm/khác, SHA component giữ
khớp ảnh đã ký. Các lần đầu bị từ chối do quyền của fixture được lưu cùng
bằng chứng. Chứng thư ký LAB hết hạn 14:26:13 UTC ngày 06/12/2026.
Signed boot/NOR, service ARM64 và toàn luồng thu hồi/confirm/rollback trên
target vẫn cần nghiệm thu theo BSP/profile/layout tương ứng.
[Báo cáo](../../build/evidence/native-arm64-rl09-manager-v3/report.json),
[proof native](../../build/evidence/native-arm64-rl09-manager-v3/signed-report.json).

## Recipe cho guest ARM64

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
readonly=true cho cả hai; activate-installed=false. Data/status ở /run tmpfs2MiB (chỉ LAB: mất sau reboot; bản production phải đặt statusfile trên phân vùng bền),
`bundle-formats=verity` như mọi cấu hình phía host, nên daemon không nhận bundle plain,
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
