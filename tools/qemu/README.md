# QEMU lab tools

## U3D5C2A: actual gateway trong signed A/B images

Package helper nhận thêm `--gateway-boot-packages PINNED_USERSPACE_DEBS` để tạo
explicit LAB package v2 với measured Python/runtime và shared launch fixtures.
Signed runner dùng `--gateway-package-json META` cùng trial helpers; default clock
model là wall. `--gateway-clock-model instruction` opt-in là functional icount
giống gateway lab cũ, không timing/production proof. Data/journal64MiB giữ config
free-space floor16MiB, hai rootfs256MiB và RAM256MiB/hai NIC; SDK/sysroot reuse.

[Technical/checkpoint](../../docs/development/ota-gateway-startup.md) giữ bảy boot
actual four-service/telemetry/catalog/persistent owners và independent SQLite/disk
audit đã đạt. Chưa main admission/fresh RAUC grant/repeated healthy boots, riêng
swap/OOM gate/physical timing hoặc board support. Không gọi file backend là RAUC.

## U3D5C1: kernel riêng từng slot và gateway files

Signed-install trial nhận thêm explicit `--gateway-package-json` từ
`prepare-gateway-ota-package.py`. Package chỉ chứa installed stripped ARM ELFs và
runtime closure có hash; mỗi rootfs256MiB có /boot/Image riêng, boot disk chỉ script.
Actual confirm/fallback/cold và independent audit đã đạt với RAM256MiB/hai NIC.
[Technical/checkpoint](../../docs/development/ota-kernel-gateway-image.md) giữ rõ:
chưa chạy full services/health/admission, chưa production image hoặc board support.

## U3D5B: installed image boot/trial

Signed-install runner nhận `--trial confirm|fallback --trial-lab ARM_ELF
--guard-launcher ARM_ELF` đồng thời. Mode/init nằm trong candidate trước ký; guest
actual RAUC cài B rồi Mark-only Root broker kích hoạt. Positive probation LAB2s
Mark-good/cold B, negative tự hết counter/fallback/cold A; host không setenv sau
bootstrap hoặc thay disk B. Journal v3 dành riêng actions B, v2/default Mark-A giữ
contract. [Technical/checkpoint](../../docs/development/ota-installed-boot-trial.md)
có source/hash/sequences và giới hạn: chưa full gateway/production health/admission
hoặc kernel pairing. Không coi cold historical no-write là healthy boot policy.

## U3D5A: signed inactive install

`run-ota-signed-install-lab.py` là mode riêng: actual U-Boot boot A, B guest-write/
disabled, boot/A/payload disks readonly. Dùng pinned RAUC host để tạo verity bundles
với private LAB signer, target RAUC Install xác minh chữ ký/current RTC UTC và ghi
B; Root chỉ nhận no-op mark-bad B đã disabled, không activation. Không host mount/
loop/block write hoặc production provisioning. [Technical/checkpoint](../../docs/development/ota-signed-install.md)
giữ test/audit đã đạt, lỗi dung lượng WSL trước đó và evidence resume chỉ đọc.

## U3D4B: RAUC Mark qua Root broker

`run-ota-uboot-lab.py` nhận đồng thời ba cờ LAB `--rauc-effect-lab`,
`--rauc-boot-client`, `--rauc-guard-launcher` trỏ đến ba ARM helper ELF tương ứng.
Chúng yêu cầu guarded envtool v3 và RAUC target metadata; không tự kích hoạt trong
production packaging. Runner kiểm bảy denial, hai owner-crash/recovery cases,
actual Mark/duplicate/expired/foreign-session qua ba boot RAM256MiB/hai NIC.
Journal ext4 guest16MiB và NOR được guest ghi; slot disks vẫn readonly. Đây chưa
phải signed inactive install hoặc full updater admission. Xem [technical và
checkpoint](../../docs/development/ota-rauc-effect.md) để lấy provenance/giới hạn;
không lấy source v2/journal v1 làm evidence của wire v3/journal v2.

## ARM64 dynamic IPC tests trên host Linux

Các test kiểm descriptor-based filesystem policy cần giữ nguyên root path khi chạy user-mode. Helper dùng dynamic loader của sysroot tường minh và Cortex-A53; không đổi permission hoặc tạo symlink ở root host:

```sh
bash tools/qemu/run-arm64-user-test.sh "$ARM_BUILD/toolchain" \
  "$ARM_BUILD/tests/sbk-edge-archive-catalog-ipc-tests"
```

Manager config tests và archive catalog bridge tests tự dùng helper qua target-specific CTest emulator. Global toolchain/target khác giữ nguyên. Cách `qemu-aarch64 -L sysroot` có thể rewrite open("/") sang prefix rồi làm relative openat đi sai root; không bỏ filesystem security checks để làm test pass. User-mode không tạo kernel guest, hai NIC hoặc RAM256MiB. [Contract và checkpoint](../../docs/development/ota-archive-catalog-ipc.md).

## Startup LAN và factory reset polling ARM64

Chọn `--startup-polling-reset` cho cả build/run wrapper thay `--manager-runtime-polling`. Binary vẫn lấy từ các component package. Bài kiểm hai boot trên cùng data image yêu cầu Connector restart count bằng 0 khi LAN chưa có IP, reset cả site/network và polling về epoch mới/revision 1, giữ epoch này qua boot sau, LAN đọc được và WAN bị từ chối. [Plan/evidence](../../docs/development/startup-polling-reset-plan.md) · [Contract](../../docs/development/startup-polling-reset.md). RAM 256 MiB/hai NIC, tunnel hoãn; reboot sạch không là power-cut eMMC.

## Manager polling và foreground composition ARM64

`--manager-runtime-polling` kiểm ba service foreground qua supervisor, file config/CAS, rollback last-good, tự restart khi Manager/Runtime crash và giữ revision qua hai boot trên cùng data image scratch. RAM 256 MiB, đúng hai Ethernet WAN/LAN, tunnel để sau. Master ngoài guest qua TAP đọc IEC104 từ vòng poll và kiểm WAN deny/down/up. Runner stage Runtime/Manager từ CMake components, tạo gói/checksum. [Contract và phần chưa nghiệm thu production](../../docs/development/manager-runtime-polling.md).

```sh
bash tools/qemu/build-arm64-wan-lan.sh --manager-runtime-polling BUILD HOST_PROTOC HOST_PROTOC_SHA256
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --manager-runtime-polling BUILD KERNEL_RELEASE NEW_EVIDENCE
```

Kết quả nằm trong `result.txt`, `evn-lan-master.json` và thư mục `reboot/`. Data image được unmount trước poweroff, boot ID phải đổi và revision 4 phải giữ. Đây là config persistence qua reboot sạch, chưa kiểm mất nguồn storage. Watchdog host cho composition này 300 giây mỗi boot để chứa nhiều lần restart dưới TCG; gate DUT 90 giây, gate RAM/quality/network không đổi.

Helper tạo/chạy disk image, guest/network lab và thu evidence khi được duyệt. Chỉ thao tác artifact cách ly, không dùng block device của máy phát triển. Hardware profile ở `board_profiles/qemu-arm64/`, testcase ở `tests/qemu/`.

## WAN/LAN trên QEMU x86_64 256 MiB

Runner kiểm checksum của rootfs C1 rồi tạo image thử và đĩa dữ liệu mới trong thư mục tạm. Chạy trên Linux x86_64 cùng ABI với image C1. Kernel guest cần có virtio-net, veth, network namespace, ext4, procfs và devtmpfs. Host cần QEMU packages của VP01, toolset DHCP N3, Python 3, `ip`, `ss`, `unshare`, `debugfs` và `mke2fs`. Ba đường dẫn artifact mặc định nằm dưới `build/`. Có thể ghi đè bằng `SBK_C1_EVIDENCE`, `SBK_QEMU_DEBS` và `SBK_N3_TOOLS`.

```sh
cmake --build build/linux-release --target sbk-edge-net-agent-lab sbk-edge-qemu-wan-lan-load
bash tools/qemu/run-wan-lan-256mib.sh "$GUEST_KERNEL" \
  build/linux-release/tests/sbk-edge-net-agent-lab \
  build/linux-release/tests/sbk-edge-qemu-wan-lan-load build/evidence/qemu-wan-lan-256mib
```

Runner yêu cầu thư mục evidence mới. Nó ghi log serial, phiên bản QEMU, lệnh boot, checksum đầu vào và kết quả JSON. [Luồng kiểm và tiêu chí](../../docs/development/net-agent-lab.md#checkpoint-wanlan-qemu-256-mib).

## WAN/LAN trên QEMU ARM64 256 MiB

Lab cross-build chạy trên Linux x86_64. `SBK_ARM64_PACKAGES` mặc định là `build/qemu-arm64`. Thư mục này cần ba nhóm gói đã xác minh từ nguồn Ubuntu. `toolchain-debs/` chứa GNU aarch64 cross toolchain. `userspace-debs/` chứa thư viện OpenSSL đích, Python, iproute2, util-linux, dnsmasq và các dependency ARM64 tương ứng. `debs/` chứa QEMU user/system trên host, tiện ích zstd, kernel và module, BusyBox ARM64. `SBK_QEMU_DEBS` trỏ tới bộ dependency host của QEMU VP01. Dùng thư mục build trên filesystem Linux để bảo toàn quyền và symlink khi giải nén gói.

```sh
bash tools/qemu/build-arm64-wan-lan.sh "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-wan-lan-256mib
```

Build script chạy Release và kiểm checksum `protoc` trước khi configure. Runner tạo hai đĩa ext4 mới, kiểm ELF AArch64 và loader, rồi boot `virt` với `-m 256` và đúng hai NIC cách ly. Runtime và Manager lab vào profile 256 MiB bằng chế độ `serve-256mib`. Cấu hình phần cứng và WAN/LAN vẫn là file JSON.

Runner dùng Cortex-A53, hai vCPU và `-icount shift=0,sleep=off` cho kiểm chức năng và RAM. Deadline dịch vụ được thực thi theo đồng hồ ảo của guest. Số độ trễ trong log chỉ dùng để phân tích bài lab. [Luồng kiểm và tiêu chí](../../docs/development/net-agent-lab.md#checkpoint-wanlan-qemu-256-mib).

Để net-agent điều khiển trực tiếp hai NIC virtio, chạy `run-arm64-wan-lan-256mib.sh --direct-virtio` với cùng ba đối số. Host cần quyền `CAP_NET_ADMIN`, `/dev/net/tun`, `unshare` và toolset DHCP N3. Runner tạo hai TAP trong namespace tạm và lưu log peer DHCP cùng snapshot link/route trong thư mục evidence. [Luồng direct virtio](../../docs/development/net-agent-lab.md#net-agent-lab-điều-khiển-nic-virtio).

`--carrier-probe` dùng với direct virtio để bẻ carrier WAN qua socket QMP trong thư mục tạm. `--wall-clock` dành cho đo chẩn đoán TCG riêng. `--pty-probe` kiểm serial hai chiều theo inventory. `--rtu-probe` chạy cả PTY và libmodbus, cần hai gói ARM64 `libmodbus5` và `libmodbus-dev` bản `3.1.10-1ubuntu1` dưới `SBK_ARM64_PACKAGES/rtu-debs/`. Runner build probe ARM64 trong scratch, ghi JSON serial riêng và chạy tiếp checkpoint WAN/LAN trong cùng guest. [Kết quả PTY/RTU](../../docs/development/qemu-arm64-pty-plan.md).

### DV01 RTU dưới tải WAN/LAN và IPC

Đặt hai gói libmodbus ARM64 đã xác minh trong `rtu-debs/` và manifest `rtu-debs.sha256` ở thư mục cha. Tên gói trong manifest tính tương đối từ `rtu-debs/`. Build opt-in giải nén thư viện vào `ARM_BUILD/rtu-lab/`. Runner đưa binary lab và thư viện runtime vào guest.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --dv01 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --dv01 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-dv01-256mib
```

`dv01-check.json` ghi kết quả kiểm timeout và cách ly phản hồi đến muộn trong chính guest. `result.txt` ghi số đọc từng bus khi bắt đầu tải IPC, trước khi WAN mất lease, trong lúc WAN mất lease và sau khi WAN lấy lại lease. Sampler đo RAM khả dụng và PSS của cả tiến trình mô phỏng RTU cùng các service đang chạy. [Tiêu chí và evidence DV01](../../docs/development/dv01-rs485-transport-plan.md).

### DV02 Modbus TCP và RTU đồng thời

`--dv02` bật thêm pool và scheduler TCP trên cấu hình DV01. Guest chạy scheduler test và `dv02-check.json` trước khi lấy lease WAN. Khi tải bắt đầu, hai thiết bị TCP giả lập chỉ bind loopback phía guest. Một thiết bị trả dữ liệu và thiết bị còn lại nhận request rồi im lặng. `result.txt` lưu số lượt đọc, số timeout và PSS của TCP fixture cho các pha cùng RTU và IPC.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --dv02 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --dv02 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-dv02-256mib
```

[Tiêu chí và evidence DV02](../../docs/development/dv02-tcp-pool-scheduler-plan.md).

### DV03 Snapshot canonical từ Modbus

Build dùng cùng mục tiêu với DV02. Chạy `--dv03` để fixture kiểm `good`, `partial`, `communication_error` và `stale` trên mẫu Modbus thực tế trong lab. Kết quả `snapshot_probe` ghi số publication đã kiểm và transition epoch mô phỏng trên từng thiết bị. Tải WAN/LAN và IPC vẫn chạy cùng lúc.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --dv03 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --dv03 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-dv03-256mib
```

[Contract và evidence DV03](../../docs/development/dv03-canonical-point-plan.md).

### DV04 PM5300 theo file mapping

`--dv04` đưa profile PM5300 v1 vào guest và gắn nó với bus fixture `rs485_1`. Simulator dùng golden words độc lập và trả exception cho block tần số ở các lượt xen kẽ. Bài tải kiểm giá trị, snapshot `partial`, stale và đổi epoch mô phỏng trong lúc RTU bus thứ hai, TCP, IPC và WAN/LAN cùng chạy. `meter_profile` trong `result.txt` ghi số lượt `good` và `partial`.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --dv04 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --dv04 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-dv04-pm5300-256mib
```

[Contract và evidence DV04](../../docs/development/dv04-device-profile-plan.md).

`--dv04-sg33cx` ghép thêm SG33CX trên `rs485_2`. Simulator gửi device code khác rồi mới gửi code đúng qua FC04. Sau khi identity pass, mỗi lượt xen kẽ có sentinel ở điện áp và công suất. `inverter_profile` trong `result.txt` ghi kết quả identity và số snapshot theo quality. Dùng cờ `--dv04-sg33cx` cho cả build và runner với các đối số như trên, và chọn thư mục evidence mới.

### DV05 EH12 qua Modbus TCP

`--dv05` giữ hai profile RTU và thêm peer TCP loopback `eh12.emu` vào scheduler hai worker. `pcs_profile` ghi số lần poll theo phase và số lượt của từng kịch bản sạc, xả, idle, inactive, SOC sai, faulted PCS, alarm và health mất reply. Mục `feedback` ghi dispatch mô phỏng, đọc lại FC03 sai và đúng, và quan sát công suất trong lần FC04 kế tiếp. Bài tải vẫn gồm peer im lặng, IPC và chu kỳ mất/khôi phục WAN.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --dv05 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --dv05 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-dv05-eh12-256mib
```

[Contract feedback PCS/BESS](../../docs/architecture/storage-feedback.md).

### DV06 tải fleet 60 đến 300 thiết bị

`--dv06` thêm fixture fleet TCP vào bài DV05. QEMU hoàn tất hai sweep ở mỗi mức cấu hình trong pha ổn định trước khi ngắt WAN, rồi duy trì mức 300 qua mất lease và phục hồi. `result.txt` ghi số thiết bị, Unit ID theo từng endpoint, mẫu đọc được, timeout/backoff, queue watermark, tuổi mẫu và PSS của tiến trình chứa cả client lẫn simulator.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --dv06 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --dv06 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-dv06-fleet-256mib
```

[Kế hoạch và evidence DV06](../../docs/development/dv06-fleet-capacity-plan.md).

### CT01 site power shadow

`--ct01` chạy snapshot PCC/PV/PCS từ ba profile DV05 qua evaluator shadow trong pha ổn định, mất WAN và phục hồi. `site_power` trong `result.txt` ghi số mẫu theo reason, số đo PCS, tuổi và độ lệch mẫu, latency hàm C++ và kết quả gate stale/owner. Peak PSS của tiến trình shadow nằm trong mục `memory`.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --ct01 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --ct01 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-ct01-recheck
```

[Kết quả CT01 và giới hạn của phép đo](../../docs/development/ct01-site-aggregation-plan.md#checkpoint-ct01).

### CT02 arbitration EH12

`--ct02` giữ bài CT01 và bật arbitration ở EH12 TCP lab. Probe thử lệnh ưu tiên cao, ID lặp, mất lease khi adapter đang bận, runtime epoch mới và lệnh hết hạn. Với lệnh thắng, adapter mô phỏng dispatch và đọc bằng FC03/FC04 qua scheduler. Mục `arbitration` ghi thời gian từ admission đến readback và effect.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --ct02 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --ct02 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-ct02-recheck
```

[Kết quả CT02](../../docs/development/ct02-command-arbitration-plan.md#kết-quả-ct02).

### CT03 anti-export và Solar ceiling

`--ct03` giữ CT01/CT02 và dùng thêm một PM5300 mô phỏng qua PTY thứ ba dành riêng cho công tơ nhánh. Sau khi WAN phục hồi, fixture đổi phụ tải, ngắt điểm công suất nhánh và đưa mẫu trở lại khi IPC còn chạy. Kết quả `control_limits` ghi trần PV, ngân sách sau reserve, lý do giữ/nới, thời gian qua Modbus và độ trễ hàm tính.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --ct03 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --ct03 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-ct03-recheck
```

[Kết quả CT03](../../docs/development/ct03-anti-export-solar-ceiling-plan.md#kết-quả-ct03).

### CT04 BESS và TOU

`--ct04` giữ CT01–CT03 và chạy lịch TOU cùng guard đổi chiều trên EH12 TCP. Fixture đọc bằng chứng 0 W và sạc −200 W qua FC03 rồi FC04. Mục `bess` ghi target, ngân sách xả và thời gian quan sát effect. Số đo dùng ngân sách PCC/PV khai báo trong probe.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --ct04 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --ct04 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-ct04-recheck
```

[Kết quả CT04](../../docs/development/ct04-bess-tou-plan.md#checkpoint-ct042).

### NB03 đọc Modbus EVN qua LAN

`--nb03` giữ tải CT01–CT04, thêm listener đọc EVN trên IPv4 LAN của guest và master ở namespace TAP peer. Master đọc cả hai Unit ID, kiểm FC04/FC02, cắt một frame giữa chừng để kiểm timeout, rồi thử kết nối tới IPv4 WAN trước khi WAN mất lease. Fixture bỏ PCC khỏi capture thứ hai để đo 0 trên dây và bit Device_Status. Evidence có `evn-lan-master.json`, trạng thái listener trong `result.txt` và serial log.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-nb03-evn-recheck
```

[Technical và phạm vi NB03](../../docs/architecture/evn-northbound.md).

### NB03 điều khiển EVN trên LAN

`--nb03-control` chạy lại bài đọc EVN và thêm master có quyền ghi qua TAP LAN. Fixture dùng Runtime owner cho admit, claim và commit policy trong RAM. Master kiểm kW/%, FC01/FC03, gate enable, nửa word qua reconnect, master cạnh tranh, lệnh hết hạn và mất lease. Mục `evn_northbound.control` ghi policy trước commit, sau commit và trạng thái cuối.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03-control "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-control "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-nb03-evn-control-recheck
```

[Kết quả EVN control](../../docs/development/nb03-northbound-projection-plan.md#checkpoint-evn-control-và-runtime-owner).

### SolarBK đọc và điều khiển qua LAN

`--nb03-solarbk` chạy cả EVN và SolarBK trên cùng listener, với SolarBK Unit 100. Master TAP kiểm telemetry, FC03/FC06/FC16, lệnh đôi PV/PCS, quyền ghi, lease cạnh tranh và thu hồi target khi mất mẫu hoặc disconnect. Số giao dịch và thời gian đọc nằm trong mục `solarbk` của `evn-lan-master.json`. Coverage và trạng thái trước/sau commit có trong kết quả guest.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03-solarbk "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-solarbk "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-nb03-solarbk-control-recheck
```

[Wire contract và giới hạn hiện tại](../../docs/architecture/solarbk-northbound.md).

### IEC104 golden và listener LAN trên ARM64

Build dùng archive lib60870-C đã khóa cùng sysroot hiện có. CTest chạy bộ golden bằng emulator ARM64 cấu hình trong toolchain. Lượt guest đầy đủ giữ hai cổng WAN/LAN, IPC và Modbus FC04 smoke. Master TAP kiểm STARTDT/STOPDT, GI, periodic, stale, reconnect và cửa sổ truyền của một phiên không ACK. Kết quả master nằm trong mục `iec104` ở `evn-lan-master.json`.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03-iec104 "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
ctest --test-dir "$ARM_BUILD" -R EvnIec104 --output-on-failure --no-tests=error
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-iec104 "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-nb03-iec104-lan-recheck
```

[Mapping IEC104](../../docs/architecture/iec104-northbound.md).

### Điều khiển IEC104 trên LAN

`--nb03-iec104-control` giữ bài telemetry và chạy thêm master IEC104 có quyền ghi trên TAP LAN. Master kiểm select/execute, ACT_CON/ACT_TERM, từ chối peer chỉ đọc, đọc lại giá trị đã commit qua Modbus và thu hồi lệnh khi STOPDT. Policy trong RAM dùng cùng Runtime owner ở hai giao thức.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03-iec104-control "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-iec104-control "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-nb03-iec104-control-recheck
```

[Contract và giới hạn fixture](../../docs/architecture/iec104-northbound.md#codec-điều-khiển-iec1043).

### Lịch sử IEC104 và reboot trên ARM64

`--nb03-iec104-archive` build listener, fixture WAN/LAN và các bài kiểm kho. Có thể chạy hai executable kiểm component bằng QEMU user-mode rồi chạy checkpoint hai boot trên guest ARM64 256 MiB.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03-iec104-archive "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
ARM_SYSROOT="$ARM_BUILD/toolchain"
export LD_LIBRARY_PATH="$ARM_SYSROOT/usr/lib/x86_64-linux-gnu"
"$ARM_SYSROOT/usr/bin/qemu-aarch64" -L "$ARM_SYSROOT" "$ARM_BUILD/tests/sbk-edge-iec104-monitoring-tests"
"$ARM_SYSROOT/usr/bin/qemu-aarch64" -L "$ARM_SYSROOT" "$ARM_BUILD/tests/sbk-edge-iec104-archive-tests"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-iec104-archive "$ARM_BUILD" "$ARM_KERNEL_RELEASE" \
  build/evidence/qemu-arm64-iec104-archive-recheck
```

[Build và hành vi kho IEC104](../../docs/architecture/iec104-northbound.md#sqlite-cho-kho-lịch-sử-iec1044b).

Boot đầu kiểm quota, expiry, ngắt TCP khi một mẫu chưa ACK, gửi lại mẫu đó sau reconnect rồi commit cursor. Boot thứ hai dùng lại đĩa archive ext4 16 MiB và kiểm tiếp tục sau cursor đã lưu. Thư mục `reboot/` giữ serial, kết quả guest và kết quả master của boot sau.

Thêm `--archive-crash` để kết thúc tiến trình `ct01-site-power-lab` bằng `SIGKILL` ở cuối boot đầu. Guest đọc cursor từ bản sao chỉ gồm file DB chính và kiểm cursor đã commit vẫn còn trong WAL. Boot sau mở cùng đĩa và phải đọc lại cursor đã commit trước khi replay. Cờ áp dụng riêng cho runner QEMU và có thể dùng lại binary ARM64 đã build.

```sh
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-iec104-archive --archive-crash \
  "$ARM_BUILD" "$ARM_KERNEL_RELEASE" build/evidence/qemu-arm64-iec104-archive-crash
```

Các trường `open_device_write_bytes`, `replay_device_write_bytes` và `exit_device_write_bytes` là chênh lệch số byte ghi lên đĩa ảo archive trong từng giai đoạn. Số đo gộp dữ liệu và metadata ext4 của đĩa này. [Thống kê block device của Linux](https://docs.kernel.org/block/stat.html).

### Connector IEC104 trên QEMU ARM64

Checkpoint `--nb03-runtime-polling` dùng simulator chỉ phục vụ register và Runtime sở hữu polling client. Master qua TAP LAN kiểm live, lỗi PCC, WAN loss/recovery, RTU timeout và Runtime restart. Dùng cùng flag khi build và run. [Lệnh và contract polling](../../docs/development/runtime-device-polling.md#build-và-kiểm-thử).

Chế độ này cài `sbk-edge-connector` vào guest development từ CMake component `Connector`. Runner xuất `connector-arm64.tar.gz`, checksum và cấu hình mẫu. Binary trong gói trùng byte với binary trong guest. Runtime nhận projection từ fixture thiết bị và xuất qua ZeroMQ CURVE, còn Connector nhận bằng principal riêng. Guest kiểm từ chối snapshot trùng và đường publish trực tiếp, cùng PSS của Connector và site-power. Dùng chung đĩa archive qua hai boot. Với `--archive-crash`, bài kiểm dừng chính Connector sau commit cursor.

```sh
bash tools/qemu/build-arm64-wan-lan.sh --nb03-iec104-connector "$ARM_BUILD" "$HOST_PROTOC" "$HOST_PROTOC_SHA256"
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --nb03-iec104-connector --archive-crash \
  "$ARM_BUILD" "$ARM_KERNEL_RELEASE" build/evidence/qemu-arm64-iec104-connector-recheck
```

Provisioning dữ liệu mẫu chỉ diễn ra ở boot đầu trong tiến trình fixture ngắn hạn. Boot sau để Connector mở DB trước để kiểm phục hồi WAL. Native CTest `iec104-connector-process` kiểm riêng việc nhận projection mới và ghi mẫu vào SQLite qua entry point đã build.

Sau bài tải IPC, chế độ Connector còn SIGKILL riêng Runtime trong mỗi boot, kiểm listener giữ hoạt động và chuyển INVALID theo deadline cũ. Runtime mới dùng lại endpoint/key, xuất epoch mới với sequence 1. Connector nhận lại telemetry và giữ cursor archive. GI phục hồi được đọc trong guest bằng protocol helper IEC104 dùng chung. `runtime_recovery` trong kết quả lưu PID hai Runtime, PID Connector, epoch counter và cursor. Native `iec104-connector-ipc-process` kiểm cùng đường reconnect qua ZeroMQ. [Phạm vi và evidence](../../docs/development/nb03-connector-runtime-recovery-plan.md).

## OTA U-Boot và Linux NOR lab

Bootloader LAB riêng tại `run-ota-uboot-lab.py` đã kiểm real U-Boot/Linux B→A→A,
CRC/counters và sector tail qua QEMU process restart,256MiB/hai NIC. Không dùng
direct-kernel/file model để nhận boot A/B; [recipe và giới hạn](../../docs/development/ota-qemu-uboot.md),
[checkpoint](../../docs/development/ota-qemu-uboot-checkpoint.md). Chưa signed
RAUC install/health grant/full applications, không dùng image này cho board thật.

Thêm `--mtd-modules-extra FILE --boot-source-probe ARM_ELF --probe-sysroot ROOT`
để kiểm native Linux NOR reader cùng dependency closure đúng ABI; dùng đúng kernel
package đã pin. [Contract/lệnh](../../docs/development/ota-linux-boot-source.md) và
[checkpoint](../../docs/development/ota-linux-boot-source-checkpoint.md) giữ rõ
read-only source với install grant/production còn thiếu. RAM256MiB/hai NIC.

`--rauc-target-json FILE --boot-handler ARM_ELF --rauc-launcher ARM_ELF
--rauc-keyring PUBLIC_PEM` thêm RAUC target/private D-Bus thật trong guest. Cần
đủ flags cùng native probe và new runtime sysroot đúng metadata. Cả ba boot kiểm
RPC status/denied Mark, slot mapping, cap0/NNP, socket ACL và unchanged NOR;
root images readonly, không grant/install. [Contract/build/checkpoint U3D3](../../docs/development/ota-rauc-target.md).

`--guarded-env-json FILE --boot-effect-lab ARM_ELF` cần native probe/envtools và
thêm journal ext4 file16MiB riêng. Chỉ guest mount/write journal/NOR, giữ boot/root
readonly/RAM256MiB/hai NIC. U3D4A đã kiểm actual full-sector denial/readback và
controlled order B A→A B qua cold restart; không nhận thành signed install hoặc
natural tries-exhaustion proof. [Contract và evidence](../../docs/development/ota-boot-effect-gate.md).

C3A yêu cầu guarded-tool metadata2, pin thêm commit-barrier ABI1. Coordinator
thêm sáu ca before/after logical commit × deadline/requester/owner death trên B;
đường thường không truyền optional FD7. Reboot/cold A kiểm các marker vẫn còn.
Đây là primitive5s, không Main health admission hoặc powercut/redundant NOR.
[Contract/checkpoint C3A](../../docs/development/ota-writer-commit.md).

C3B2 `--health-no-effect` chỉ cùng native `--health-owner` và `--trial fallback`:
valid Main500ms grant trên B bị giữ trước commit đến expiry, actual Root/Main
recovery hai lần không regrant, partial staging và hai bad metadata probes, rồi
natural fallbackA/coldA và GC2. Runtime trên B không bị SIGSTOP trong mode này.
Archive budget1024 riêng extended fixture, page/cache/default512 giữ nguyên.
Runner giữ no-effect-events.json để kiểm verifier offline; raw audit chỉ sau VM
terminal. [Contract/evidence C3B2](../../docs/development/ota-no-effect-native-checkpoint.md).

## OTA confirmation bằng file model

Native health-owner signed-install runner hiện yêu cầu thêm
`--limited-reader ARM_LIMITED_ELF --legacy-reader ARM_HISTORICAL_ELF` cùng
`--health-owner ARM_OWNER_ELF`. Limited helper build từ target
`sbk-edge-rauc-limited-reader-lab`, chỉ khác actual reader GC1 ceiling. Historical
helper là artifact LAB đã pin SHA
`1022599a5addc57fe9ec78510c98eb41015bb283ec45589fadd6fd4e4ab86d88`, không là
helper mới đổi tên; phải cung cấp artifact đó khi chạy extended fixture, không
nằm trong source checkout. Native CI không execute/mount binary candidate.
Policy LAB3 bind bảy full bundle hashes; payload fixture volume≤512MiB, slot và
RAM vẫn256MiB/hai NIC WAN/LAN. [Candidate reader technical](../../docs/development/ota-root-candidate-readers.md)
ghi contract và trạng thái kiểm thử; chưa công bố repeated OTA/production support.

`--direct-virtio --ota-confirmation` bao gồm time/health/provisioning/startup-reset và updater từ component UpdateDevelopment, RAM256MiB/hai Ethernet WAN/LAN. First boot cấp admission từ owner metadata thật, SIGSTOP Manager/invalid time chặn confirm, phục hồi probation, exit86 sau durable marker và restart kiểm receipt không lặp effect. Boot sau cùng store giữ admission/operation/revision và đối chiếu boot ID khác; không tự cấp trial mới. `manager_polling.ota_confirmation` lưu model flag/receipt/PSS/MemAvailable trong WAN_LAN_RESULT. [Build/CLI/checkpoint](../../docs/development/ota-file-backend.md). File receipt qua reboot không là boot A/B hoặc mark-good thật; chưa có RAUC/bootloader trong mode này.

C2C2C mở rộng cùng mode để đọc config catalog qua Manager IPC bằng updater UID21005/private role64. Bài thử kiểm primary/polling metadata thật, không trả cached success khi Manager SIGSTOP, phục hồi sequence và giữ ConfigVersion/hardware/content/schema pair qua hai boot với producer mới. `ota_confirmation.manager_catalog` ghi ba permission denial/PSS/provenance/pair; report vẫn config_owners_only/install_authority false. Cần package/runner mới đồng bộ; kết quả U2 cũ không là evidence catalog. [Contract/checkpoint catalog](../../docs/development/ota-config-catalog-ipc.md).

C2C3A bổ sung `manager_polling.archive_lineage`: diagnostic reference đối chiếu branch qua Connector restart, network gate, factory reset config và hai boot. DB mới có metadata; config reset hiện giữ archive. Updater chưa đọc archive qua IPC, reference chỉ phục vụ test và không là authority. [Format và kết quả checkpoint](../../docs/development/ota-archive-lineage.md).

C3B3 nối archive publisher vào cùng mode `--ota-confirmation`: Connector dùng private principal time-reader|archive-publisher, Manager bind hardware/station/CA từ cùng file config, updater required-archive đọc hai config owner và archive trong một deadline≤500ms. Bài thử thêm Connector SIGSTOP vượt source expiry, recovery sequence và branch/producer đối chiếu qua reboot; năm catalog permission denials mỗi boot. Không nhận diagnostic reference hoặc file-model admission là archive authority. Native reader/process/gateway đã đạt, sanitizer/ARM-user đạt riêng; guest C3B3 đang chạy, chưa nghiệm thu. [Executable contract và trạng thái evidence](../../docs/development/ota-archive-catalog-ipc.md#c3b3-executable-và-typed-reader).

Outer host watchdog của riêng `--ota-confirmation` là540s cho các pha bổ sung sau time-service; time-only giữ360s. Giữ dưới peer DHCP lease600s, không nới guest deadlines/source TTL/health gate hoặc đổi icount. R1 C3B3 chạm watchdog cũ trước final report, không được tính là pass; r2 dùng cùng binaries và có runner-only hash audit. Full Debug native1175 đạt/1 optional VPN skip đã thu kết quả riêng, không thay bằng guest pass.

Guest C3B3 r2 đã đạt hai boot/19 pha, archive branch giữ nguyên/producer đổi qua reboot và năm catalog permission denials mỗi boot. Min sampled MemAvailable98588KiB, max Connector PSS8098/catalog4832KiB; số đo không là RAM reservation hoặc board guarantee. [Evidence và giới hạn](../../docs/development/ota-archive-catalog-ipc.md#c3b3-executable-và-typed-reader) phân biệt r1 timeout/r2 pass, native/sanitizer/user-mode/full-system và file model/real A/B.

T3D time-policy mở rộng cùng mode OTA managed: updater required-time cùng primary/polling/archive trong một deadline500ms; harness kiểm applied version/producer và actual persisted metadata, thêm updater time-store read/write denials (tổng catalog bảy/boot). Report giữ config owners2, thêm time_policy/time_policy_verified/requires_time_policy và qua boot kiểm persisted tuple giữ/producer đổi. Không mở quyền file cho updater, tăng RAM hoặc TTL. T3C component/process đã đạt; T3D full native/guest đang kiểm, chưa lấy C3B3 guest làm evidence mới. [Contract và trạng thái T3D](../../docs/development/ota-time-policy-catalog-ipc.md#t3d-composition-native-và-guest).

T3D current source548/CDBD đã đạt full Debug1278pass/1 optional skip và QEMU r4 hai boot/19pha sau sửa worker pending-capture backpressure. R1 thiếu gateway_ota_health trong package đã sửa bằng install/import smoke/checksum; R2 archive health fail chưa đủ counter quy chắc nguyên nhân, R3 logging-only pass giữ riêng. Worker overwrite có deterministic red/durable-first-sample proof; r4 dùng artifacts rebuild, fault0/quota=false, memory tối thiểu khả dụng đo được96284KiB (~94MiB), không là reservation/board guarantee. [Final evidence/limits](../../docs/development/ota-time-policy-catalog-ipc.md#chốt-composition-t3d-sau-backpressure-fix) giữ root source/profile/package hashes, permission probes và phân biệt file-model receipt với real A/B; không HIL/tunnel hoặc CI mới.
