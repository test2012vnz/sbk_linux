# Session phát triển sbk-edge-linux

Ngày cập nhật 04/12/2026. Đọc file bàn giao cùng [AGENTS.md](AGENTS.md), [kế hoạch tổng](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) và tài liệu kỹ thuật của component.

## Horus · Sửa UUID rootfs bị ghi đè từ resource FIT (11/12/2026)

Người dùng duyệt bỏ `root=` khỏi DTB vendor trong resource của hai
FIT. COM9 cho thấy A và `/data` chạy được sau khi sửa GPT/env, nhưng
kernel nhận tiền tố UUID dùng chung của A/B. Đã tìm đúng token này
trong `rk-kernel.dtb` ở resource và sửa riêng khâu đóng gói DTS.

CP1/CP2 Ubuntu VMware đạt 60/60 native và readback hai FIT. Giữ bảng
mục và offset, cập nhật checksum SHA-1 của DTB vendor và SHA-256 của
FIT. So byte với `compact-ab-dts-01` cho thấy chỉ hai FIT đổi. Repack
kiểm GPT/filesystem và smoke ARM64 user-mode. Nguồn dùng working tree
trên base `3a1c988`, có SHA source snapshot trong evidence. Lượt thử
đầu phát hiện manifest cha cũ thiếu trường hash resource riêng. Recipe
dùng checksum toàn FIT cha đã pin và kiểm checksum từng mục khi đọc.
Lượt build sau đã qua.

Gói handoff có hai file nạp riêng và bằng chứng, `boot.img` tại
`0x0000A000`, `boot_b.img` tại `0x00026000`, mỗi file đọc lại
`0x0000A874` sector. Chờ người dùng ghi bằng RKDevTool Windows.
Gate board cần COM9 chứng minh A mount p5, B boot thử trong RAM mount
p7 và `/data` từ userdata trên cả hai lượt. Rollback chạy sau gate
này. [Hướng dẫn bench](docs/boards/sbk-edge-horus/compact-ab.md#horus-r1--uuid-rootfs-trong-resource-fit) ·
[Manifest](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/handoff.json).

### Gói RKFW đầy đủ cho bản sửa resource FIT (11/12/2026)

Theo yêu cầu người dùng, xuất `horus-r1-boot-resource-root-fix-full-r1/update.img`
bằng hai FIT đã nghiệm thu và các payload còn lại từ ảnh
`compact-ab-dts-01` đã pin. Mở lại RKFW kiểm SHA từng thành phần,
đối chiếu đúng hai FIT bàn giao, kiểm mô hình GPT và payload trên đĩa
file. Container đóng gói lại có SHA riêng. File dài 201.914.954 byte,
SHA-256 `30fb543649c1ef4cb0d856ac2ede15a30c1b556d6fd4535ab52acb9e82bca6c3`.
Đã dọn scratch VMware. Kết quả nạp full và rollback trên Horus chờ
bench. [Manifest full](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-r1/build-manifest.json) ·
[Bằng chứng đóng gói](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-r1/evidence/package.log).

### Horus · Gói RKFW đầy đủ chọn đúng nhánh GPT (11/12/2026)

Lượt Upgrade của gói full trước ghi `Gpt=0`. COM9 boot qua FIT A
với PARTUUID đầy đủ nhưng Linux chờ root. Readback khớp GPT chuẩn
từng byte ngoài LBA 0 bị xóa trắng. Thử trên file với công cụ BSP
tái hiện nhánh đặc biệt khi tên mục package-file là `env`.
Đóng bản `full-gpt-r2` với tên mục `ENV`; afptool ghi địa chỉ
`0x6000` và parameter tiếp tục khai báo nhãn GPT `env`.

Đã mở lại RKFW, đối chiếu byte cả loader và mọi payload. Công cụ
programmer báo `gpt=1` và xuất PMBR hợp lệ, CRC GPT chính đạt,
UUID rootfs A/B và layout khớp; đọc lại 9 payload ở đúng LBA đã qua.
SHA-256 trên Windows
`1a436afb92abc2d09e58fc29aba3e85f26151ee319dafd75a8e607573a74f3e5`.
Đã dọn tệp thử và ảnh trung gian. Chờ nạp trên RKDevTool Windows,
đọc lại GPT trên eMMC rồi kiểm COM9. [Manifest](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/build-manifest.json) ·
[Bằng chứng](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/package-and-programmer.log).

Lượt bench lúc 14:56 ngày 11/12/2026 đã nạp `full-gpt-r2` bằng
RKDevTool Windows, log có `Gpt=1` và `Download Firmware Success`.
COM9 xác nhận Linux thấy p1–p9 trên eMMC, boot qua `SBK_STABLE slot=A`
với PARTUUID A đầy đủ, rootfs SquashFS chỉ đọc trên p5 và userdata
ext4 trên p8. Console lên tới shell. Đã xác nhận `/data` mount ext4
`rw` từ đúng `userdata` trên p8. Bước kế tiếp là kiểm B một lượt
từ U-Boot, xác minh root p7 và `/data` trước lượt rollback. [COM9 slot A](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-full-gpt-r2-slot-a.log) ·
[Readback mount slot A](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-slot-a-data-mount.txt) ·
[Log RKDevTool](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/rkdevtool-full-gpt-r2-upgrade.log).

Đã kiểm B bằng một lượt boot FIT trực tiếp từ U-Boot. Cmdline có
`sbk.slot=B` và PARTUUID đầy đủ kết thúc `54aa`. Root thực là p7 và
`/data` vẫn ext4 `rw` trên p8. Lượt kiểm tay có `sbk.trial=` rỗng,
khác lượt thử bằng ticket. A và B đều đạt kiểm rootfs và mount;
bước tiếp theo là boot lại A ổn định, arm B với marker từ chối LAB
và ghi COM9 cho hai lượt B tự reboot rồi fallback A. [Readback slot B](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-slot-b-direct-boot.txt).

Rollback thử trên Horus với `full-gpt-r2` đã đạt trong log COM9 lúc
15:38 ngày 11/12/2026. Hai ticket B đều boot FIT B, dùng PARTUUID
đầy đủ và mount rootfs p7. Health check từ chối xác nhận trong ca có
marker LAB và board tự reboot sau mỗi lượt. Lượt kế tiếp chọn A,
mount rootfs trên eMMC, với `running=A trial=0 stable=A generation=1
attempts_left=0` và `/data` ext4 `rw` trên p8. Đã lưu log đủ chuỗi.
Người dùng xác nhận đã dọn marker LAB. PL02 và PL10 chờ log I/O thật,
watchdog và Web trên Horus. Ca B khỏe tự xác nhận và boot ổn định B
chờ log riêng. [COM9 B → B → A](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-rollback-b-b-a.log) ·
[Các bước kiểm PL02 và PL10](docs/boards/sbk-edge-horus/compact-ab.md#bàn-giao-một-lượt-kiểm-horus).

COM9 sau dọn marker xác nhận A ổn định và `/data` p8. Mốc PL02 ghi
`eth1` có link, DHCP và route mặc định, cùng node hai UART, RTC và
watchdog. Ở lượt sau, `eth0` lên `1Gbps/Full`. Ping `192.168.3.1` trên
từng interface đều đạt 3/3. Đồng thời hai interface có DHCP và default
route qua cùng gateway. Metric 100 ưu tiên `eth0` so với metric 200 của
`eth1`. Khi rút dây, `eth0` mất carrier và `eth1` giữ link. Cắm lại,
`eth0` lên link và ping gateway đạt 3/3. Còn ghi nhãn jack và log rút/cắm
`eth1`. Có thể chuyển sang kiểm RS485 từ UART2, RTC, PL10 và watchdog
cuối lượt.
[Mốc COM9 PL02](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-inventory-after-marker-cleanup.txt) ·
[Truyền nhận Ethernet](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-ethernet-gateway.txt).

Chuẩn bị RS485: đã build `mbpoll` v1.5.4 và `libmodbus` 3.1.10 bằng SDK
R1 GCC 12.4.0. Native và gói ARM64 qua QEMU user-mode với rootfs Horus
đạt 3/3 ca đọc, timeout 0,5 giây và đọc lại. Đã kiểm SHA-256 gói,
nguồn và bằng chứng trên Windows, rồi dọn thư mục build tạm trên VM.
Ca UART2 trên board chờ peer RTU và log COM9.
[Gói và hướng dẫn kiểm UART2](docs/boards/sbk-edge-horus/pl02-uart2-bench.md) ·
[Biên nhận dọn tạm](build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/cleanup.txt).

RTC trên Horus đọc được từ RX8010 qua `rtc0`. Đã lưu đầu ra COM9 ban
đầu và sau lượt bật lại. Người chạy xác nhận đọc RTC ngay khi đăng nhập
sau khi cấp nguồn. RTC tăng 15 phút 21 giây giữa hai mốc. Slot A ổn định
và `/data` mount ext4 `rw` từ p8. Kernel lấy giờ `09:33:52 UTC` từ RX8010
ở giây thứ 5,5. Ca giữ giờ qua mất nguồn đạt, chưa đo độ lệch UTC tuyệt
đối. PL02 còn RS485, hồ sơ jack Ethernet và watchdog. [Mốc RTC đầu](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rtc-initial.txt) ·
[Mốc RTC sau bật lại](build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rtc-after-power-cycle.txt).

## Trạng thái hiện tại

**Bàn giao máy mới — 04/12/2026, source đã commit/push:**
Người dùng cho đưa cả thiết kế Web (`web_ui/gateway-design`, `web_ui/web.html`)
và tài liệu sử dụng/reference vào Git cùng phần OTA/Manager/IPC đã triển khai.
Rà candidate files không có file>50MiB hoặc token/private-key pattern được
kiểm; build/cache/image/evidence local vẫn theo `.gitignore`, không tự đẩy lên.
Source commit **8660759e885b01fae10d0e746addcd9787d42904** đã push origin/main,
gồm261files thay đổi và nhóm Web/manual được yêu cầu. Đã tạo sau source push:
[KE_HOACH_BAN_GIAO_UBUNTU_VM.md](KE_HOACH_BAN_GIAO_UBUNTU_VM.md), có inventory
artifact không nằm trên Git, bootstrap Ubuntu VM và M0–M6/checkpoint/prompt
tiếp quản. Source CI [run47342786311](https://github.com/test2012vnz/sbk_linux/actions/runs/47342786311)
đang build khi ghi mục này, chưa nhận là pass. Tài liệu/SESSION được commit
riêng với skip-ci vì chỉ Markdown; không nhận docs head là một source CI run mới.
Goal phát triển tính năng vẫn tạm dừng, không tự triển khai global owner/COW
hoặc tunnel. Không di chuyển/xóa evidence hoặc cache máy cũ ở lượt bàn giao.
Người dùng chốt **project/Git chính nằm trên Windows**, Ubuntu VMware giữ
source mirror trên ext4 để build/test/cross-build/QEMU. File bàn giao đã sửa
chỉ dẫn clone về Windows, shared folder read-only, sync một chiều có kiểm
path/dry-run/deletion/provenance; không sửa/commit độc lập ở mirror. Cách setup
sync là kế hoạch chưa chạy trên máy mới, không nhận đã có tool tự động. Đây
chỉ là cập nhật Markdown, không cài SSH/đổi mạng/đồng bộ hoặc build ở lượt này.

**ĐÃ TẠM DỪNG theo yêu cầu người dùng, sau checkpoint dispatch2 — 04/12/2026.**
Không có build/test/VM đang chạy cần resume. Không tự bắt đầu scope tiếp theo
hoặc commit/push. Goal P0/RL09 giữ nguyên phạm vi, chưa hoàn thành; chờ lệnh
tiếp tục. Đầu việc khi resume là global Root owner/source/reset/readers/
metadata + Manager broker, sau đó reader-first/mapped foreground và QEMU256MiB,
tối đa hai Ethernet WAN/LAN; tunnel và board thật vẫn để sau.

**RL09 fixed-slot dispatch2 — 04/12/2026, CP1 host đạt:**
[Plan](docs/development/ota-fixed-slot-dispatch-plan.md),
[technical](docs/development/native-fixed-slot-dispatch.md). Đã viết explicit
profile2/dedicated marker+receipt, actual concrete private resource/owner anchor,
native Journal mapped path và borrowed per-call deadline/stop/admission.
Native1 compile failure common-header layering giữ evidence; đã sửa đúng tầng.
Native2 đạt371Journal/37mapped UID-GID65534/groups rỗng/no skip,9steps139,289s,
XML62,566/UID20,779s; ba default legacy LAB actors build đạt, không host MTD I/O.
831observed sources unchanged, baseline4ELFs D giữ. ASan1 terminal exit0:
278cases/no skip/no diagnostic,3steps121,161s/XML153,143s,3actual TUs
instrumented,831observed inputs unchanged; leak detection/halt-on-error bật.
Store34/ELFs giữ hash, không rerun phần không đổi; audit trong evidence.
ASan C cuối8.841.154.560B, floor6GiB/growth1GiB không kích hoạt. Không còn live
build/test handle. Chưa ARM/QEMU/CI/Git/live Parent/production cho profile mới.
Người dùng yêu cầu xong mục này tạm dừng: không bắt đầu global owner/Manager
broker, không QEMU/board/CI/Git hoặc bước tiếp theo sau checkpoint này.

**RL09 native fixed-slot journal adapter — 04/12/2026, CP1 host đạt:**
[Plan](docs/development/ota-root-journal-slot-adapter-plan.md),
[technical](docs/development/native-journal-fixed-slots.md). Đã nối logical
view/publisher vào install/health/last-good/fallback journals và readonly
inventory, thêm bounded readonly capture vào store. Profile có actual
journal root/lease binding, scoped native codecs, duplicate/unknown deny;
protocol2/raw witness paths chặn trước ghi, không fake Parent proof.
Native1 giữ compile-failure; native2 đạt346+34, UID12+34. Native3 đạt352+34,
UID18mapped+34store/no skip; sáu retry sync-failure regressions đã xanh,
831observed sources unchanged. Native4 đã đạt354journal+34store, UID20mapped+
34store/no skip,3steps68,591s; XML38,070/1,111s, UID10,893/1,114s. Tối ưu một
logical capture mỗi history snapshot và duplicate-inner/legacy regression xanh.
ASan1 terminal exit0:261journal (20mapped)+34store/no skip/no diagnostic,
25steps229,246s, XML105,496/1,794s;4actual TUs instrumented,831observed sources
unchanged, leak detection/halt-on-error bật. C cuối8.911.921.152B, floor6GiB/
growth1GiB không bị kích hoạt. Không còn live build/test handle cần poll. Evidence
`build/evidence/root-journal-slots/`, native runner cũ đã lưu exact SHA trước
filter sanitizer. [Dispatch plan](docs/development/ota-fixed-slot-dispatch-plan.md)
đã triển khai native component theo mục trên; foreground/Parent/COW còn lại.
Dùng chung
fixtures native hiện có, không full matrix/ARM/guest/CI. Scope tiếp tục tự động
theo ủy quyền; chưa CLI/capability/global owner/COW, RL09 vẫn mở, không Git.
Manual WSL compact trước đó đã complete trong status JSON, không còn yêu cầu
người dùng thực hiện; artifacts/evidence giữ trên D, build có disk guard.

**RL09 fixed-slot Root record store — 04/12/2026, CP1 host đạt:**
[Plan](docs/development/ota-root-record-store-plan.md),
[technical](docs/development/root-job-record-store.md). Đã triển khai application
API/library, immutable manifest/scope/actual inventories,80byte envelope,
127data slots+manifest, streaming reopen, quota/partial ownership/stop và exact
retry same inode. Read không sync/allocate; check strict FIEMAP không sửa extent
bị mất, kể cả hole bị che bằng extra allocation ngoài EOF. Slot IDs khớp
install-context (giữ uppercase/digit), resource DTO không thành grant.

`build/evidence/root-job-records/native3/`:31store+54platform đạt, cùng85case
UID/GID65534/groups rỗng đạt/no skip. Incremental16steps70,821s, XML0,889/0,284s;
UID0,909/0,299s. `asan2/`31+54/no skip/no diagnostic,16steps109,224s,
1,254/0,379s;4actual TUs instrumented.830observed sources giữ SHA, baselineELFs
lưu D trước overwrite; cache/ELF/runner hashes trong technical/checkpoints.
Native1/ASan1 source28 giữ; native2 29/30 đỏ do old resume silently restore
allocation. Strict API mới làm regression xanh; old resume behavior giữ riêng.

Đã cập nhật technical platform/store cùng source. Chưa ARM/QEMU/newCI/Git cho
component này; R2 là frozen source trước đó. Tiếp theo nối fixed-slot journal
adapter/native readers+producers, actual global owner/source/reset/readers/
Root broker và COW foreground/rollout/fault matrix. Không fake lease hoặc
advertise capability từ library/host tests. C cuốiASan8.938.045.440B;
floor6GiB/growth1GiB giữ guard. Goal P0 tiếp tục, RL09 chưa gạch.

**RL09 QEMU health capacity/time recovery — 04/12/2026, CP2 component đã đạt:**
[Plan](docs/development/ota-health-capacity-qemu-plan.md),
[technical](docs/development/health-capacity-qemu-integration.md). Đã thêm opt-in
generation-health-capacity, signed marker bind actual staged Owner, mode5
selection fail closed, preallocation-ready/native-source digest diagnostics,
actual original-inode guest audit và host cross-boot/order checks. New isolated
prepared runner dùng frozen source và private regular-image validation đã có;
R1 thất bại, R2 đã đạt5boot/bốn native confirmations và audit original inodes.
Các native/ARM/R1 provenance bên dưới là lịch sử riêng; current R2 ở cuối mục.
RL09/P0 vẫn mở, chưa COW/fault/fallback hoặc global job authority.

`build/evidence/qemu-health-capacity/native1/`:334native+5contracts+45Python,
81inputs unchanged; `uid1/`256UID(no skip/subset), same ELF. Sau isolated
launcher/2Python regressions, `observer1/`47pass/84inputs unchanged,75native
dependency hashes/4ELF/cache giữ nguyên nên reuse C++/UID. `asan1/`241/241
journal/dispatch/health/preinstall ASan+UBSan/no skip/diagnostic, build294,000s,
test64,165s;84checked inputs unchanged/actual sanitizer flags, technical lưu
artifact/cache/disk/runner hashes. C cuối13.099.446.272B, floor/growth giữ guard.
Environment2 xác nhận cache/tool/package paths đủ; report1 có clock-selector
misclassification được giữ, không là missing dependency thật.

**ARM/prepare đã terminal đạt:** arm1/484,760s,9/9AArch64 ELF,754source SHA
unchanged; previous9ELFs copy/verify trên D trước overwrite cache. Cache Release/
development thực tế, actual flags/hashes trong technical/evidence; C cuối
13.072.261.120B. Prepare1/53,858s signed images +754frozen sources đạt, package/
ARM artifacts/source giữ nguyên; Source ZIP/manifest/inputs/build-context copy
về D, C cuối10.680.299.520B. Output `/var/tmp/sbk-edge-health-capacity-r1`,
không sửa R9. Seal manifest2ee858a8…/ZIP928a9ad0…/inputs482c10af… đầy đủ trong
technical và prepare1/checkpoint.json.

**QEMU R1 đã terminal thất bại:** handle95840 exit1 sau753,528s, không
timeout/disk guard/forced cleanup/orphan; source seal giữ nguyên. Step0/A và
step1/B verified; cold step2/B cũng có actual native mode5 confirmation, sau
đó Connector mất `time_ready` quá6000ms trong khi Manager/Runtime healthy.
Không có đủ5boot/report pass. `qemu1/checkpoint.json` và private cold-2 serial
giữ nguyên; kiểm /proc sau terminal không còn qemu-system. Không resume/relabel
R1. Các PID/handle phía trên trong lịch sử chỉ là quan sát lúc đó.

[Kế hoạch time IPC](docs/development/ota-time-client-recovery-plan.md) đang
triển khai theo ủy quyền tự động: readonly clock diagnostics, bounded session
recovery chỉ sampling lỗi tạm thời, giữ anti-replay và continuity qua restart;
bounded LAB failure probes. Chưa xác định chắc root cause R1 vì log cũ thiếu
clock cause. Native4 checkpoint terminal đạt:9consumer+16IPC+49Python+2process,
source inputs giữ nguyên; attempts1–3 lỗi test fixture được giữ. [Technical](docs/development/connector-time-session-recovery.md).
ASan/UBSan9/9 đạt,12Ninja steps89,122s/test6,244s, instrumented flags và
source inputs giữ nguyên. `time-client-recovery/asan1/checkpoint.json`.
Đã archive/verify2.270.391.592byte idle old ASan test executables trên D,
`build/archives/asan-test-executables-2026-12-04/`; giữ .o/.a/actors và test
đang dùng. Ext4 space tái sử dụng, không tuyên bố Windows reclaim/compact.
ARM terminal đạt439,574s/61steps,16/16AArch64 ELF/source inputs giữ nguyên;
baseline16ELFs copy/verify sang D trước overwrite cache. Cache Release/
development4dbda332… . Package mới đạt3,293s, image prepare38,826s;
source/artifacts/R7 package giữ nguyên,16ARM baseline và source seal copy D.
Package86e0cc77…/manifest2ab2fb25…/ZIP5fa61378…/inputs498cbbec… đầy đủ trong
`time-client-recovery/prepare1/checkpoint.json`. C cuối9.651.818.496B.

**QEMU R2 terminal exit0/1097,199s**, wrapper `build/evidence/time-client-recovery/run_r2.py`,
private `/var/tmp/sbk-edge-health-capacity-r2`, frozen runner/source riêng,
RAM256MiB/twoWAN-LAN NIC/instruction clock, floor6GiB/growth2GiB/4800s.
Report5/5actual U-Boot boots/hai reciprocal signed installs/bốn native health
confirmations/hai cold, persistent pair giữ nguyên; source seal/R1 raw hashes
giữ nguyên, không timeout/disk guard/forced cleanup/orphan. Vượt cold B1/cài và
activate generation2. Không còn live handle70747 cần poll hoặc VM phải resume.
C9.341.063.168→9.336.238.080B trong wrapper. `time-client-recovery/r2-audit/`
đã audit13raw images nguyên hash, no writer/raw journal sạch không replay;
4sessions đúng original IDs/manifest scope/EOF0 allocated outcome, generation2
activation receipt đúng. Đây là normal sequence CP2, COW/fallback/retention/
power-cut/HIL/production vẫn false; không xác định chắc root cause R1 từ pass.

Đã đọc code và lập [global owner composition](docs/development/ota-global-root-owner-composition-plan.md):
physical namespace/resource hold, actual source/reset/readers/install lease,
Manager native startup/Root broker, reader-first R→W và COW/fault matrix. Chưa
triển khai source của scope mới; không thêm fake grant để bật COW. Bước tiếp
theo khép stable physical record/profile và native Root job owner, rồi nối
foreground đầy đủ. Goal P0 tiếp tục, không tự commit/push.
Audit quiescent tại `build/evidence/time-client-recovery/r1-audit/` đã xong:
13raw image hashes giữ nguyên, không writer; journal_only replay trên disposable
copy ở D vì raw needs_recovery. Hai original-inode sessions revision1/2 đúng;
generation2 receipt installed/target_attempts0, chưa activation2. Không nhận
replayed copy là clean raw/power-cut pass. Chưa
commit/push/newCI/board/tunnel; RL09/P0 vẫn mở.

**RL09 native health capacity — 04/12/2026, CP1 host đạt:**
[Plan](docs/development/ota-native-health-capacity-plan.md),
[technical](docs/development/native-health-capacity.md). Native health-owner
config5 bắt buộc existing-only preinstalled Bank version2 đúng actual install,
không recreate root/lock hoặc fallback legacy. NativeSource giữ bank/active
session, original-inode intent/plan/receipt/last-good/recovery; preserve policy
ngăn cleanup unlink reserved intent stage; check named parent/resources và
completion capacity sát actual grant. Legacy configs1–4 giữ flow cũ. Chưa
advertise native health/whole-job capability hoặc đổi image mặc định.

`build/evidence/native-health-capacity/attempt2/`: incremental65,203s,
**334/334 native**35,897s +**install1/1/health-owner4/4** host contracts.
`uid1/` **256/256 UID/GID65534**,37,400s/groups rỗng/no skip/same ELF, subset
của334.8regressions mới; attempt1 pass333 trước final pre-grant/session review.
75source hashes unchanged; actual8compile entries/4ELF/cache/runner SHAs trong
technical/evidence. C cuối13.357.518.848B, floor3,75GiB/growth512MiB không dừng.
Không full matrix/ASan/Release/TSan/ARM/QEMU/newCI/Git. Host không là actual
NativeSource grant/boot positive. Kế tiếp [QEMU health plan](docs/development/ota-health-capacity-qemu-plan.md):
opt-in signed marker/mode5, native events/original-inode audit, ARM build và
5boot/two installs/four confirmations QEMU256MiB/haiWAN-LAN. Sau đó tiếp tục
global job/source/reset/readers/namespace/floor/cancellation và full COW rollout;
RL09/P0 vẫn mở, tunnel/board sau, không tự commit/push.

**RL09 health preinstall — 04/12/2026, CP1 host đạt:**
[Plan](docs/development/ota-health-preinstall-plan.md),
[technical](docs/development/health-preinstall-capacity.md). Tiếp tục phạm vi
P0 tự triển khai đã duyệt, không tự commit/push. Cấp actual bank6inodes/session
+original manifest inode trước disarm/install; immutable preallocation ledger
bind request/before-disarm/journal/root/lock/IDs. Native generation installer
gọi sau candidate gate, recheck trước effects và seal sau actual installed
receipt, không allocate lại sau install. Version2 sealed manifest bind SHA
preallocation/original inode; version1 legacy vẫn đọc, không suy early capacity.
Chặn missing/foreign/consumed capacity, unexpected binding/parallel manifest
stage; lỗi giữ evidence, không fallback. Native health foreground chưa consume
bank, không whole-job/Parent authority hoặc capability advertisement mới.

`build/evidence/health-preinstall/attempt3/`: incremental36,404s,
**326/326 native**22,132s, **install1/1 +health-owner4/4** contracts;
`uid1/` **248/248 UID/GID65534**,19,632s/groups rỗng/no skip/same ELF, subset
của326.21case mới gồm10exception cuts/2actual process deaths; không power-cut.
75source hashes unchanged; actual8compile entries/4ELF/cache hashes trong
technical/evidence. Attempt1 pass323,2compile fail do EXPECT_THROW cùng dòng,
3fixed/pass; giữ lịch sử. C cuối13.379.817.472B, disk guard không dừng.
Không full matrix/ASan/Release/TSan/ARM/QEMU/newCI/Git. Tiếp theo compose actual
global owner/install+dispatch+Root metadata/resources/namespace/shared floor,
native health foreground/source/readers/reset/cancellation, rồi signed rollout
và QEMU256MiB/haiWAN-LAN. Tunnel/board sau; RL09/P0 vẫn mở.

**RL09 B2b.2 health capacity — 04/12/2026, CP1 host đạt:**
[Plan](docs/development/ota-health-capacity-plan.md), [technical](docs/development/health-capacity.md).
Native bank reserve6actual inodes/session trước activation may-grant, immutable
manifest bind actual installed records/root/lock/file IDs; max4sessions. Operation
sau boot bind bằng record đã reserve, rồi intent/plan/receipt/outcome/last-good
đi qua original inode publisher; check completion capacity trước fresh plan,
same-bytes foreign inode bị chặn cả ở idempotent branches. Backend không là
Parent authority, lỗi không fallback, partial/discard cần B2c giữ fail closed.
Đã viết inode/extent/full health/no-effect, factory/binding/plan/receipt/proof
cuts, actual fork death, foreign owner/alias/missing/quota/rebind regressions;
`health-capacity/attempt4/`: **305/305 native**20,690s sau incremental4default R
targets34,890s, **install1/1 +health-owner4/4** contracts0,272/0,524s. `uid1/`
**227/227 UID/GID65534**,17,953s/no skip/same ELF/groups rỗng;227 là subset,
không532ca.75source SHA unchanged; cache/4ELF hashes/actual8compile entries và
PT_NOTE trong technical/evidence. Fixture-only dispatch note, không native
health capability. C cuối13.445.361.664B, floor/growth guard không dừng.
Attempt1 warning Werror parse callback,2pass303,3invalid punch-hole injection
(blocks còn8),4grow/truncate cùng inode →blocks0/deny plan đạt; giữ evidence
cũ. Stage-name test dùng actual rename tái tạo middle-state, không power-cut.
Không full matrix/ASan/Release/TSan/ARM/QEMU/newCI/commit/push. Native whole-job issuer/foreground/
health capability chưa advertise, directory/shared-floor/reset/source/readers/
cancellation và QEMU code mới còn mở. Không dùng B2b.1 evidence cho source này.

**RL09 B2b.1 — 04/12/2026, CP1 host đạt:**
Goal đã được người dùng **active** trở lại. Compact report123612 complete,
VHDX giảm9.554.624.512B (~8,90GiB). Verify sau compact đạt: rootfs rw,
29protected hashes/sáu archive hashes và68source inputs nguyên vẹn; C còn
13.528.260.608B, đủ native/image gate. Helper đọc report PowerShell sửa riêng
UTF-8 BOM và ghi actual SHA trong post-compact-verification.json. Không có app
tests từ housekeeping. B2b.1 đã build incremental3targets; giữ native floor
3,75GiB, growth512MiB cho object/link tạm sau compact, không full matrix hoặc
đổi image6GiB gate. Trạng thái blocked/headroom trước đó là lịch sử đã hết.

Đã thêm read-only reopen actual private/witness/receipt inode theo committed
manifest; pending cần extent, full receipt consumed/capacity0. Complete staged
receipt dùng sync+rename, giữ raw bytes/mtime/boot/recovered lịch sử sau actual
readback cùng outcome; không rewrite hoặc gửi grant lại. Incomplete receipt
cần extent/readback; bỏ ftruncate khi write đã tăng EOF đúng size. Inspection
giữ options khi activate→observe, kiểm resource pair và actual helper capability.
ELF capability note riêng, unknown unsupported/duplicate deny, FileView pin/hash;
chỉ unit fixture advertise, native helper/required COW vẫn chưa admission.
Regressions boot/no-effect, fork/finish cuts, foreign/missing/alias/extent,
resource FD và capability/whole-helper/bounds. [Plan](docs/development/ota-dispatch-consumed-recovery-plan.md),
[technical](docs/development/dispatch-capacity.md). `dispatch-consumed-recovery/attempt2/`
build3targets129,510s, **271/271 native**17,382s và **install contract1/1**0,220s;
`uid1/` **193/193 UID/GID65534**,15,245s/no skip/sameELF/groups rỗng.193 là
subset của271, không464cases.68source inputs unchanged, cache/ELF/actual flags
SHA trong technical/evidence. ELF PT_NOTE đúng fixture cócapacity1, trial/install
không advertise; native admission chưa bật. Disk guard không dừng, C cuối
13.530.718.208B. Không dùng B2a252/163 hoặc B1 ASan để chứng minh source mới.

`dispatch-consumed-recovery/attempt1/preflight.json` là lịch sử C4.021.714.944B
<4.093.640.704B, runner exit1 trước compile/test, không có live build cần resume.
Giữ native floor3,75GiB/image6GiB gate, chưa commit/push/CI/ARM/QEMU. Sau compact
dùng growth512MiB như trên; ASan/Release/TSan gom CP2, không full matrix. Tiếp
theo đọc/nối reservation health records rồi compose actual global job/source/
readers/reset/install lease và native foreground/R→W rollout. RL09/P0 vẫn mở;
QEMU giữ256MiB/tối đa2WAN-LAN, tunnel/board sau.

**WSL archive và compact — hoàn tất:** sáu cohort cũ r1/r3/r5/r6/
r7/r8 có5694entries,11.344.322.560B allocation ext4,29protected files giữ nguyên;
xattrs không có/nlink1. Sáu sparse tar.gz trên D tổng4.125.893.260B đã verify
đủ5694members/payload SHA/metadata. Retire terminal exit0, ext4 free tăng đúng
11.344.322.560B;29protected hashes và sáu archive hashes khớp sau retire.
R9/readerR7/R4/caches/toolchain/source được giữ. [Plan/technical](docs/operations/wsl-cohort-archive-2026-12-04.md),
evidence `build/evidence/wsl-cohort-archive-2026-12-04/`. C lúc mới retire4.022.829.056B,
chưa Windows reclaim ở mốc đó. Trước compact không còn
compiler/QEMU/tar/gzip; hai helper AST pass,68source hashes giữ nguyên.
before-compact.json +verify_after_compact.py pin current inputs và đòi report
complete mới. Người dùng đã compact bằng token Admin: report123612/VHDX giảm
9.554.624.512B, verify sau compact đạt29protected/6archives/68source và rootfs rw,
C13.528.260.608B. Housekeeping không thay app tests. B2b.1 đã chạy riêng như
checkpoint trên; health/global owner và RL09/P0 vẫn mở.

**RL09 B2a dispatch capacity — 04/12/2026, CP1 host đạt:**
Actual durable intent2 +global lease reserve private same-filesystem inode4KiB,
immutable manifest bind intent/root/lock/file IDs, max4resources. Factory chuẩn
bị marker trước Gate, KEEP_SIZE reserve beyond EOF; pre-send không allocate/
truncate lại, move original inode thành receipt.next rồi sync destination/source.
Receipt overwrite đủ bytes rồi truncate cuối; required COW cần FD/lease pair và
giữ typed resource tới completion. Kiểm duplicate FD và named inode sát trước/
sau move/receipt rename, same-bytes foreign inode bị reject. Không đổi wire
intent2/receipt1, default-deny actual lease/provider và COW CLI giữ nguyên.
[Plan](docs/development/ota-dispatch-capacity-plan.md), [technical](docs/development/dispatch-capacity.md).

Evidence `build/evidence/dispatch-capacity/attempt3/`:68source SHA unchanged,
incremental3targets96,763s, **252/252 native**26,133s, **install contract1/1**
0,220s. `uid1/` **163/163 UID/GID65534**,22,935s, groups rỗng/no skip/same ELF;
không cộng subset thành415case. Regression factory/rename/fork cuts, actual
inode/extents, manifest/owner/alias/quota và source/receipt replacement sau sync.
Cache/ELF SHA trong technical/evidence; attempt1/2 historical249/250.

Disk guard native3,75GiB/growth64MiB không dừng job; C cuối4.067.323.904B,
chưa đủ floor+64MiB để build tiếp. ASan B2a gom CP2 khi đủ headroom, không lấy
B1 ASan làm proof. Chưa newCI/commit/push/ARM/QEMU/NOR/boot/power-cut/HIL/board;
image gate6GiB chưa đạt. QEMU giữ256MiB/haiWAN-LAN, tunnel sau. B2b còn consumed
resource/reboot, health/global owner/source/readers/reset/actual install binding
và foreground. RL09/P0 vẫn mở; không gạch ID từ component checkpoint.

[B2b.1 kế tiếp](docs/development/ota-dispatch-consumed-recovery-plan.md) đã có
plan read-only reopen consumed resource và finish canonical staged receipt mà
không rewrite/regrant; chưa source/test. Sau đó mới health/global job composition.
Cuối checkpoint kiểm5technical/plan Markdown,8local links và68source hashes
vẫn khớp; diff whitespace của tracked files đạt, không build lại vì chỉ docs.

**RL09 B1 Root metadata job — 04/12/2026, CP1 đạt:**
Publisher thêm3root mode, reserve_job attempt ID riêng và immutable ledger
format1/no-replace directory publish; tối đa4jobs,16KiB/context/selection inode.
Publish bắt buộc actual reservation, không fallback; sealed/renamed/context-only
recovery dùng đúng inode. Native read-only verifier kiểm root/lock/parent/file
IDs+payload, same bytes/inode khác không đạt. Opaque proof invalidates khi
refresh/error/stop; metadata complete chưa là install/NOR grant. Legacy2root
giữ behavior, read-only final inspect không sync/allocate khi active. [Plan](docs/development/ota-root-metadata-job-plan.md),
[technical](docs/development/root-metadata-jobs.md).
**84/84 native (platform51/publisher33),84/84 ASan/UBSan,84/84 UID65534**,
skipped0; không cộng252 distinct. Ba actual fork cuts ready/seal/context rename,
before/after I/O faults, no replacement inode, quota, malformed ledger/duplicate
keys, forged identities/bytes, CAS/admission được kiểm. Attempt1/2 compile wiring
fix; attempt3 bắt decoder compact/pretty canonical mismatch (19new fail), sửa
bằng storage encoder ởattempt4. Native final build9,039s/test0,336s+2,013s;
ASan131,799s/0,471s+5,383s, chỉ hai target (header làm storage rebuild).
Source21 SHA unchanged/cache/ELF/XML/log/nonroot/instrumentation tại
`build/evidence/root-metadata-jobs/attempt4/` và`asan1/`. Actual5TUs/cả2ELF có
ASan+UBSan. Floor3,75GiB/growth64MiB không dừng; C cuối ASan4.181.839.872B.
Không pending build/test; chưa newCI/commit/push/ARM/QEMU/NOR/power-cut. B2 còn
actual global owner, journal dispatch/health resources/source/readers/reset/
install binding và pre-manifest/partial cancellation. Chưa whole-job lease,
privileged foreground/retained-reader rollout/signed R→W/QEMU256MiB/haiWAN-LAN.
Image6GiB gate vẫn thiếu; tunnel/board sau. RL09/P0 mở, chưa gạch ID.

**RL09 Root record capacity — 04/12/2026, bước A/CP1 đạt:**
Native ReservedRecords giữ chính inode/extents cho record tương lai, fsync
lock/files/mọi ancestor trong root trước thành công. Immutable inventory actual
root/lock/parent/file IDs+capacity; resume chỉ exact protected zero-filled file,
không create/repair partial/nonzero. Seal payload variable-size cùng inode,
truncate/fsync/checked close/parent sync; failure latch, destructor không unlink.
Legacy exact-size/confirmation giữ nguyên; capability mới default unsupported.
[Plan A/B/C](docs/development/ota-root-job-reservation-plan.md),
[technical](docs/development/root-record-reservations.md).
**48/48 native,48/48 ASan/UBSan,48/48 UID65534**, skipped0;32 legacy +16 new,
không cộng144 distinct. Native final build9,826s/test0,319s; ASan13,983s/0,384s.
Review siết path/capacity trước copy inventory và admission sau truncate trước
fsync; regression actual root/lock replacement, reserve-sync/truncate revoke,
fork process death và syscall cuts. Source9 SHA unchanged, cache/ELF/XML/log/
instrumentation/nonroot tại `build/evidence/root-record-reservations/attempt3/`
và`asan2/`. Actual ELF/compile flags có ASan+UBSan, không chỉ dựa preset.
Floor3,75GiB/growth64MiB không dừng; C cuối ASan4.288.278.528B. Không pending
build/test, chưa ARM/QEMU/full matrix/TSan/newCI/commit/push. Đây là resource
primitive, không job/install authority hoặc whole-job reservation đã nối.
Tiếp B: Root job ledger bind actual install/job/reset/readers và consumption/
retention quota; publisher/journal phải dùng đúng reserved inode trước cấp real
lease. Sau đó privileged foreground và signed R→W/QEMU256MiB/haiWAN-LAN; image
gate6GiB vẫn thiếu. Inode IDs không thay namespace retention/reset fence; tunnel/
board sau. RL09/P0 mở, không gạch ID từ component checkpoint.

**RL09 actual R/W executable variants — 04/12/2026, CP1 đạt:**
R default1/read1..2/write1 giữ tên cũ; W explicit trial/health-owner targets
compile macro riêng default2/read1..2/write1..2. Trial có exact read-only
activation-support query không cần Root; actual trial/owner PT_NOTE và query
match trước/sau strip, mixed flags không override protocol. Image/native floor,
COW/source/default-deny provider không bị bỏ. [Plan](docs/development/ota-activation-writer-variants-plan.md),
[technical](docs/development/activation-writer-variants.md).
**260/260 native +12/12 Python contract cases**, UID65534 rerun58/58; không cộng
lại260 checkpoint trước. Source50 SHA unchanged/cache/ELF/XML/log/nonroot tại
`build/evidence/activation-writer-variants/attempt2/`. Attempt1 disk-growth guard
dừng sau R/W link, không compile failure. Full-debug W247.394.000B giữ trên D,
SHA/PT_NOTE verified trước strip native W28.674.352B; dọn4Wobjects40.904.112B.
Native resume chỉ build R/test còn thiếu40,240s, W reuse exact verified artifacts.
Floor3,75GiB giữ, resume growth192MiB không dừng; C cuối4.341.366.784B. Dọn file
trong WSL không là bằng chứng Windows đã trả dung lượng VHDX. Không còn pending
build/test; chưa sanitizer/ARM/QEMU/newCI/commit/push. Chưa W signed image/rollout,
actual Root job/reader/reservation issuer, privileged foreground, recovery job
qua reboot. QEMU256MiB/haiWAN-LAN còn image6GiB gate; tunnel/board để sau.

**RL09 activation dispatch recovery — 04/12/2026, CP1 đạt:**
Intent2 thêm dispatch witness receipt.next được fsync cùng directory trước
Parent send. Receipt giữ staging inode đến terminal rename, không tạo khoảng
trống giả no-grant. Existing v1 luôn observe-only; v2 chỉ retry exact intent/
operation khi same boot/source/preimage và chưa có witness. Partial unpublished
draft chỉ cleanup sau exact preimage/hash; foreign complete JSON fail closed.
Actual activate/inspect và protected retry log đã nối; reader bridge read1..2/
write1, actual writer2 chưa bật. Inventory báo staged2 và history range1..2 thật.
[Plan](docs/development/ota-activation-dispatch-recovery-plan.md),
[technical](docs/development/activation-dispatch-recovery.md).
**260/260 native** (Root source230/declaration30), **5/5 Python contract cases**;
host install/trial16 vàhealth-owner7 role invocations đều reject, actual stripped
PT_NOTE/query kiểm. UID65534 rerun58/58 (recovery28/declaration30), không cộng
distinct. Attempt1 phát hiện test target thiếu link activation library, đã sửa;
attempt2 incremental65,907s, source23,501s. Source49 SHA unchanged/cache/ELF/XML/
log/nonroot tại `build/evidence/activation-dispatch-recovery/attempt2/`.
Native disk guard3,75GiB/growth128MiB không dừng; C cuối4.670.365.696B. Không còn
pending build/test; chưa sanitizer/ARM/QEMU/positive NOR/CI/commit/push. RL09 còn
actual Root job/reader/reservation provider, privileged foreground, reader-first
writer2 composition và recovery job qua reboot. Image6GiB gate giữ; QEMU256MiB/
haiWAN-LAN và tunnel để sau theo scope. Không suy model/fork thành power-cut.

**RL09 mandatory source activation — 04/12/2026, CP1 đạt:**
SourceMaintenanceClient/private observation dùng actual required-feature
IPC cùng một Root session cho orchestration/query, reuse clock/receipt capture
logic với PreparedBranchClient. Gate bắt buộc source+prepared pair, so producer/
boot/hash/job/source/trace/reset, capture lại sau metadata; final source requery
không gia hạn expiry. Lease.permits nhận cả hai proofs (default deny), child
deadline min hai expiry/window. Tests positive dùng actual durable hold; thêm
late native release, malformed scope/age, missing hold, stop/revoke/clock và
same-session invalidation. [Plan](docs/development/ota-config-source-activation-plan.md),
[technical](docs/development/config-source-activation.md). **186/186 native**
(Owner162/publisher14/bootstrap10), host-refusal1/1 (16install/trial invocations
ngoài guest reject). UID65534 rerun37/37 (source/activation/child23 +publisher14),
không cộng vào distinct cases. Group build62,802s, Owner52,092s. Source38 SHA/
cache/ELF/XML/log/nonroot tại `build/evidence/config-source-activation/attempt1/`,
source unchanged. Root trial helper compile interface mới, install target no-work.
Gate source proof là thực; job/readers/reservation lease còn explicit Lab fixture,
chưa positive NOR/production provider. IPC315/63 là checkpoint nguồn trước riêng.

Người dùng đã compact bằng Windows Admin; report complete, VHDX giảm919MiB,
Windows free tăng963.182.592B. WSL ext4 rw và26protected/cache/ELF/R9 disk hashes
nguyên trước build. [Runbook/kết quả](docs/operations/wsl-headroom-2026-12-04.md).
Native guard floor3,75GiB/growth128MiB không dừng, C cuối4.750.864.384B; không
hạ image/QEMU6GiB gate. Không còn pending Admin/build/test live. Chưa ASan/TSan/
full matrix/ARM/QEMU/CI/commit/push/board/tunnel. RL09/P0 mở: actual Root job/
reader/reservation provider, privileged foreground, reader-first và pending
activation-intent recovery; sau đó nghiệm thu code COW trênQEMU256MiB/haiWAN-LAN.

**RL09 source maintenance IPC — 04/12/2026:** đã nối feature riêng
manager.config.source-maintenance.v1/role512 (default off), actions4–6 trong
branch framing tags62/63. Codec closed shape, registry revision CAS/actual
active expected, hold/release/current query và final worker provenance qua
authenticated socket. Role256/network owner không tự có maintenance quyền;
native lease default deny tiếp tục kiểm trên worker/I/O. Reply source_verified
chỉ true khi actual active source/version/store/bundle khớp và chưa release;
không suy ledger expected thành source proof. Child B release A trả tuple B/A
riêng. Prepare giữ durable actor/source/trace của hold, release trace riêng.

CP1 **315/315 native**: IPC110/Owner157/registry24/publisher14/bootstrap10 và
schema contract1/1. UID65534 rerun**63/63** (wire16/Owner branch47), không cộng
thành distinct cases. Actual low-memory ZeroMQ flow hold→prepare→Root metadata
publish→release, socket/Owner restart/revoke, source version mismatch và child
release đã đạt. Root lease vẫn explicit Lab fixture, chưa NOR/boot authority.
Build295,204s, IPC13,929s/Owner32,233s. Source32 SHA/cache/artifact/XML/log và
nonroot tại `build/evidence/config-source-maintenance-ipc/attempt1/`; unchanged.
Protoc36.2/standalone descriptor và source hash ở `schema/`; descriptor mới
accbf132... sau review additive feature-gated; legacy golden vẫn đạt.
Native group guard floor3,75GiB/growth16MiB không dừng, C group4.067.102.720→
4.070.395.904B; không hạ image/QEMU6GiB gate. Nonroot không build/image mới.
[Technical](docs/development/config-source-maintenance-ipc.md).
Chưa ASan/TSan/ARM/QEMU/full matrix/CI/commit/push. RL09/P0 vẫn mở: actual Root
job/source/readers/reservation lease, privileged foreground, reader floor2 và
pending activation-intent recovery; sau đó ARM/QEMU256MiB/haiWAN-LAN. C sau
group giảm do trạng thái host ngoài cohort; phải đo lại disk gate trước build/
image mới, không nhận old R9 frozen cohort là đã test COW code này.

**RL09 source maintenance — 04/12/2026:** đã nối durable hold/release vào
ConfigOwner serial worker và registry format2. Hold pin plan/job/SHA/full source
version/context/reset, new hold CAS registry revision; exact retry không recopy
hoặc hồi sinh released hold. Release operation/context riêng, không downgrade
registry sau release/reset. Reader floor2/Root authority opt-in default deny;
branches.v1 wire chưa mở rộng và production issuer chưa được cấp.
Source snapshot/inventory vẫn readonly; save/apply/reset bị chặn, in-flight
apply không bị hold chen ngang. Hold tồn tại qua restart/revoke/timeout; unknown
registry chặn ghi và clear queued apply, không nhận là hủy effect đã dispatch.
Source bị sửa ngoài owner lúc dừng được phát hiện recovery. B save/restart được
trong khi A còn hold; trusted release A từ B chỉ sửa registry, không mở store A.

CP1 source cuối **197/197 native**: registry24 +Owner149 +publisher14 +bootstrap10;
trong đó held-source gate query actual ZeroMQ và publish Root metadata đã đạt,
Root grant vẫn explicit Lab lease, không positive NOR/boot authority. UID65534
rerun **51/51** (registry24/Owner branch27), không cộng thành distinct cases mới.
Initial group build180,451s; final incremental41,040s, Owner tests50,752s.
Source19 SHA/cache/artifact/XML/log và nonroot checkpoint tại
`build/evidence/config-source-maintenance/attempt2/`; source unchanged.
Disk guard floor3,75GiB/growth64MiB không dừng; C cuối4.109.447.168B, không
hạ image/QEMU6GiB gate. [Plan](docs/development/ota-config-source-maintenance-plan.md),
[technical](docs/development/config-source-maintenance.md).
Chưa ARM/QEMU/sanitizer/CI/commit/push; code mới không nằm trong R9 frozen boot.
RL09/P0 vẫn mở. [Plan IPC kế tiếp](docs/development/ota-config-source-maintenance-ipc-plan.md)
đã soạn, chưa đổi schema/codec/transport cho feature đó. Tiếp theo actual authenticated maintenance IPC/broker và Root
job lease/source proof, reader floor2/whole-job reservation, pending activation
intent recovery/foreground; rồi tích hợp ARM/QEMU256MiB/haiWAN-LAN. Tunnel và
board/HIL tiếp tục hoãn, không tự commit/push scope mới.

**RL09 activation coordinator — 04/12/2026:** đã có PreparedBranchClient query
actual ZeroMQ/Manager worker, required feature và canonical plan/receipt/all
versions, clock boot/ns/suspend, producer/sample-age fence. Private observations
≤1s worker age trừ7ms guard; error/capture mới/stop invalidates old proof. Root
gate bắt buộc default-deny lease cho source maintenance/readers/reset/whole-job
reserve; source metadata branch/namespace/revision/reset phải khớp plan/receipt.
Publish dưới native lease/window, sau đó actual query mới và recheck metadata/
clock/lease trước private permit. Legal metadata1,1s được kiểm, không dùng aged
snapshot để activate; final metadata observe read-only không fsync lại.
Đã nối optional-required gate vào actual rauc_activation_guard callback sau
durable intent trước NOR grant. Deadline child được cap theo final worker-proof
expiry, không giữ5s nếu proof chỉ còn<1s. Stable installation operation tách khỏi
activation nonce: RAUC adapter dùng installed.job cho mapping, nonce cho attempt;
ghi chú cũ gán install-op từ activation intent được thay bởi contract này.
CP1 cuối **44/44 native** (activation/branch IPC/startup30 +publisher14) và host
refusal contract1/1 (16 invocation ngoài guest reject). Rerun25 native execution
UID65534 đạt, không cộng thành69 distinct cases. Fix fixture umask IPC; isolate
malformed/clock faults bằng fresh transports để tôn trọng backoff/quota1session,
không nới IPC policy. Initial build79,649s; final incremental36,085s, tests7,637s/
0,556s và host contract0,225s. Source18 SHA/cache/ELF/XML/log/nonroot tại
`build/evidence/config-branch/activation-cp1/attempt4/`.
Native guard floor3,75GiB/growth128MiB không dừng; C cuối4.182.233.088B, không
áp cho image/QEMU6GiB gate. [Technical](docs/development/config-branch-activation.md).
Chưa production lease/broker (actual source quiescence/readers/registry reserve),
Root COW CLI provider, actual pending-intent resume qua reboot, privileged
Manager entry/reader-first/global reset/GC/ARM-QEMU/sanitizer/new CI/Git. Native
positive coordinator dùng explicit Lab lease, không positive NOR effect. RL09/P0
giữ mở; tiếp theo actual maintenance/provider và Root intent recovery/foreground,
không coi compiled gate hoặc private permit native là activation board pass.

**RL09 Root metadata publisher — 04/12/2026:** đã có update-agent component
RootConfigPublisher trên hai private roots. Shared storage codec install-context
thay parser riêng của native issuer, giữ JSON v1/no file migration. Publisher
chỉ thêm/thay target, giữ source/fallback mappings, CAS hai revisions, không tạo
factory anchor khi missing. Reserve actual temp files/extents của cả hai root
trước append; sync/staging exact/raw-CAS/context replace/selection replace và
readback. Context-only hoặc rename uncertainty retry dùng actual files +confirm
allocation, không append/copy lại bytes đã chuẩn bị đúng. Không fallback write_new
khi allocator unsupported. Staging tamper bị chặn trước promote; temp quota8/root.
CP1 cuối **71/71 trực tiếp**: publisher14, native bootstrap10, branch Owner40,
selection7. Owner scenario đã nối publisher→selected B→save/restart→fallback A;
boot authority của scenario vẫn là explicit LabBootAuthority, không actual NOR.
Rerun24 execution UID65534 đạt (publisher14/startup7/native refusal3), không cộng
thành95 distinct tests. Initial compile lỗi hai SCOPED_TRACE cùng dòng đã sửa;
intermediate69 pass riêng, final incremental8,132s, tests1,368s/0,070s/10,516s/
0,232s. Source17 SHA/cache/ELF/XML/log/nonroot evidence tại
`build/evidence/config-branch/root-publication-cp1/attempt2/`.
Native guard floor3,75GiB/growth64MiB không dừng; C cuối4.235.739.136B, không
áp margin này cho image/QEMU. [Technical](docs/development/config-branch-root-publication.md).
Metadata complete chưa là activation grant hoặc whole-job reservation: registry/
bundle/image/recovery budget, actual Root journal/Manager proof provider và NOR
pre-effect gate, privileged entry/actual reader floor/reset/GC/QEMU còn mở.
Chưa ARM/QEMU/sanitizer/new CI/Git; RL09/P0 giữ mở. Tiếp theo nối publisher vào
actual activation intent boundary trước NOR enable, giữ target disabled khi thiếu
provider/proof/reservation; không đổi legacy baseline để có positive test.

**RL09 native boot issuer — 04/12/2026:** đã thêm target Linux riêng
`sbk::edge::config_branch_bootstrap`, không kéo OTA/verifier vào core Owner.
Root install-context capture đọc actual private root/strict owner.lock/pinned
Root record, closed v1 ≤16KiB/8slot/canonical uint64 strings. Issuer nhận actual
ObservedLinuxBoot + verified current release files, tự capture self/kernel,
match signed Manager executable, bind slot/release và op/job/gen từ protected
context với raw selection SHA. Recheck trước issue; giữ exclusive context→
selection locks và short-lived clock-bound grant tới handoff trước drop UID.
Root producer và privileged foreground chưa nối; context không tự chứng minh
install/activation, native host chưa có positive actual-NOR grant evidence.
CP1 **17/17 trực tiếp**: bootstrap10 (7 Root-file/capture scenarios +3 refusal),
startup regression7; Root-positive không skip khi chạy UID0. Rerun3 refusal
UID65534 đạt, không cộng thành20 distinct cases. Initial build34,746s; final
incremental12,389s, tests0,084s/1,824s. Source17 SHA/cache/ELF/XML/log ở
`build/evidence/config-branch/native-boot-cp1/attempt1/`, nonroot evidence kèm.
Native guard floor3,75GiB/growth64MiB không dừng, C cuối4.251.635.712B. Chưa
ARM/QEMU/ASan/TSan/new CI/Git. [Technical](docs/development/config-branch-native-boot.md).
Root publisher phải persist context +selection sau actual install readback và
trước NOR enable/trial (operation lấy từ activation intent đã persist), giữ
source/fallback mappings; không publish sau effect rồi mặc định startup có data.
Tiếp theo Root journal producer/pre-activation gate và privileged Manager entry,
actual reader floor/reservation/reset/GC/QEMU còn mở. RL09/P0 chưa đóng.

**RL09 selection/startup — 04/12/2026:** ConfigBranchSelectionStore JSON v1
đã có actual durable commit/reopen/CAS, raw SHA, slot/release/install op/job/gen,
reset epoch/gen và prepared receipt reference. Manager startup resolver mở
strict existing branch qua actual directory factory hoặc trusted legacy opener;
verify registry/reset/receipt/current store/profile, kiểm lại registry và authority
trước handoff cùng store/environment sang ConfigOwner. Không fallback/provision
khi root missing/empty; normal save revision2 trên B vẫn được đọc khi restart,
fallback A giữ version/data source. Protected selection metadata không tự cấp
boot/install authority; production issuer/default foreground chưa nối.
CP1 cuối **61/61 trực tiếp**: selection7, Owner branch40 (startup7 + existing33),
registry14. Incremental build28,264s; tests0,275s/9,676s/2,274s. Chạy lại14 case
selection/startup UID65534 đạt; không cộng thành75 case riêng. Sửa trong batch:
default field initialization dưới Werror; temp quota kiểm trước write, không tạo
temp9; registry recheck reject encode failure thay vì optional-null equality.
Source18 SHA/cache/ELF/XML/log và nonroot evidence tại
`build/evidence/config-branch/startup-cp1/attempt2/`; attempt đầu giữ nguyên.
Native disk guard floor3,75GiB/growth64MiB không dừng, C cuối4.277.710.848B;
không dùng margin này cho image/QEMU. [Technical](docs/development/config-branch-startup.md).
Chưa ARM/QEMU/ASan/TSan/new CI/Git của batch. RL09/P0 vẫn mở; tiếp theo nối
Root issuer từ actual boot/running verified image/protected install journal và
reader-first floor trước activation, rồi retained reset/GC/reservation và QEMU.

**RL09 directory factory — 04/12/2026:** application DirectoryBranchFilesFactory
đã thay setup ghép path của fixture; IPC prepare/recover/query dùng actual factory.
Container giữ owner lock, closed namespace BranchId32hex, default16/hard32 roots,
derive count từ list; no implicit GC/repair. Platform open_root dùng pinned
relative FD, exclusive create/strict existing, sync child lock/dir và container
lock/dir, recheck binding. Chưa select root hoặc cấp actual writer floor.
CP1 đầu **152/152 trực tiếp** (factory5+IPC12+Owner103+platform32), build83,362s.
Sau bổ sung sync container lock: incremental7,477s, **65/65 trực tiếp**
(factory/IPC/BranchOwner33 +platform32), reuse87 legacy riêng. Cả hai revision
có9case chạy lại UID65534 đạt; không cộng thành full-suite mới. Source16 SHA/
cache/ELF hashes/XML/log/handoff cuối tại
`build/evidence/config-branch/directory-factory-cp1/attempt1/`.
Guard native floor3,75GiB/growth64MiB không dừng, C cuối4.313.468.928B; không
áp margin này cho image/QEMU. [Technical](docs/development/config-branch-directory-factory.md).
Actual startup/slot/release/branch selection, reader-first rollout/capacity16,
global retained reset/GC/whole-job reservation và ARM/QEMU của code mới còn mở.
Không commit/push/CI mới; RL09/P0 chưa đóng. Tiếp theo nối startup resolver và
actual reader proof trước writer activation, bám supported baseline9dc, không
nhận legacy O v5 negative/incomplete evidence là gate đã pass.

**RL09 Manager branch IPC stage2 — 04/12/2026:** đã viết adapter prepare/recover
async admission vào actual worker, query actual Linux roots, tracked writes4/
pending reads8 và native deadline≤2phút. Kiểm canonical/hash/operation, auth/
producer/sample/lease ở boundary; closed giữ write tracking. Result worker pin
producer/timestamp/store_outcome/final local lease, không serialize authority.
Native CP1 **143/143 trực tiếp**: IPC12, Owner103 (BranchOwner16+legacy87),
platform28; incremental24,886s, tests3,694s/33,658s/0,322s. Riêng directory test
UID/GID65534 đạt1/1, không cộng thành144 case khác nhau. Real ZeroMQ qua cold
owner/server query đúng actual files và producer mới; orphan recovery không
replay, async/quota/ACL/revoke/deadline/tamper/session/owner đều đạt. Test lộ lỗi
mkdir0700 dưới socket umask0177 thành0600; đã sửa pin/fchmod/recheck directory
và kiểm existing unsafe không bị repair. Fixture shared ownership và gate list
cho empty registry cũng đã sửa. Source26 SHA/cache/XML/binary hashes/evidence tại
`build/evidence/config-branch/manager-ipc-cp1/attempt2/`; reuse13 wire source không
đổi, không nhận old IPC binary là rebuilt Owner ABI. Preflight margin có lần
dừng trước compiler; lượt cuối giữ floor4GiB, siết growth32MiB, guard không dừng,
C cuối4.339.490.816B. TRIM WSL thành công nhưng không tính logical trimmed là
Windows reclaim; chưa compact hoặc mở QEMU. [Technical](docs/development/config-branch-ipc.md).
Chưa production factory/actual reader-floor/Root selection/ARM/QEMU/ASan/TSan/
commit/push/CI; RL09/P0 vẫn mở.

**RL09 branch IPC — 04/12/2026:** đã viết wire/transport prepare/recover/query
với feature manager.config.branches.v1 và role riêng256. Plan16KiB/request20KiB,
reply4KiB; legacy payload/Hello4KiB giữ, optional Hello.field6 offer riêng để
old server không từ chối Limits trước negotiation. Capability mặc định disabled,
Ở mốc stage1 chưa có Handler Manager; native stage2 đã đạt phía trên, còn
actual writer-floor/Root selection.
Checkpoint cuối **104/104 native** (branch10+legacy94), schema contract1/1 đạt;
incremental29,530s, tests0,230s+13,244s. Rà kèm sửa whitelist client và Hello
backward compatibility bằng field6; các lỗi fixture socket umask, session cap
và synthetic oneof đã sửa đúng policy hiện hữu, giữ intermediate evidence. Final
descriptor audit đã đạt: chỉ5message/2enum, tags62/63, field6 và synthetic oneof;
bỏ đúng additions thì phần còn lại byte-identical với baseline b659…af6. Final
descriptor SHA c4adcdae051d62c0e657e997e7c25d8b7ae7ee65509d191a0a774fc1b2ff03e8.
[Plan](docs/development/ota-config-cow-ipc-plan.md) và
[technical](docs/development/config-branch-ipc.md); evidence trong
`build/evidence/config-branch/ipc-wire-cp1/attempt4/` (hash source/current,
XML/log/cache/schema/audit). Guard4GiB/256MiB không dừng, C cuối4.708.581.376B.
Chưa ARM/QEMU/ASan/TSan của batch,
không commit/push/CI, RL09/P0 giữ mở. Bước tiếp theo Handler admission + actual
owner query và production reader/maintenance provider, không nhận wire pass
là migration qua slot đã hoàn thành.

**COW complete-target recovery — 04/12/2026:** explicit recover_branch đã vào
serial worker, cùng plan/context/source CAS và live writer lease. Chỉ target
đủ file/exact metadata/inventory mới được confirm allocation trên actual files,
sync/readback và persist recovered receipt; không create/replay/repair partial
payload. Native CP1 **301/301 trực tiếp** (platform25, registry14, Owner101,
storage148, model13), incremental95,468s. Evidence/source SHA/cache/disk guard
tại `build/evidence/config-branch/recovery-cp1/checkpoint.json`.
Rà tiếp phát hiện opener của factory existing có thể tạo lại missing owner.lock;
đã sửa bằng strict Linux API không O_CREAT. Incremental42,952s và **43/43**
riêng (platform27 + Manager BranchOwner16) đạt; missing root/lock, unsafe lock,
exclusive/inode replacement và query/recovery không repair được kiểm. Evidence
`build/evidence/config-branch/recovery-lock-cp0/checkpoint.json`.
Không cộng hai revision thành full-suite mới; chưa rerun storage/registry/
model/legacy Owner hoặc ASan/TSan/ARM/QEMU. Guard4GiB/256MiB không dừng.
[Technical](docs/development/config-branch-recovery.md). IPC/updater/
protected selection/actual reader floor/global retained reset/GC/reservation
toàn job và QEMU của code mới vẫn mở; không commit/push/CI, RL09/P0 chưa đóng.

**Manager COW CP1 — chạy03/12, ghi04/12/2026:** native worker prepare/query/
reconcile registry, bounded owned plan, dedicated in-memory writer lease, source
reset/stop fence, durable preparing/prepared và actual-target readonly query đã
nối. Registry JSON v1 ngoài store:4job/256KiB/8temps, snapshot export8credit.
Reset barrier pin operation/context/expected trước purge; monotonic generation
giữ job cũ ineligible kể cả epoch bị dùng lại. Fresh reconcile ack actual backend
completed reset. Receipt plan SHA được so với actual manifest request/context.
Native **183 trực tiếp** (registry14 + Manager COW10 + storage146 + model13),
reuse87 legacy Owner và23 platform. First build92,979s; fixture view-during-reset
lỗi đã sửa; attempt1 build85,778s và tất cả nhóm đạt. Source SHA khớp.
[Technical/evidence](docs/development/config-branch-manager.md). Chưa production
writer-floor provider/IPC/protected selection/actual reader rollout; partial
preparing recovery, coordinated reservation, reset retained branch và GC còn mở.
Chưa ARM/QEMU code mới, commit/push/CI; RL09/P0 giữ mở.

**Dung lượng:** retire đúng10staging R9 giải phóng1.689.575.424B allocated ext4,
100top-level files và13images/NOR/journal nguyên hash. Giữ ELF baseline9dc
21.228.752B trên D tại `build/evidence/ota-supported-baseline/owner-9dc-aarch64.elf`.
Không compact hoặc nhận số freed ext4 là Windows reclaim. Native-only checkpoint
dùng512MiB growth budget/margin4GiB, guard không dừng; chưa mở cohort QEMU mới.

**COW physical storage CP1 — 03/12/2026:** `reserve_new_files` Linux allocate
actual inode/extent, giữ root/lock/FD; `prepare_branch` kiểm source inventory và
copy đủ binding vào store/epoch/generation mới, ledger rỗng/unconfirmed, parser
readback và source/root recheck. Default retention8 giữ, hard bound16 opt-in
cho target8binding còn chỗ commit; quota/floor giữ. Native Debug cuối **182/182**:
platform23 + legacy storage133 + import13 + model13. Initial build58,132s; followup hai coverage
case chỉ file-store14,969s/test12,983s, reuse platform/model không đổi. Có actual
8binding/chunk64KiB/next commit generation9, distinct binding generations,
format1→2, stale CAS/reopen, source bytes unchanged, source tamper, reset reject,
ENOSPC/identity/shortIO/fault/cancel. [Technical/evidence](docs/development/config-branch-import.md).
Rà boundary đã bỏ `open()` recovery khỏi import readback, truyền deadline/stop
vào parser readonly; stop sau file đầu không đọc tiếp. Exact metadata bytes được
đối chiếu nên operation ID/manifest+binding hash bị đổi nhất quán vẫn bị reject.
Storage full145 đạt sau readonly fix; final import13 đạt3,100s, chỉ incremental
target13,514s và reuse legacy133/platform23/model13 không đổi. Final SHA/log/XML
ở `import-cp1/metadata.json`, không nhận182 là full suite chạy lại toàn bộ.
Ở mốc physical CP1 chưa Manager worker/registry/durable receipt; native đã nối
ở checkpoint phía trên. Còn IPC/selection/reset mọi retained branch/
actual reader capacity16 rollout/GC; chưa ARM/QEMU của code mới. R9 frozen là
artifact trước batch này. RL09/P0 giữ mở, chưa commit/push/CI mới.

Đã đọc ConfigOwner/Authority hiện tại và lập [batch Manager/registry](docs/development/ota-config-cow-manager-plan.md):
owner-only prepare qua worker có lease/reset/stop fence, plan/receipt bền vững,
factory cấp roots, rồi typed IPC/updater/actual reader/protected selection và
global reset/GC. Không nới admission5s hiện có cho mọi action, không đưa borrowed
destination pointer vào async job. Native component đã đạt như trên; tiếp tục
recovery/IPC/updater/selection theo ủy quyền tự động.

**COW CP0 — 03/12/2026:** triển khai plan v1 bounded16KiB/8binding, canonical
JSON/golden và target namespace mới. Debug incremental **13/13** trực tiếp đạt;
build cuối7,931s, CTest3,068s. Hai range-loop copy JSON trong test bị compiler
chặn ở lần đầu, đã sửa const reference. Evidence `build/evidence/config-branch/`.
[Technical](docs/development/config-branch-codec.md). CP0 chỉ kiểm model;
physical storage đạt CP1 phía trên, Manager/selection/reset barrier còn mở. R9 đã
đạt với frozen391source và không chứa các sửa model này; không rebuild ARM/
full matrix. Chưa commit/push/CI mới, RL09/P0 giữ mở.

Batch tiếp theo đã lập [physical reservation/import plan](docs/development/ota-config-cow-import-plan.md):
giữ owner/source lease trong operation riêng, reserve actual file/inode/extent,
import đủ binding vào namespace mới và readback trước publish. Không thay public
inventory500ms, không hạ reset semantics store3 hoặc cấp activation từ model.
Native storage batch đã đạt CP1; tiếp theo Manager worker/registry/actual reader
và protected startup selection, theo ủy quyền tự động, không chờ duyệt lại.

**RL09 exact-artifact R9 — 03/12/2026:** launcher natural exit0/2082,139s,
report2078,080s. Đủ11boot thật/3signed install/7native proof,256MiB/hai WAN-LAN
NIC. Source fallback B1→cold→install A3→g3r1; finalA3/B1,orderA B,counters3/3.
Owner9dc15240…6151 cùng pre-confirm R1; package R7 cùng33738792…a94. Freeze
455artifact/13diskhash/391source từ frozen tree, không so live worktree đã sửa.
Archive audit fsck0/quick_checkok,1374/4096record,33/128page,135168B,cursor0,
lineage/config/profile/identity giữ nguyên. Service incidents0; A3 recovery1
cùng operation, physical dispatch1/recovery0/regrantfalse. Window1000ms giữ;
receipt979,690ms, total1052,129ms gồm finalization. Sampled available127008KiB/
all-PSS82608KiB, không phải peak/reservation. Original images/NOR/journal giữ
hash; disposable copy đã xóa. [Technical/evidence](docs/development/ota-post-confirm-fallback-r9-qemu-checkpoint.md).
Baseline recovery LAB với exact Owner đạt cả pre/post; COW/reader rollout/GC/
reservation/storage-fault/board gates còn mở, không gạch RL09/P0 hoặc tự Git.

**RL09 — 03/12/2026:** post-confirm fallback R8 đã đạt CP2, exit0/1872,426s:
11boot U-Boot/3signed install/7native confirmation trên256MiB/hai WAN-LAN NIC.
Fallback B1→cold source→install/activate A3→g3r1 đủ raw-audit. DB cuối1342/4096
record,32/128page, quick_checkok và lineage/config/profile/identity giữ nguyên.
Freeze452artifact/13diskhash/source83. Service-health incident0; A3 có một
transport recovery cùng operation, đọc receipt/good và không physical regrant.
[Checkpoint/giới hạn](docs/development/ota-post-confirm-fallback-qemu-checkpoint.md).
CP1 archive18/18 mỗi Debug+ASan, Python35/35; chưa full matrix mới hoặc commit/
push/CI. Legacy O spike đã terminal với negative/incomplete evidence; current
pre-confirm R1 đã đạt CP2 như mục dưới. Host harness đã freeze để chạy R9
với exact artifact và tách khỏi source phát triển tiếp. COW/GC/reservation/
board gates chưa đạt, RL09/P0 vẫn mở.

**Legacy recovery spike:** pre-R2/post-R1 đều terminal1 và đã freeze. Pre-R2
timeout900s, raw admission+pending intent/no plan/receipt, NOR before; proposal
hash chỉ khớp B A cho running A. Post-R1 có B1 native confirm +3startup fault;
actual old O reject source `install NOR primary scope`, journal/NOR nguyên.
Wrapper lỗi hai identity exception làm experiment chưa hoàn tất. Không gọi
hai cohort này là recovery pass; original inputs giữ nguyên.

**Harness R3 đạt CP1:** sửa entrypoint identity, bounded diagnostic observer,
raw pending delta và positive proof audit. **17unit +35generation policy,
CTest3/3** gồm default composition đạt; audit frozen raw evidence đạt. Native
digest đối chiếu theo captured material, không nhầm SHA JSON. Không rebuild
C++/ARM/full matrix. Evidence `build/evidence/ota-legacy-recovery/harness-r3/`.
Post-R2 và pre-R3 đã terminal/freeze; không resume disk lỗi.
Chưa commit/push/CI mới; RL09/reader-first/COW/GC/reservation vẫn mở.
[Technical](docs/development/ota-legacy-recovery-bootstrap.md) ·
[Scope](docs/development/ota-legacy-recovery-spike-plan.md).

**Pre-confirm source recovery đạt component Debug:** đã sửa policy selection
trong generation capture/NativeSource cho candidate chưa có last-good và hết
trial; vẫn kiểm activation/NOR/slot/boot thật. Source được promote khi confirm,
candidate giữ0, không thêm journal format/binding hoặc nới deadline. **206/206
C++ (8regression mới), Owner process contract1/1group** đạt; incremental build
hai target38,853s, không full matrix. Evidence `build/evidence/ota-pre-confirm-source/cp0/`.
ARM64 Owner incremental build đạt79,011s, đo actual ELF notev6/chínformat;
QEMU nhánh mới/cold source/install kế sau đó đã đạt R1 bên dưới. Evidence ARM ở
`build/evidence/ota-pre-confirm-source/arm64/`.
[Scope](docs/development/ota-pre-confirm-source-recovery-plan.md).

**Legacy post-R2 hoàn tất:** natural exit0/671,427s, đủ6boot/one signed install,
B1 native confirmation/3startup fault/source A0. Actual O reject source
`install NOR primary scope`, journal/NOR không đổi. `probe_completed=true`
nhưng `recovery_supported=false`; wrapper exception identity đã kiểm thật.
Freeze98artifact/5diskhash, old/source/payload/kernel nguyên hash tại
`build/evidence/ota-legacy-recovery/post-r2/`. Pre-R3 terminal watchdog900s,
freeze30artifact/5imagehash; disposable audit có admission+intent, no plan/
receipt, NOR before, services healthy. Chưa exact native reason/recovery result.
Hiện không còn legacy VM. Reader-first vẫn phải có đường bootstrap/
recovery có bằng chứng, không suy extension note sửa được O trong retained slot.

**Pre-confirm fixture đạt CP2:** thêm opt-in năm boot A0→B1 fault→source
g1r1→cold source g1r2/install B2→B2 g2r1, dùng current Owner ARM64 đã build.
Raw audit dùng expected source role/release explicit, giữ default path; source
ZIP/manifest và disk floor6GiB. **9unit mới+35generation+17bootstrap, CTest4/4**
và shell syntax đạt; không build C++/ARM lại. R1 natural exit0/929,086s, đủ5boot,
2signed install/3native confirmation; source/cold/next B2 đã raw-audit.
Freeze157source/153artifact/12diskhash. Archive quick_checkok,676/1024record,
19/128page, lineage/config/polling/time/identity giữ nguyên. No recordedservice
incident/transport recovery; sampledMemAvailable121980KiB/maxallPSS81676KiB,
không peak/reservation. Không còn VM. Evidence
`build/evidence/ota-pre-confirm-source/qemu-r1/`, target
`/var/tmp/sbk-edge-preconfirm-source-r1`. C sau cohort7,26GiB. Chưa commit/push/CI.
[Technical](docs/development/ota-pre-confirm-source-recovery.md).

Gate baseline cuối còn post-confirm với artifact cuối, reader-first/COW/GC/
reservation/reset branches chưa đạt; RL09/P0 vẫn mở. Theo negative legacy
evidence, O v5 không là supported P0 OTA baseline; không giả sửa O bằng note
extension. [Quyết định/gate](docs/development/ota-supported-baseline-decision.md).

**Dọn artifact đã kiểm:** sau R1 freeze/archive audit, bỏ9staging directory
(1.360.035.840byte) và9legacy rootfs copies trùng exact immutable reference
(1.892.999.168byte). Tổng3,03GiB allocation ext4; current R1 cả12image/79top-level
files nguyên hash, mọi legacy NOR/journal/boot/original giữ. Reference/restore
map và retirement report được lưu riêng. C sau đo7,16GiB, chưa compact VHDX,
không nhận3,03GiB là Windows reclaim. [Operation](docs/operations/ota-image-dedup-cleanup-2026-12-03.md).

**Bước kế đã lập scope:** [frozen host harness](docs/development/qemu-frozen-harness-plan.md)
để source test không phụ thuộc worktree đang sửa, rồi post-confirm R9 với exact
Owner9dc…/app packageR7; giữ256MiB/hai WAN-LAN NIC. Chưa triển khai helper hoặc
chạy R9 ở checkpoint đó. Helper bounded/executor đạt **8unit, CTest5/5group**
(35generation/17legacy/9preconfirm/default process): source/input seal, isolated imports, no overwrite/resume,
private regular disk/firmware/QEMU hash. Không build C++/ARM/app lại.
[Technical](docs/development/qemu-frozen-harness.md). Fresh R9 bắt đầu prepare,
chưa QEMU result; target `/var/tmp/sbk-edge-generation-fallback-r9`, evidence
`build/evidence/ota-post-confirm-fallback/qemu-r9/`. Không sửa inputs/runtime
của cohort sau seal, source viết tiếp phải tách khỏi kết quả frozen. R9 đã seal
391source, Python isolated thực thi từ target/source-tree; đã audit boot0/1,
đang boot2/install generation2. Handle37691; QEMU actual PID được observer
ghi kèm start ticks, không suy live từ marker. Chưa post-confirm result.

**COW trước CP0:** đã chốt [contract](docs/architecture/config-branch-contract.md)
về BranchId riêng, new store/epoch/gen/revision1, all-binding active snapshots,
source history giữ nguyên, không copy operation/control ledger; apply mới và
reset barrier/reader floor/physical reservation. Chưa code branch/model/import
hoặc claim migration pass. R9 frozen không thay đổi do công việc này.

**VP03.3B.2 đã triển khai và đạt CP2 ngày 28/11/2026.** `CredentialStore::read_staged()` trả snapshot move-only gắn generation/reference, xác minh inventory và SHA-256 theo manifest v1; private key được đọc vào buffer giới hạn có cleanup. Probe QEMU stage RSA-2048 PKCS#8 DER 1.217 byte, đọc lại từ store và nạp qua VICI typed API. QEMU x86_64/strongSwan exit 0; strict CRL **4/4** (fresh allow, missing/expired/revoked deny), 0 protected plaintext và 0 kernel drop. Full Debug **748/748**; Release smoke **21/21**; ASan/UBSan subset **21/21**. Evidence `build/evidence/vp03.3b2/`, gồm guest `guest-20261128T083538Z-398/`. Worktree trên `e0008b2`, chưa commit/push/CI. Đây là proof lab; chưa nối activation/net-agent production, store chưa lưu issuer trust anchor và chưa kiểm board/HIL. Kế hoạch VP03.4 đã được rà với source về binding digest/receipt cũ, journal giữa hai store và reset catalog; người dùng đã duyệt, hiện làm CP0 transport spike. [Kết quả và technical](docs/development/vp03-ipsec-credential-plan.md#8-kết-quả-vp033b2-ngày-28112026) · [Kế hoạch và checkpoint VP03.4](docs/development/vp03-credential-activation-plan.md#8-tiến-độ-cp0).

Rà soát kế hoạch VP03.4 trên source libzmq/cppzmq đang pin: `zmq::buffer`/`zmq_send` dùng `zmq_msg_init_buffer()` và không có callback zeroize cho vùng message nội bộ. Protobuf cũng tạo object/string trung gian, nên thiết kế đã duyệt tách blob bí mật thành frame nhị phân multipart, envelope chỉ giữ metadata. Parser bundle CP0 kiểm trần 128 KiB, header/version/count, type/flags/length/order, entry bắt buộc, SHA-256 order CA/CRL và descriptor version/length/SHA-256 toàn frame; trả fixed array tối đa 14 borrowed views, không copy payload. Golden vector pin digest bằng regression. API credential hiện nối vào Manager client/server, feature `manager.credentials.delivery.v1`, role `credential_consumer`, hard cap 160 KiB theo opt-in, source contract có pin, client move-only lease wipe, server global slot và ACK retry. Test trước đó 23/23 là baseline pre-API; kết quả hiện tại được ghi tại checkpoint VP03.4 bên dưới. Không cam kết wipe kernel/swap/crash dump. Xem [checkpoint CP0](docs/development/vp03-credential-activation-plan.md#8-tiến-độ-cp0).

Wire contract CP0: credential reply gồm Protobuf metadata frame và binary bundle frame; bundle v1 có header `SBKC` + version + entry count, entry type không giảm và length-prefixed, với encoding DER và thứ tự xác định cho nhóm lặp. Private key dùng PKCS#8 DER; cert/CRL dùng DER; digest là SHA-256 toàn frame; entry count 3–14. Request/reply mang generation và ref; ACK dùng delivery UUID/generation. Regression parser chạy golden vector framing 29 byte và pin digest, payload sentinel không phải DER. Local issuer anchors không nằm trong bundle. Decoder chỉ trả view có giới hạn; type lạ/đơn bị lặp, sai thứ tự/flags, overflow, thiếu field, trailing bytes hoặc vượt cap đều reject. Runtime credential operation đã nối vào Manager IPC; production provider chưa nối CredentialStore.

Rà soát cap IPC bổ sung đã được khắc phục trong VP03.4: feature chỉ được thương lượng khi peer có `credential_consumer` và client offer cap 160 KiB; `network_owner` riêng lẻ không đủ. Hai ca authorization/negotiation nằm trong kết quả 8/8 ở trên.

**VP03.4 CP0.1 — đo queue transport (29/11/2026):** thêm `EightSlowPeersFillRouterQueuesAtClientHwmOne` trong `tests/unit/ipc/manager_config_pressure_test.cpp`. Target Debug build thành công. Spike transport-only dùng 8 CURVE/ZAP DEALER, ROUTER HWM=4, client SND/RCVHWM=1, frame reply 160 KiB và dừng đọc: mỗi route nhận 7 reply trước backpressure, tổng 56 reply/9,175,040 byte payload. RSS delta lấy từ `smaps_rollup` là 9,088–9,292 KiB qua 10 lần lặp (trung vị 9,230 KiB). Manager pressure và global credential-slot regression đạt 4/4. Đây là baseline queue HWM không có `ByteBudget`; không chạy qua `Manager::Server` pending gate, không tách kernel buffers và không đo combined Manager/Runtime. Credential slot riêng vẫn chặn mọi bundle secret thứ hai cho tới ACK. Ứng dụng ledger được đo riêng ở CP0.2. Technical: [Manager IPC](docs/development/manager-config-ipc.md), [contract](docs/architecture/manager-config-ipc-contract.md), [VP03.4](docs/development/vp03-credential-activation-plan.md#8-tiến-độ-cp0).

Rà soát VICI: typed API hiện là `sbk_edge_vici_lab`, chỉ build dưới `BUILD_TESTING` + `SBK_EDGE_ENABLE_IPSEC_LAB` và phụ thuộc `NamespaceId`/PID fixture. Kế hoạch VP03.4 dùng nó để chứng minh QEMU/Linux lab; production VICI adapter và UID/service identity được tách thành milestone phát hành sau, không bỏ lab compile guard.

Rà soát issuer policy: validator/store hiện nhận trust anchors qua borrowed `CredentialValidationPolicy`; chưa có provider hoặc durable owner cho factory/site anchors. Kế hoạch VP03.4 thêm `IssuerPolicyProvider` read-only contract dùng explicit QEMU fixture; không coi `CredentialStore` là owner của anchors. CP2 chỉ kiểm site credential purge không sửa fixture ngoài store, không tuyên bố factory trust production được lưu/giữ qua reset. Production Identity/Provisioning owner và reset participant cần plan riêng.

**VP03.3B.1 đã duyệt, triển khai và đạt CP1 ngày 28/11/2026.** `ViciLab` có API typed cho credential, chặn bốn lệnh credential qua JSON tổng quát; bản davici lab xóa serialized request khi completion/cancel/disconnect và khi grow buffer. Probe chuyển sang API typed. Debug opt-in build hai target và CTest **7/7**; ASan/UBSan **7/7**. Evidence `build/evidence/vp03.3b1/`. Worktree local trên `e0008b2`, chưa commit/push/CI; chưa production/board. Bước kế tiếp VP03.3B.2 đã hoàn tất CP2 như mục hiện tại. [Technical và log](docs/development/vp03-vici-credential-transport.md#kiểm-chứng-cp1).

**VP03.3A đã duyệt, triển khai và kiểm chứng ngày 28/11/2026.** Build Debug opt-in đạt. QEMU x86_64 với strongSwan 5.9.13 xác minh UID 65534 bị từ chối ở socket fixture, load lặp giữ một ID, unload key còn leaf, restart dưới guard tạo epoch và inventory rỗng. CRL strict đạt **4/4**, 0 protected plaintext và 0 kernel drop. Host kiểm log đạt sau sửa nhận nhầm header SSH công khai và dùng lại bằng chứng guest. Evidence `build/evidence/vp03.3a/guest-20261128T072733Z-421/`. Worktree local trên `e0008b2`, chưa commit hay chạy hosted CI cho VP03.3A. [Technical và kết quả](docs/development/vp03-vici-credential-spike.md) · [Phạm vi VP03.3B.1](docs/development/vp03-ipsec-credential-plan.md#7-phạm-vi-trình-duyệt-cho-vp033b1).

**VP03.2 đã duyệt, triển khai và đạt CP1 trên WSL2 ngày 28/11/2026.** Kho credential lab dùng file riêng, owner lock, manifest v1 có CAS và một generation staged. Kiểm reopen, mất process quanh replace, quyền file, redaction và hồi quy config store. Debug **44/44**, ASan/UBSan **14/14**. Evidence tại `build/evidence/vp03.2/`. Worktree local trên `e0008b2`, chưa commit hay có hosted CI cho VP03.2. Mốc tiếp theo là spike VP03.3A. [Technical và CP1](docs/development/vp03-credential-store.md#checkpoint-cp1) · [Phạm vi VP03.3A](docs/development/vp03-ipsec-credential-plan.md#6-phạm-vi-trình-duyệt-cho-vp033a).

**VP03.1 đã duyệt, triển khai và đạt CP1 trên WSL2 ngày 28/11/2026.** Module VPN xác minh X.509, PKCS#8, DNS SAN, issuer chain và hạn, trả fingerprint cùng hạn sớm nhất của chuỗi. Debug validator **17/17**, Debug network v2 **10/10**, ASan/UBSan validator **17/17**. Log, JUnit và checksum 6 đầu vào tại `build/evidence/vp03.1/`. Worktree local trên `e0008b2`, chưa commit hoặc có hosted CI cho VP03.1. Kế hoạch chi tiết VP03.2 đã trình. [Technical và checkpoint](docs/development/vp03-credential-validation.md#checkpoint-cp1) · [Phạm vi VP03.2](docs/development/vp03-ipsec-credential-plan.md#5-phạm-vi-trình-duyệt-cho-vp032).

**VP02 lab đã chốt xuất bản trên `main` ngày 28/11/2026.** Commit chứa 89 tệp thuộc VP02 và fixture VP01 dùng chung. GitHub đạt cả **5/5** job ở lượt đầu. Debug, Release và ASan/UBSan mỗi job đạt **703 bài, 4 skip, 0 lỗi**. TSan đạt **298/298**, `ipsec-lab` đạt **11/11**. Đã đối chiếu 15 SHA-256 đầu vào CP2 và 71 SHA-256 của bốn lượt QEMU. [Commit `76178a9`](https://github.com/test2012vnz/sbk_linux/commit/76178a9cf7bbc03b3994185ac04b05716f60c0e5) · [Run 46108968728](https://github.com/test2012vnz/sbk_linux/actions/runs/46108968728) · [Checkpoint xuất bản](docs/development/vp02-ipsec-integration-plan.md#19-xuất-bản-vp02-lab).

**VP02 lab đạt CP2 cục bộ ngày 27/11/2026.** R14/R17 xác minh reconnect VICI, retry IKE terminal và phục hồi crash trong cùng namespace qua supervisor. R18 ràng buộc deadline RPC `applied` với bằng chứng firewall. R13 xác nhận Manager vẫn đọc revision 5 là confirmed sau khi mất mọi ACK và agent đã hoàn tác. Debug opt-in **11/11**, Release **11/11**, TSan **4/4**. QEMU recovery, WAN DHCP, sai CA và hub offline xuất **20 PCAP**, 0 protected plaintext và 0 kernel drop. Đã đối chiếu **15 checksum đầu vào** và **71 checksum packet/log** trên worktree base `aa0244f`. [Phạm vi và evidence](docs/development/vp02-ipsec-integration-plan.md#18-phạm-vi-chốt-vp02-lab).

**VP02 R6, R15 và R16 đã triển khai và đạt hồi quy chọn lọc ngày 27/11/2026.** Xác minh route protected và rule IPv4, rút gate WAN khi binding drift và phục hồi INPUT quản trị từ baseline LAN khi journal đã hoàn tác đúng. Debug **15/15**. QEMU WAN tĩnh **6/6** PCAP và WAN DHCP **8/8**, 0 protected plaintext và 0 gói rơi tại kernel. Fixture lab đặt `charon.routing_table = 0` cùng `install_routes = no`. Một lượt WAN tĩnh gặp lỗi readback VICI ở revision 4, lượt riêng cùng input đạt tới cuối. Đã đối chiếu 11 checksum source và 42 checksum packet/log, base `aa0244f`. Worktree local. [Kết quả, giới hạn và evidence](docs/development/vp02-ipsec-integration-plan.md#triển-khai-r6-r15-và-r16).

**VP02 đã rà soát lần ba ngày 27/11/2026.** Mở R14–R18 về retry IKE cùng daemon, mất quản trị LAN sau hoàn tác, gia hạn ACL khi binding drift, phục hồi sau crash riêng net-agent và hạn RPC của receipt. Đã đối chiếu 16/16 hash source và 18/18 hash packet/log của checkpoint trước. R13 đã có bằng chứng confirm trước ACK, còn chờ quyết định contract và ca giữ ACK tới khi hoàn tác. Lượt này cập nhật tài liệu và chưa chạy hồi quy mới. [Phát hiện và kế hoạch](docs/development/vp02-ipsec-integration-plan.md#17-rà-soát-lần-ba-ngày-27112026).

**VP02 R9–R12 đã triển khai và phép kiểm R13 đã hoàn tất ngày 27/11/2026.** Clock thử lại lỗi lấy mẫu có giới hạn, gate nft dùng deadline ghi và xác minh hạn mark, agent tiếp quản guard đóng qua restart khác revision, receipt v2 kiểm cutoff của WAN tĩnh. Debug **20/20**, TSan **8/8**, fixture firewall NT03 **1/1**, hai ca thời hạn mark WSL và QEMU recovery đạt. QEMU kiểm được revision 5 mở rộng CIDR và 0 protected plaintext, 0 kernel drop trong cả năm PCAP. R13 xác nhận Manager lab lưu `confirm` trước khi agent nhận ACK. Contract confirm production vẫn mở. Evidence `build/evidence/vp02-review-followup/` và `build/evidence/vp02-4/20261127T151042Z-1170/`, base `aa0244f`. Worktree local. [Kết quả và giới hạn](docs/development/vp02-ipsec-integration-plan.md#triển-khai-r9r12-và-phép-kiểm-r13).

**VP02 đã rà soát lần hai ngày 27/11/2026.** Đã đối chiếu mã và evidence đợt A. R9–R12 mở các vấn đề về lỗi clock tạm chốt transport, TTL gate khi helper chậm, tiếp quản guard sau restart khác revision và hạn proof của receipt WAN tĩnh. R13 ghi khoảng confirm khi Manager đã ghi nhận receipt còn agent chưa nhận ACK. Đã cập nhật phạm vi R5, R6 và đề xuất thứ tự kiểm. Lượt này chỉ sửa Markdown. [Phát hiện và kế hoạch](docs/development/vp02-ipsec-integration-plan.md#16-rà-soát-lần-hai-ngày-27112026).

**VP02 đợt A R1–R4 đã duyệt và hoàn tất kiểm thử ngày 27/11/2026.** Chỉ gia hạn quyền VPN khi proof và ruleset khớp, chuẩn hóa hợp CIDR guard, kiểm WAN DHCP độc lập với VICI/XFRM và gửi `failed` sau containment khi readback v2 lỗi trước lần gửi `applied` đầu. Debug chọn lọc **38/38**, TSan participant **9/9** và QEMU DHCP **8/8**, 0 protected plaintext và 0 gói rơi tại bộ bắt. Đã đối chiếu 22 checksum archive và 12 checksum source. Evidence `build/evidence/vp02-review-a/` và `build/evidence/vp02-dhcp/20261127T133652Z-392/`, base `aa0244f`. Lượt QEMU trước ghi `clock_unavailable` trong poll ngoài apply và client không mở lại được phiên. Vấn đề này cùng R5–R8 chờ scope sau. Worktree local, chưa commit/push hay hosted CI. [Kết quả và giới hạn](docs/development/vp02-ipsec-integration-plan.md#triển-khai-đợt-a-đã-duyệt).

**VP02 xác thực và phục hồi IKE đạt 3/3 ca CP2 QEMU x86_64 ngày 27/11/2026.** WAN tĩnh và DHCP của backend Linux lab chờ CHILD/XFRM và đọc lại trước receipt. Sai CA, chứng thư hết hạn và hub offline đều trả `failed=true`, `applied=false`, 0 ESP. Sau phục hồi, cả ba ca có 2 gói ESP mỗi chiều và confirm revision 1. Sáu PCAP có 0 protected plaintext và 0 gói rơi tại bộ bắt. Lượt này thêm trace IPC vào fixture, chạy riêng ca hết hạn với 4 vCPU và base image trên filesystem Linux của WSL. Net-agent mở lại được phiên sau một lần fence trước delivery. Đã kiểm build gia tăng Debug, cú pháp shell và 33 mục SHA-256 trong ba archive. Evidence `build/evidence/vp02-auth/`, base `aa0244f`. Worktree local, chưa commit/push hay hosted CI. [Kết quả và giới hạn](docs/development/vp02-ipsec-integration-plan.md#receipt-sau-xác-thực-trong-backend-ipsec-linux-lab).

**Kết quả đối chiếu trước khi siết receipt.** Charon từ chối đúng hai ca sai CA và hết hạn. Cả hai PCAP có 0 ESP, 0 protected plaintext, 0 kernel drop, trong khi Manager vẫn báo `applied=true` theo hợp đồng local apply lúc đó. Hai guest xuất 18 tệp evidence có hash khớp. [Bằng chứng trước bản sửa](docs/development/vp02-ipsec-integration-plan.md#kết-quả-qemu-ngày-27112026).

**VP02 reboot khi apply chưa ACK đã duyệt và đạt CP2 QEMU ngày 27/11/2026.** Hai boot ID dùng cùng overlay. Boot đầu giữ receipt revision 2 khi Manager báo `applying`. Boot sau đọc lại desired 2, confirmed 1 và `applied=false`. Guard chặn probe gateway/LAN trước khi recovery tạo revision 3 và nhận receipt mới. Ba PCAP đều có 0 protected plaintext và 0 kernel drop. Build gia tăng Debug và kiểm cú pháp fixture đạt. Evidence đã kiểm hash tại `build/evidence/vp02-reboot/20261127T060705Z-891/`, base `aa0244f`. Worktree chưa commit/push hay hosted CI. Bước kế tiếp là xác thực IKE với chứng thư sai hoặc hết hạn. [Checkpoint reboot](docs/development/vp02-ipsec-integration-plan.md#13-checkpoint-reboot-khi-apply-chưa-ack).

**WAN DHCP cho IPsec đã duyệt và đạt CP2 QEMU ngày 27/11/2026.** Manager và net-agent thật qua IPC v2. QEMU x86_64 đạt **5/5** ca nhận lease, renew giữ SPI, đổi binding, apply lại cùng revision và mất lease. Năm PCAP có **0 protected plaintext, 0 kernel drop**. Hai ca thu hồi giữ quản trị LAN. Lượt đạt có một IPC fence ngoài shutdown, sau đó đăng ký và apply lại được. Debug WSL **35/35** unit và **2/2** process chọn lọc, kiểm cú pháp backend khi tắt IPsec lab đạt. Evidence `build/evidence/vp02-dhcp/20261127T054900Z-416/` và `build/evidence/vp02-dhcp/native/`, base `aa0244f`. Worktree chưa commit/push hay hosted CI. Bước kế tiếp là QEMU reboot khi apply chưa ACK. [Technical WAN DHCP](docs/development/net-agent-lab.md#vp02-wan-dhcp-cho-ipsec-trong-lab) · [Kết quả checkpoint](docs/development/vp02-ipsec-integration-plan.md#12-checkpoint-wan-dhcp-cho-ipsec).

**VP02.4 đã đạt CP2 cho recovery, IPC v2 và PCAP WAN/LAN tĩnh ngày 27/11/2026.** Manager và net-agent chạy thật trong QEMU x86_64. Revision 3 lỗi apply, Manager restart vẫn giữ confirmed 1. Recovery tạo revision 4, giữ `site.json` hiện tại, rồi apply và confirm qua phiên mới. Bốn PCAP kiểm OUTPUT/FORWARD đều có đối chứng, **0 protected plaintext** và **0 kernel drop**. WSL Debug **701/701**, Release recovery **4/4** và smoke IPC v1 **2/2**. Evidence `build/evidence/vp02-4/20261127T045222Z-859/`, base `aa0244f`. Worktree chưa commit/push hay hosted CI. [Checkpoint VP02.4](docs/development/vp02-ipsec-integration-plan.md#11-kết-quả-vp024-ngày-27112026).

**VP02.3B.2 đã duyệt và đạt CP1 cùng checkpoint QEMU ngày 27/11/2026.** Linux net-agent lab nối VICI `davici` v1.7, rtnetlink/XFRM và nftables. Guest x86_64 nhận receipt bật/tắt đúng revision, ping qua XFRM khi ACL được phép, thu hồi quyền khi mất route và vẫn chặn protected sau tắt/shutdown. AppArmor giữ nguyên, chứng thư công khai được gửi DER. WSL Debug **35/35** unit và **1/1** smoke Manager IPC v1. Fixture QEMU dùng RPC Manager giả. Evidence `build/evidence/vp02-3b2/`, base `aa0244f`. Worktree chưa commit/push hay hosted CI. [Technical backend](docs/development/net-agent-lab.md#vp023b2-backend-ipsec-linux-lab) · [Checkpoint VP02.3B.2](docs/development/vp02-ipsec-integration-plan.md#10-kết-quả-vp023b2-ngày-27112026).

**VP02.3B.1 đã duyệt và đạt CP1 WSL ngày 27/11/2026.** Net-agent nối lifecycle IPsec v2 vào executor apply và receipt với backend giả. Guard đóng trước khi ghi. Timeout, session/socket epoch cũ, sai readback và hủy chờ ACK đi qua containment và reconcile trước lần thử tiếp theo. Debug **35/35** unit net-agent, gồm **8** ca mới, và **1/1** smoke Manager IPC v1. Evidence ở `build/evidence/vp02-3b1/`, base `aa0244f`. Thay đổi ở worktree, chưa commit/push hay chạy hosted CI. [Technical lifecycle](docs/development/net-agent-lab.md#vp023b1-lifecycle-ipsec-với-backend-giả) · [Checkpoint VP02.3B.1](docs/development/vp02-ipsec-integration-plan.md#9-kết-quả-vp023b1-ngày-27112026).

**VP02.3A đã duyệt và đạt spike QEMU ngày 27/11/2026.** `list-conns` không thay đổi khi đổi IKE proposal. Unload để lại CHILD SA. Attempt tiếp tục sau timeout dù raw CLI exit 0 với body `success=no`. Restart đóng stream cũ, để lại pathname socket stale và tái sử dụng IKE ID sau load mới. VICI, XFRM và đường ping phục hồi khớp. `davici` v1.7 đạt **10/10** upstream test trong WSL, xác minh chữ ký tag còn thiếu public key signer. Evidence tại `build/evidence/vp02-vici/20261127T031519Z-428/` và `build/evidence/vp02-vici-dependency/`. Thay đổi ở worktree, chưa commit/push. [Technical spike và kế hoạch adapter](docs/development/vp02-vici-spike.md).

**VP02.2 đã duyệt và đạt CP1 WSL ngày 27/11/2026.** Manager lab lưu/mở lại network v2 có grant, revision, CAS và audit. Peer chỉ offer v1 bị chặn ở network v2, site observer vẫn nhận v1. Peer v2 nhận typed projection và gửi receipt có kiểm digest, identity, deadline. Debug **159/159** ở các nhóm validator, Owner, Manager IPC và **27/27** unit net-agent. Evidence ở `build/evidence/vp02-2/`. Thay đổi ở worktree, chưa commit/push. Mốc tiếp theo chờ duyệt VP02.3, bắt đầu spike VICI/XFRM cách ly. [Checkpoint VP02.2](docs/development/vp02-ipsec-integration-plan.md#7-kết-quả-vp022-ngày-27112026).

**VP02.1 đã duyệt và đạt CP1 WSL ngày 27/11/2026.** Loader opt-in nhận `network.json` v2, xác minh protected CIDR, binding WAN/LAN, peer, tham chiếu credential, ACL và firewall overlap. Loader mặc định của Manager giữ đường v1. Debug **64/64** ca `site_config` và **2/2** ca smoke ConfigOwner, golden v1 khớp bytes. Log, JUnit và SHA-256 ở `build/evidence/vp02-1/`. Thay đổi ở worktree, chưa commit/push. Bước tiếp theo chờ duyệt VP02.2 cho owner và IPC. [Technical validator](docs/development/site-config-validation.md#network-v2-của-vp021) · [Checkpoint VP02.1](docs/development/vp02-ipsec-integration-plan.md#6-kết-quả-vp021-ngày-27112026).

**VP01 bước 3 đã duyệt và đạt 7/7 ca packet ngày 27/11/2026.** Lab bốn nút trên QEMU/KVM x86_64 xác minh forwarding LAN hai chiều qua ESP, giữ nguyên IP nguồn LAN ở phía dịch vụ và đo 0 gói protected plaintext trên WAN trong cả 7 ca. Mất route chọn WAN default nhưng cả guard `output` và `forward` đều tăng bộ đếm drop. Thử mất hub thấy DPD thu hồi SA, chặn IKE thấy ba gói UDP/500 bị drop và reconnect truyền lại hai chiều. Đối chiếu **9/9 PCAP**, **33/33 hash đầu vào**, **51/51 hash tệp xuất**, mạng chung trong guest khớp trước/sau. Smoke mặc định với launcher mới cũng đạt. Evidence local ở `build/evidence/vp01-packet/20261126T180718Z-847/`. Các thay đổi VP01 ở worktree, chưa commit/push. [Technical và kết quả VP01](docs/development/vp01-ipsec-lab-plan.md#checkpoint-packet-ngày-27112026).

**VP01 bước 2 đã duyệt và đạt smoke ngày 27/11/2026.** Ubuntu 24.04.5 x86_64 chạy trên QEMU/KVM, kernel `6.8.0-147-generic`, strongSwan `5.9.13-2ubuntu4.24.04.5`. Hai peer tạo XFRM interface, thiết lập một IKEv2 SA và một CHILD SA, ping protected 2/2 mỗi chiều và có bộ đếm ESP trên cả hai đầu. Đã đối chiếu cleanup, chữ ký image và 33/33 SHA-256 đầu vào. Evidence local ở `build/evidence/vp01-smoke/20261126T175332Z-659/`. Launcher, fixture và tài liệu đang ở worktree, chưa commit/push. [Technical và kết quả VP01](docs/development/vp01-ipsec-lab-plan.md#kết-quả-ngày-27112026).

**NT03 đã đạt cả 4/4 job Native Linux CI ngày 26/11/2026 sau bản sửa RuntimeCore.** Debug, Release và ASan/UBSan mỗi job đạt 673 bài, 4 skip, 0 lỗi. TSan đạt 292/292 bài concurrency. Ca RuntimeCore từng thất bại đạt trên cả bốn job. `ipc-query-process` đạt trên Debug, Release và ASan/UBSan, phạm vi có chạy ca process. Lỗi IPC của run trước chưa tái hiện nên nguyên nhân còn chưa xác định. Bốn skip gồm ba bài network namespace và `ipc-toolchain-contract`. Phép kiểm namespace NT03 đủ quyền lưu tại checkpoint WSL. Log, kết quả và SHA-256 ở `build/evidence/nt03-ci-fix/ci-checkpoint.json`. [Commit sửa `31da959`](https://github.com/test2012vnz/sbk_linux/commit/31da9596f99fc5796664e84ec7b7cbc23dc08de4) · [Native Linux run 45842306401](https://github.com/test2012vnz/sbk_linux/actions/runs/45842306401).

**Sau NT03, bản sửa CI đã đạt checkpoint WSL ngày 26/11/2026.** RuntimeCore công bố lifecycle terminal, lỗi và kết quả cleanup trong một lần cập nhật diagnostics sau khi xử lý terminal view. Test IPC query giữ điều kiện `view_unavailable` và ghi JSON phản hồi khi assertion trước startup thất bại. Debug **31/31**, lặp riêng ca RuntimeCore **80/80**, ASan/UBSan **6/6** cùng một lượt IPC query non-root, TSan **5/5**. Chưa tái hiện lỗi IPC cũ trên WSL. Evidence tại `build/evidence/nt03-ci-fix/`. [Technical RuntimeCore](docs/development/runtime-lab-engine.md) · [Technical IPC query](docs/development/ipc-query-transport.md).

**NT03 đã push 21 tệp lên `main` ngày 26/11/2026.** Phạm vi gồm F0–F3, R1–R11 và O1–O3. Preflight đối chiếu 24/24 đầu vào build/test với checkpoint lần hai. Phần thử nghiệm AF_UNIX và các thay đổi ngoài phạm vi giữ ở worktree. [Commit NT03 `94709da`](https://github.com/test2012vnz/sbk_linux/commit/94709dae4f638a6e87f6077568a5ec437cbced11).

**GitHub Actions kết thúc với 2/4 job đạt trên `94709da`.** Release đạt 673 bài, 4 skip, 0 lỗi. TSan đạt 292/292 bài concurrency. Debug và ASan/UBSan mỗi job có 672 pass, 4 skip và 1 lỗi. Bốn bài skip là `net-agent-netns`, `net-agent-dhcp-netns`, `net-agent-firewall-netns` và `ipc-toolchain-contract`. Fixture NT03 chạy đủ quyền tại checkpoint WSL. Log và SHA-256 nằm ở `build/evidence/nt03-publication/ci-checkpoint.json`. [Native Linux run 45835540376](https://github.com/test2012vnz/sbk_linux/actions/runs/45835540376).

- **Debug** fail `LabRuntime.RequiredResourceFailureAfterCommitStopsRuntime`. Source RuntimeCore công bố lifecycle `failed` trước khi cùng snapshot diagnostics có `failure`. Test đọc lại diagnostics rồi dùng optional chưa kiểm có giá trị. Lượt chạy lặp WSL đạt 80/80 và chưa tái hiện thời điểm này. [Job Debug](https://github.com/test2012vnz/sbk_linux/actions/runs/45835540376/job/139963297048).
- **ASan/UBSan** fail `ipc-query-process` do assertion đầu tiên mong `error=view_unavailable` nhưng JSON thiếu trường `error`. Log CI chưa ghi JSON nên chưa xác định được loại phản hồi. Lượt đối chiếu WSL đạt 6/6. Hai đường RuntimeCore và IPC query đều ngoài diff NT03. [Job ASan/UBSan](https://github.com/test2012vnz/sbk_linux/actions/runs/45835540376/job/139963296929).

**NT03 rà soát lần hai ngày 26/11/2026 đã triển khai R7–R11 và O3.** Mất lease thu hồi quyền gửi receipt trước cleanup, ACK đến muộn giữ nguyên baseline đã thu hồi. Đã kiểm audit policy deny và DHCP bootstrap, recovery, shutdown retry và SIGTERM của supervisor. Debug **18/18**, ASan/UBSan **7/7**, TSan **7/7**, mỗi cấu hình đủ **5/5** kịch bản fixture. F2 **2/2** ca kernel chọn lọc. O3 giảm khoảng **41%** lượt cấp phát mỗi decode trên hai mẫu. Checkpoint dùng baseline `f07ae63`, evidence tại `build/evidence/nt03-review2/`. [Kế hoạch đã duyệt](docs/development/nt03-firewall-lab-plan.md#13-rà-soát-lần-hai-trước-khi-xuất-bản) · [Checkpoint lần hai](docs/development/nt03-firewall-lab-plan.md#14-checkpoint-sau-rà-soát-lần-hai).

**Rà soát NT03 trước xuất bản ngày 26/11/2026.** Đã duyệt và triển khai R1–R6, O1–O2. Lease rút ngắn trong reapply và lỗi đọc tạm thời đóng gate, sau đó NAT tự phục hồi khi xác minh đạt. Backend kiểm readback trước khi ghi, đóng gate trước khi hoàn tác và dùng ngân sách shutdown 2,5 giây khi bật firewall lab. Fixture kiểm bộ đếm drop và thu hồi process group sau timeout. Đo WSL giảm mở `ip_forward` từ 4 xuống 2 lần mỗi refresh và giảm một lần đọc ruleset cho apply, apply lại và rollback. Evidence lịch sử tại `build/evidence/nt03-review/`. [Checkpoint sau rà soát](docs/development/nt03-firewall-lab-plan.md#12-checkpoint-sau-rà-soát) · [Technical net-agent](docs/development/net-agent-lab.md#nt03-f2-nftables-lab-và-hoàn-tác).

Checkpoint WSL sau rà soát đạt Debug CP1 **31/31**, lượt Debug cuối **3/3** packet và **4/4** kernel chọn lọc, ASan/UBSan **7/7**, TSan **7/7**. Hai nhóm sanitizer đều chạy đủ ba kịch bản packet. [Phạm vi kiểm và số đo](docs/development/nt03-firewall-lab-plan.md#12-checkpoint-sau-rà-soát).

**NT02 đã chốt phạm vi Linux native/lab ngày 26/11/2026.** `main` nhận N1–N3 cùng R1–R9 và O1–O3. Phạm vi đã kiểm gồm WAN/LAN theo inventory, IPv4 tĩnh, DHCP/DNS, rollback và phục hồi trong namespace. Thử nghiệm AF_UNIX và các thay đổi UI giữ ở worktree. [Commit mã nguồn `552c6a3`](https://github.com/test2012vnz/sbk_linux/commit/552c6a337584cce1efa9c7d9e8da4630199b1760).

**GitHub Actions đạt 4/4 job trên `552c6a3`.** Debug, Release và ASan/UBSan mỗi job có 662 bài đạt, 3 bài bỏ qua, 0 lỗi. TSan đạt 292/292 bài nhóm `concurrency`. Ba bài được runner GCC bỏ qua là `net-agent-netns`, `net-agent-dhcp-netns` và `ipc-toolchain-contract`. Hai bài mạng cần quyền tạo namespace đã đạt ở checkpoint WSL. Kết quả từng job, log và SHA-256 lưu ở `build/evidence/nt02-publication/ci-checkpoint.json` và thư mục cùng cấp. [Native Linux CI run `45786329462`](https://github.com/test2012vnz/sbk_linux/actions/runs/45786329462).

**NT03 F3 đã duyệt và chốt CP2 Linux native/lab ngày 26/11/2026.** Ba kịch bản packet static/revoke, rollback/restart và DHCP renew/loss đều đạt trên bốn cấu hình. Debug đầy đủ **677/677**, Release **13/13**, ASan/UBSan **13/13**, TSan **8/8** ở các nhóm chọn lọc. Lượt nonroot trả 77. Evidence tại `build/evidence/nt03-f3/` gồm JUnit, logs, checksum và 20 PCAP của Debug. Checkpoint này dùng snapshot F0–F3 trước khi xuất bản trên baseline NT02 `552c6a3` và CI NT02 `45786329462`. Preflight trước rà soát xác nhận baseline Git `f07ae63` khớp remote và 24/24 đầu vào build/test khớp snapshot F3. QEMU, board/HIL, suspend và IPsec thật có checkpoint riêng. [Checkpoint F3](docs/development/nt03-firewall-lab-plan.md#9-checkpoint-f3-trên-wsl) · [Technical F3](docs/development/net-agent-lab.md#nt03-f3-ma-trận-packet-lanwan) · [Phạm vi xuất bản](docs/development/nt03-firewall-lab-plan.md#10-phạm-vi-xuất-bản-nt03).

**NT03 F2 đã duyệt và đạt CP1 WSL ngày 26/11/2026.** Net-agent lab áp nftables theo topology, kiểm kernel trước receipt và đóng gate trước rollback. Debug **29/29**, nftables lab **11/11**, DHCP có firewall **3/3**. Kiểm được helper timeout, mất tiến trình, drift ruleset/sysctl và phục hồi policy cũ bằng mark mới. Evidence tại `build/evidence/nt03-f2/`. Đã thêm quy tắc ưu tiên `apply_patch` vào `AGENTS.md`. [Checkpoint F2](docs/development/nt03-firewall-lab-plan.md#8-checkpoint-f2-trên-wsl) · [Technical F2](docs/development/net-agent-lab.md#nt03-f2-nftables-lab-và-hoàn-tác).

**NT03 F0–F1 đã duyệt và hoàn thành checkpoint WSL ngày 26/11/2026.** F0 xác minh batch nftables, JSON readback, NAT, chặn đích protected, thu hồi luồng và timeout trong kernel bằng namespace lab. F1 triển khai parser JSON và compiler theo ID cổng. Debug CP1 **28/28 trong 8,31 giây** gồm 11 ca mới và nhóm net-agent liên quan. Evidence tại `build/evidence/nt03-f0/` và `build/evidence/nt03-f1/`. [Kế hoạch và checkpoint](docs/development/nt03-firewall-lab-plan.md) · [Technical F1](docs/development/net-agent-lab.md#nt03-f1-policy-firewall-v1-cho-lab).

**Rà soát lần hai NT02 đã hoàn tất R7–R9 và O3 trên WSL.** WAN tự mất IP sớm vẫn dọn được và apply lại. Rollback theo lease 240→120 giây giữ DHCP với lifetime kernel 119 giây tại lần kiểm. Lease mất trước receipt bị fence và rollback. Tối ưu timer cho một callback đúng hạn khi chờ cleanup. Debug **20/20**, ASan/UBSan **9/9 + 5/5 DHCP**, TSan **7/7 + 5/5 DHCP**, Release **3/3**, lease thật **1/1**. [Kết quả và giới hạn](docs/development/nt02-post-cp2-review-2.md#checkpoint-sau-sửa-trên-wsl). Evidence ở `build/evidence/nt02-post-cp2-review-2/`.

**Rà soát NT02 sau CP2 đã hoàn tất R1–R6 và O1–O2.** Dừng agent rồi apply lại trong cùng namespace đạt. Agent nhận cùng IP với lease 240→120 giây và giảm lifetime trong kernel. Đã kiểm terminal ACK hợp lệ sau cửa sổ local, rollback/cleanup khi Manager offline và báo timeout khi child chưa reap. Bản cuối đạt **6/6** ca trọng tâm ở từng biến thể Debug, ASan/UBSan, TSan và Release, thêm **1/1** restart Manager trên Debug. Ca lease thật đạt **1/1**. O1 đo **12 snapshot** ở apply hai cổng và **2** ở reapply. O2 có **0 callback maintenance** trong 100 ms idle không có việc. [Technical, giới hạn và kết quả theo lượt](docs/development/nt02-post-cp2-review.md#kết-quả-triển-khai-và-kiểm-thử). Log và checksums tại `build/evidence/nt02-post-cp2-review/`.

**NT02 N3.0–N3.3 đã được duyệt và đạt CP2 native WSL ngày 26/11/2026. NT02 hoàn thành phạm vi lab.** WAN nhận DHCPv4, default route và DNS lab, xác minh kernel/file trước receipt, renew theo revision và thu hồi WAN nếu lease mất hiệu lực. LAN giữ theo cấu hình. Debug **17/17** qua lượt chính và chạy lại nhóm DHCP, thêm **1/1** DNS riêng. ASan/UBSan **6/6**, TSan **5/5**, Release smoke **2/2**, expiry thật **1/1**. Công cụ xác minh bằng SHA-256, fixture xác nhận mạng và resolver bên ngoài giữ nguyên. [Technical và kết quả N3](docs/development/net-agent-lab.md#checkpoint-n3-trên-wsl). Evidence ở `build/evidence/nt02-n3/`.

**NT02 N2.1–N2.3 đã được duyệt và đạt CP2 native WSL ngày 26/11/2026.** Net-agent resolve `match.name` từ hardware profile, quản lý IPv4 tĩnh và default route WAN trên veth của namespace lab, xác minh kernel trước receipt và hoàn tác khi lỗi hoặc khi mất phiên Manager. Debug **13/13**, ASan/UBSan **11/11**, TSan **5/5**, Release smoke **2/2**. Nhóm namespace chứa **9 kịch bản** và xác nhận snapshot mạng ngoài namespace giữ nguyên. Non-root trả mã skip 77. [Technical và kết quả N2](docs/development/net-agent-lab.md#checkpoint-n2-trên-wsl). Log và checksum tại `build/evidence/nt02-n2/`.

**NT02 N1.1–N1.3 đã được duyệt và hoàn thành CP2 native WSL ngày 26/11/2026.** Planner ghép theo ID Ethernet, participant giữ một apply, worker kiểm lease/deadline và đọc lại trước receipt cuối. Manager ↔ net-agent dùng ZeroMQ + CURVE theo PL06. Debug **10/10**, ASan/UBSan **10/10**, TSan **4/4**, non-root **3/3** kịch bản process. [Technical và bằng chứng](docs/development/net-agent-lab.md).

**Thử nghiệm IPC một board ngày 26/11/2026 đã qua CP1 trên WSL.** Người dùng đã duyệt thử Manager ↔ net-agent bằng `AF_UNIX` + `SO_PEERCRED` trước NT02. Target opt-in `sbk-edge-manager-unix-spike` dùng adapter, file store và Protobuf v1 hiện có. Debug **3/3** và ASan/UBSan **3/3**, kiểm UID riêng, apply/receipt đúng revision, restart mỗi tiến trình và slow reader. Log cục bộ ở `build/evidence/manager-unix-ipc-spike/`. [Thiết kế và kết quả](docs/development/manager-unix-ipc-spike.md). Thay đổi ở worktree, chưa commit hoặc push. Các hành vi production và tương thích OTA chưa được kiểm.

**PL06 đã chốt Linux native/lab ngày 26/11/2026.** [Run 45758444875](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875) đạt cả bốn job trên [commit sửa `cd7133c`](https://github.com/test2012vnz/sbk_linux/commit/cd7133c0576cfd5f615793a638441c9d95b6241d). Debug, Release và ASan/UBSan mỗi job có 645 pass, một skip tùy chọn, 0 lỗi. TSan 292/292. Debug đạt sau khi chạy lại riêng job trên cùng commit. [Báo cáo publication](docs/releases/pl06-github.md) ghi log và giới hạn.

**Bản sửa build ASan/UBSan đã qua CP1.** [Run chẩn đoán 45749486081](https://github.com/test2012vnz/sbk_linux/actions/runs/45749486081) tái hiện đúng 43 lỗi và định vị Salsa20 AVX-512 của libsodium khi ZeroMQ tạo CURVE HELLO. [Run xác minh 45756348110](https://github.com/test2012vnz/sbk_linux/actions/runs/45756348110) trên `c2a5525` đạt 49/49 ca IPC và kiểm archive trên runner có AVX-512F. [Bản sửa và kết quả kiểm](docs/development/pl06-asan-ci-plan.md). NT02 giữ ở giai đoạn thiết kế.

**Rà soát lần ba PL06 ngày 26/11/2026 đã hoàn thành CP2 native.** Người dùng duyệt R17–R19/O6–O7. Cleanup reset sync lại các parent trước checkpoint, journal desired được chặn trong reset fence và retry trực tiếp công bố cùng phase với timer. O6 giảm đọc manifest đối với active được xác minh từ hai xuống một. O7 ghi trực tiếp byte canonical của reset codec. [Mục 11 kế hoạch PL06](docs/development/pl06-file-config-plan.md#11-rà-soát-lần-ba-trước-khi-chốt-pl06) ghi technical, hồi quy và số đếm.

Debug CP0 **11/11**, Debug CP2 **206/206** trong 27,47 s, golden descriptor Runtime **1/1**, ASan/UBSan **17/17**, TSan **30/30**. Cả hai descriptor IPC khớp. Từ 207 input đã kiểm, 202 nguyên hash và 5 đổi trong phạm vi. Log, JUnit và SHA-256 ở `build/evidence/pl06-review3/`. Mốc kiểm thử native diễn ra trước publication, trên worktree có baseline `131ea02`. Power-cut eMMC, QEMU và board/HIL cần kiểm ở mốc tích hợp.

**Rà soát lần hai PL06 ngày 26/11/2026 đã hoàn thành CP2 native.** Người dùng duyệt R9–R16/O4–O5. Đã triển khai guard ngay trước ranh giới ghi reset/confirm, thông báo kết thúc quiesce sau reconcile, xử lý claim apply, xác minh reset/retention và hai lỗi IPC. Giữ O4–O5 sau phép đo SHA-256 và lượt đọc manifest. [Mục 10 kế hoạch PL06](docs/development/pl06-file-config-plan.md#10-rà-soát-lần-hai-sau-checkpoint-native) ghi kỹ thuật theo component, tương thích và kết quả đo.

Debug CP0 **10/10**, CP2 theo nhóm **197/197**, Runtime codec/golden **16/16**, ASan/UBSan **21/21**, TSan **48/48**. Kiểm lại ca chịu ảnh hưởng trên bản cuối đạt Debug **69/69**, ASan/UBSan **6/6**, TSan **27/27**. Snapshot 207 input gồm 192 nguyên hash và 15 đổi đúng phạm vi. Log, JUnit, phép đo và source SHA-256 ở `build/evidence/pl06-review2/`. HEAD `131ea02`, PL06 local trước publication. Sau publication mới lập phạm vi tích hợp real net-agent. Evidence hiện tại là native WSL, còn QEMU/board/HIL và thiết bị/purge thật thuộc bước tích hợp.

**Rà soát toàn PL06 ngày 26/11/2026 đã hoàn thành CP2 native.** Người dùng duyệt R1–R8/O1–O3. Đã sửa reset fence và verify sau purge, kết quả reset lịch sử, deadline apply, parse JSON, thu hồi phiên IPC, retry staging và freshness. Giữ ba tối ưu sau phép đo native và kiểm byte. [Mục 9 kế hoạch PL06](docs/development/pl06-file-config-plan.md#9-rà-soát-sau-d4-và-kế-hoạch-sửa-đề-xuất) ghi scope, technical theo component, phương pháp đo và kết quả.

Debug CP0 **16/16**, một lượt toàn suite CP2 **628/628** trong 126,34 s. Release chọn lọc **23/23**, ASan/UBSan **27/27**, TSan **24/24**. Hai descriptor Runtime/Manager khớp golden. Snapshot so D4 có 207 input, gồm 184 nguyên hash, 22 cập nhật đúng phạm vi và một header nội bộ mới. Log, JUnit và SHA-256 tại `build/evidence/pl06-review/`. HEAD `131ea02`, PL06 local, chưa commit/push hoặc hosted CI. Bước tiếp theo là chốt publication PL06, rồi mới lập phạm vi real net-agent. QEMU/board/HIL, GPIO giữ 10 giây, purge service thật và IPsec thực tế còn ở mốc tích hợp.

**PL06.5 source D1–D4 đã được người dùng “duyệt tất cả” ngày 26/11/2026.** [Technical Manager config IPC](docs/development/manager-config-ipc.md) và [báo cáo native](docs/releases/pl06.5-manager-config-native.md) ghi wire riêng, broker/context/ledger dùng chung, quyền theo role, ConfigOwner bridge, delivery/receipt và observer freshness. Process lab có save file, apply/receipt và restart Manager. Runtime đọc site summary, net-agent model nhận network config, còn các thao tác NIC/route/firewall/IPsec và điều khiển thiết bị thuộc bước tích hợp sau.

PL06.5 đã chạy một lượt Debug CP2 **608/608**. Snapshot triển khai kiểm lại **72/72** IPC, dùng lại 536 bài ngoài phạm vi, Release và ASan/UBSan 9/9 component rồi 4/4 ở lượt kiểm cuối, TSan 2/2 và process Release nonroot đạt. Runtime query với binary G0.3.5 đạt hai chiều. Snapshot 204 input và evidence gốc lưu ở `build/evidence/pl06.5-manager-config/`.

Người dùng duyệt kiểm chốt D4. Các test bổ sung kiểm thay owner với IPC giữ nguyên, restart IPC với owner giữ nguyên, factory reset đổi epoch, hàng đợi Manager và tải ở trần wire hai family cùng process. Debug **14/14** nhóm Manager, dùng lại 599 mục CP2 ngoài nhóm. ASan/UBSan và TSan mỗi cấu hình có bốn test đạt từ lượt đầu và test reset đạt trên fixture cuối. Snapshot 206 input, chỉ thay đổi target kiểm thử và hai file test mới, evidence tại `build/evidence/pl06.5-d4-close/`. PL06 đang ở worktree local. [Báo cáo chốt D4](docs/releases/pl06.5-manager-config-native.md).

CP0 thiết kế PL06.5 là mốc lịch sử trước khi duyệt source. Khi đó 8 Markdown/240 local link hợp lệ, source C183 input, 3 checkout metadata và artifact PL06.4 nguyên hash. Record tại `build/evidence/pl06.5-manager-config-design/review.json`.

**PL06.4 C1–C3 mục2–6 đã được người dùng “duyệt” và hoàn thành CP2 native ngày25/11/2026.** [Technical](docs/development/factory-reset.md)/[report](docs/releases/pl06.4-factory-reset-native.md): một factory_reset API trên worker cũ, trusted catalog/defaults/authority/maintenance, reset envelope/floor3/epoch/all-binding purge và recovery. Full Debug599/599 trước publication fix; source cuối Debug owner56+2 process group đạt, dùng lại541 case ngoài boundary không đổi. Release/ASan owner56/storage90, TSan56, process owner3/storage5/reset4 và nonroot UID/GID65534 groups rỗng owner56/storage90 +owner3/storage5/reset5 (thêm cohort B) đạt. Không full Release/ASan/TSan matrix, không còn test chạy dở; chưa real service purge/GPIO10s/boot A/B/CI/QEMU/board/HIL/production.

Snapshot C183 input SHA177bfdfee9a1f9e61fe3da2afb7f286c160e80b462203e989c46b5d466f8ad82; ZIP SHA6dc7875f99d2a754e3c983a6e5bbb522a88a142d55df6e30b15648de2141faee, manifest SHA30466337d3f6c942f4f8a0415e9ced6f1e0e330ea9cfaeaf218870c436679475 tại build/evidence/pl06.4-factory-reset/. 159/169 input B nguyên byte,10 đổi đúng scope+14 mới;3 checkout metadata,26 artifact/72 log-record. Ba UI giữ hash B; web_ui/mockup/README.md đổi ngoài scope, giữ nguyên/exclude và ghi hash current. B source archive/manifest giữ lịch sử; build binaries được rebuild cho C, hai B probes giữ frozen riêng. HEAD131ea02, chưa commit/push PL06.

Review trong scope sửa recovery binding-temp (storage89/90→regression1/1→90/90), receipt manager/attempt nonce, status lần reset hai và publication trước complete handle (ASan55/56→focused→56/56 trên source cuối). Auto-review từng hết usage, lệnh chưa chạy; sau user tiếp tục đã chạy lại đúng escalation, không bypass. Reuse541 case Debug và storage90/process5 sau owner-only fix; không rerun full matrix. Giới hạn/fault/cohort/command thực theo report.

Handoff CP2 C: 15 Markdown/305 local link hợp lệ, diff không lỗi whitespace mới. Verify183 source+3 checkout metadata,26 artifact/72 log-record,186 ZIP entry đều khớp hash. Evidence build/evidence/pl06.4-factory-reset/handoff.json giữ docs/hash/reuse và UI exclusions; docs/user manual xuất hiện ngoài scope trong khi làm, giữ nguyên và không đưa vào reset snapshot. Không source thay đổi sau publication fix cuối; không build/CTest sau Markdown. Không còn test chạy dở; PL06.5 contract/plan là bước sau.

**PL06.4 CP0 thiết kế là mốc lịch sử trước duyệt source.** [Contract](docs/architecture/factory-reset-contract.md)/[plan](docs/development/pl06.4-factory-reset-plan.md) chốt classification/owner, intent/epoch/floor3/participants/bindings/recovery; khi đó chỉ Markdown, source chưa mở. Sau đó source trọn C1–C3 được duyệt và hoàn thành như trên. Evidence thiết kế giữ riêng, không ghi lại thành reset test pass.

CP0 PL06.4: kiểm 8 Markdown/232 local link hợp lệ, diff không lỗi whitespace mới. 169 source input B, 2 checkout LF metadata, 17 artifact/49 log-record, source archive và 4 UI giữ nguyên hash. Evidence build/evidence/pl06.4-factory-reset-design/review.json ghi scope/design review/checksums. Không build/CTest hoặc migration/reset store, không commit/push; các mốc C1–C3 chỉ là kế hoạch, F12/F13 reset chưa chạy.

**PL06.3B đã được người dùng “duyệt” và hoàn thành CP2 native ngày 25/11/2026.** [Plan B1–B3 mục 2–7](docs/development/pl06.3b-config-owner-plan.md), [technical owner](docs/development/config-owner.md)/[storage](docs/development/file-config-store.md) và [report](docs/releases/pl06.3b-config-owner-native.md): audited metadata 2/explicit upgrade +retention/operation-info, bounded worker/authority/pools, session/receipt/confirmation model. **Full Debug 544/544**, 143,55 s, không skip/fail; Release/ASan **35 owner +57 storage**, TSan **35 owner**, process **3 owner +5 storage** và Release UID/GID65534/groups rỗng cùng counts đạt. Không còn test đang chạy dở; không full Release/ASan/TSan matrix hoặc CI/QEMU/board/HIL mới.

Snapshot B **169 input** SHA 379747a88f97e026f5b0790d305294bbec604d529de9388ac25404ad040f59d6; source ZIP SHA 0109d92e1242084cb4b9ff39fb8bc9853d82604a70a5077fa2694b02e8aa18e8, manifest SHA bcd7ee8676da6fee58e23b0957ae7e7131b8d6d5bc070e0f14d7d1f1cf8fd020. Evidence build/evidence/pl06.3b-config-owner/: 17 artifact/49 log-record, hai checkout LF metadata giữ riêng; 147/154 input A nguyên byte, 7 đổi đúng scope +15 mới. Dependency/preset/CI/hardware/A loader/Runtime/IPC và bốn UI không đổi. Sau guard revision cuối chỉ rerun owner/apply +owner process; dùng lại storage vì source/flags không đổi. Markdown chốt sau tests, không build/CTest lại. HEAD vẫn 131ea02, chưa commit/push PL06. Apply là test receipt model; chưa daemon/field applier/production.

Handoff CP2 B: kiểm 16 Markdown/294 local link hợp lệ, diff không lỗi, không có whitespace source mới. Đối chiếu lại 169 input, 2 checkout metadata, 17 artifact, 49 log-record, 171 ZIP entry và 4 UI đều khớp hash. Record build/evidence/pl06.3b-config-owner/handoff.json lưu checksum docs và verification; không build/CTest lại sau Markdown. Bước sau là thiết kế chi tiết reset PL06.4, source cần kế hoạch/duyệt riêng.

CP0 addendum B **trước duyệt source**: 9 Markdown/230 local link hợp lệ; tại checkpoint đó 154 input A, bốn artifact/23 record, checkout LF metadata và bốn UI nguyên hash, không build/CTest hoặc upgrade store. Evidence `build/evidence/pl06.3b-config-owner-design/review.json` là lịch sử thiết kế; source/checkpoint mới ở `build/evidence/pl06.3b-config-owner/`. Sau đó đã duyệt trọn B1–B3, không cần duyệt lại từng pha/file.

**PL06.3A đã được người dùng “duyệt” và hoàn thành CP2 native ngày 25/11/2026.** [Technical](docs/development/site-config-validation.md)/[report](docs/releases/pl06.3a-site-config-native.md) mô tả hai schema site/network, typed immutable bundle, trusted hardware digest, port binding/IPv4/topology và bounded parse/normalization/redaction. CP1 Debug/Release/ASan validator **53/53**, hardware-loader **54/54**, ProfileHash **5/5** đạt; **full Debug 494/494**, không skip/fail, **140,14 s**. Không full Release/ASan hoặc TSan mới. Không thêm dependency/worker hoặc sửa hardware loader/Runtime/IPC, không triển khai owner/apply/reset/board.

Snapshot lịch sử A: source 154 input SHA 93b8c832d49b024dcf6d6b059e9d712c7237e18c83b6d175750e706f5fde3661, archive SHA 81bb453a9a6e007e5c2166cd773fdae435470be2ea619b57eb44a5f974568930; 140 input PL06.2 nguyên byte, hai CMake đổi, 12 mới. Evidence build/evidence/pl06.3a-site-config/ giữ riêng. B được duyệt/triển khai sau đó và có snapshot mới ở trên; HEAD vẫn 131ea02, chưa commit/push/CI PL06 mới.

Manifest lịch sử A SHA 8fd29c94edf0db3e5c08ed5fcfb8204038a3e8fec487aada6bb57c78a33a9f62, 4 artifact/23 log-record. Handoff A kiểm 11 Markdown/245 local link và source/archive/artifact/UI tại thời điểm đó. Không build/CTest lại vì Markdown; các executable trong build directory được rebuild cho B sau đó, source archive A vẫn giữ lịch sử.

Rà soát cuối thêm riêng `.gitattributes` trong fixture site để golden luôn checkout LF khi Windows Git có autocrlf; kiểm bằng `git check-attr`. Metadata được hash trong handoff record; 154 input/bytes đã test, manifest/artifact/record cũ không đổi, dùng lại native results và không rerun suite.

CP0 thiết kế PL06.3 **trước duyệt A**: 8 Markdown/197 local link hợp lệ, hai ví dụ JSON parse được, diff không lỗi whitespace mới; giữ bốn Markdown hard line-break có sẵn. Tại checkpoint đó 142 source input vẫn khớp PL06.2 và bốn file UI nguyên byte; không build/CTest hoặc publication mới. Evidence `build/evidence/pl06.3-design/review.json` là kiểm tài liệu ban đầu; source A/test mới ghi riêng ở trên.

**PL06.2 đã được duyệt và hoàn thành CP2 native**, kiểm thử 24/11, bàn giao 25/11/2026. [Technical](docs/development/file-config-store.md)/[báo cáo](docs/releases/pl06.2-file-config-native.md): FileConfigStore + Linux DurableFiles, generation/manifest/binding/CAS, durable commit/indeterminate/reconcile, journal và pins/GC. Full Debug **441/441**, Release và ASan/UBSan component **55/55**, không skip; nonroot UID/GID65534/groups rỗng **43 storage +11 Linux C++** cùng 3 process scenario đạt; foreign UID bị từ chối, owner vẫn đọc được. Không chạy full Release/ASan hoặc TSan mới, không có queue/thread mới. Chưa Manager/business-schema admission, factory reset hoặc IPC write.

Source 142 input SHA `cd16f628a08b5d5b25780d8fe3e9d232fffdc704ae43e30cf2a955a1b9369383`; manifest SHA `6d9238c3ca35ba2e4da4cd4a5a7cf468e15bb1a646c4c88b46bc8570b1f3c1ee`, archive source, 10 artifact/18 record tại `build/evidence/pl06.2-file-config-store/`. G0.3 cũ chỉ ba CMake đổi, 128 input cũ giữ nguyên; schema/pin/flags và Runtime/IPC/hardware-loader source không đổi. Bước đối chiếu build từng bị auto-review hết usage, sau người dùng tiếp tục đã chạy đúng bước thành công; không bypass hoặc rerun matrix. HEAD vẫn 131ea02, chưa commit/push/CI PL06 mới hoặc target/production.

**PL06.1 thiết kế đã được duyệt và hoàn thành ngày 24/11/2026** sau G0.3 publication: [contract file config](docs/architecture/file-config-contract.md) và [kế hoạch source](docs/development/pl06-file-config-plan.md). Tại checkpoint đó chỉ Markdown; JSON là nguồn config, Manager là owner; contract gồm cả phần owner/apply/reset/OTA chưa triển khai. Sau đó PL06.2 mục 4 được duyệt riêng và hoàn thành như trên; PL06.3–5 còn scope sau.

CP0 PL06.1: 6 Markdown/160 local link hợp lệ, diff không lỗi, 131 source input vẫn khớp CP3 và bốn file UI ngoài scope không đổi. Evidence `build/evidence/pl06.1-file-config-design/review.json`; HEAD vẫn 131ea02, chưa commit/push tài liệu PL06.1. Đây là review tài liệu, không là kết quả scenario F01–F14 hoặc test source.

G0.2 library/native/lab đã hoàn thành cùng review R1–R4, S1–S4 và T1–T8. Linux host/WSL2 dùng C++20/CMake, public include `sbk_edge/`, namespace `sbk::edge`; firmware đa board lấy inventory từ hardware profile. CLI có validation và run-lab/duration/SIGINT/SIGTERM. Production configure vẫn bị chặn vì thiếu real backend/bootstrap.

CP3 G0.2 lịch sử: Debug/Release/ASan 280/280 mỗi preset; TSan Clang 19 159/159; Release UID/GID 65534 pass 277 C++ test, 13 validation, 16 process case và ba profile lab. [Nghiệm thu T1–T8](docs/releases/g0.2-third-review-native.md) giữ source/artifact/evidence; CP3 mới nhất là G0.3 bên dưới.

G0.3.1/A/B đã duyệt/hoàn thành. **G0.3.3 đã hoàn thành CP2 native** theo [scope cụ thể](docs/development/g0.3.3-query-transport-plan.md) và [báo cáo](docs/releases/g0.3.3-query-native.md). ROUTER/DEALER, ZAP/User-Id/role, endpoint lock/ACL, trusted clock/session/deadline, byte ledger và composition lab riêng đã có; [technical query](docs/development/ipc-query-transport.md) phản ánh code. Mốc G0.3.3: full Debug 339/339 trước review cuối; bản cuối 20/20 query cases pass Debug/ASan/UBSan/TSan và Release UID 65534, cùng multi-process. Inventory lúc đó 341 không là claim full 341/341 mới; dùng lại 320 case ngoài component không đổi. PUB/subscription đã thêm tiếp ở G0.3.4 bên dưới; OTA chưa triển khai.

**G0.3.4 đã hoàn thành CP2 native** theo [scope](docs/development/g0.3.4-status-subscription-plan.md), [technical status](docs/development/ipc-status-subscription.md) và [báo cáo](docs/releases/g0.3.4-status-native.md). PUB chung cache/cursor, hai listener chung lock/closure trước ZAP, status-domain role gate; SUB/DEALER một owner, bootstrap/resync hữu hạn và immutable current kiểm clock/age. RPC còn sống không che PUB silence; quota encoded atomic dùng chung process. CP2 full Debug 372/373 rồi sửa một assertion harness query và tăng kiểm monitor PUB auth, focused cuối 2/2 đạt; dùng lại 371 case không đổi, không nhận một lượt full 373/373 mới. Status 31 và query 20 có coverage ASan/UBSan/TSan/Release UID 65534 từ component + focused cuối. Process integration và query hai chiều artifact G0.3.3/G0.3.4 đạt. Build `build/g034-asan`, `build/g034-tsan`, `build/g034-release` dùng cache persistent `/var/tmp/sbk-edge-linux-g034/`; không sửa preset/CI/pin/wire hoặc Runtime core.

**G0.3 đã chốt CP3 native/lab ngày 24/11/2026**, sau [R1–R6/O1–O2 đã “duyệt tất cả”](docs/development/g0.3.5-preclose-review.md). [Báo cáo cuối](docs/releases/g0.3-native.md): Debug coverage 386 qua CP1/focused/remainder (không là lượt full sạch mới), Release và ASan/UBSan full **386/386**, TSan **220/220**. Nonroot 23 query +38 status, hai process integration, G0.3.3↔G0.3.5 query cohort/foreign UID negative và Z01–Z08 đạt. Source 131 input SHA `ccaca1f3849b6dc3e441d79dda562d47d38b444faf7a53ed3507d130afd3b39e`; manifest SHA `325749dfc9becb3df9b8e4e22518f0e405aa9ec4ba796e801574c1a51ceb9460`, source ZIP và frozen Release lab giữ riêng. Gián đoạn usage đã được khắc phục; không còn test chạy dở. Sau đó đã commit/push a725eb3 và hosted CI success như mục Git bên dưới; target/production chưa được nghiệm thu.

CP0 ban đầu có evidence `build/evidence/g0.3-step1/contract-review.json`; review ở `build/evidence/g0.3-contract-review2/`. Đã đọc hai image mẫu TL536: Linux 5.10.198 standard/RT97, TIME_NS=y/NAMESPACES=y, chưa là target cuối. B kiểm pure validators; G0.3.3–4 bổ sung OS/socket/session/auth/deadline/pressure theo report riêng. Standalone Z01–Z08 ở A đã chạy riêng. Source/docs A/B/G0.3.3–4 và thiết kế mới chưa commit/push; HEAD vẫn f262b8e.

Review docs trước source ngày 24/11/2026 kiểm 9 Markdown và 73 source hash khớp, record ở `build/evidence/g0.3-contract-review2/review-verification.json`. Sau đó người dùng “duyệt” A: thêm root lock hai pin, standalone target và harness. CP1 cuối 1/1 CTest group Z01–Z08 pass 3,38 s, chạy riêng UID/GID 65534 đạt 3,281 s; mỗi lượt reap 41 child, FD cuối bằng baseline. Raw missing/unbind ZAP cho key lạ nhận nonce; controller chờ listener CLOSED rồi đóng REP đạt. Root configure/graph pass, 72 input G0.2 giữ nguyên và lock entry cũ giữ nguyên; không chạy lại full matrix. Evidence `build/evidence/g0.3.2a-zap-spike/`.

Lượt thiết kế mở rộng/OTA trước B chỉ CP0 Markdown; evidence `build/evidence/g0.3-service-evolution/review-verification.json`. Sau đó người dùng duyệt B: pin Protobuf 36.2/C++ 7.36.2, Abseil 20250512.1, cppzmq 4.11.0; tạo schema/codec và tests. CP1 cuối Debug 38 C++ + descriptor + variant smoke =40/40 CTest (26,69 s), generator gate 3/3 đạt riêng (14,25 s). ASan/UBSan codec 38/38, 1,429 s wall; regression mixed-ASan Protobuf ABI đã sửa. GCC upstream dependency dùng ASan vì constexpr UBSan issue; project/generated giữ cả hai, không claim upstream UBSan. Evidence `build/evidence/g0.3.2b-codec/`; không full matrix/CI/QEMU/board mới.

## Các bước đã làm

| Mốc | Kết quả | Nơi lưu chi tiết |
| --- | --- | --- |
| Khảo sát và kế hoạch | Kế thừa Aster ESP32, đa board; thiết kế WAN/LAN, IPsec, northbound Modbus/IEC104 và OTA; chọn công nghệ lõi | Kế hoạch tổng mục 3–19 và `docs/architecture/` |
| Tên và cấu trúc | Chốt sbk-edge-linux, cây repository, public include sbk_edge và rule duyệt trước chỉnh source | `docs/development/repository-layout.md`, `AGENTS.md` |
| G0.1 | CMake/native dependency, hardware schema/loader/validator, fixture đa inventory và CLI validation | `docs/releases/g0.1-native.md`, `g0.1-rename.md`, `include-layout.md` |
| G0.2 bước 1–4 | Resource contract, mock resolver/catalog/lease, profile hash/epoch, immutable registry/status/store và revision | `docs/development/hardware-registry.md`, `mock-resource-backend.md` |
| G0.2 bước 5, P1 | Worker/queue/probe/heartbeat, lifecycle và cleanup; tách RuntimeCore khỏi concrete backend, gate production | `docs/development/runtime-lab-engine.md`, `runtime-core-variants.md` |
| P2 | Runtime lab CLI, JSONL, duration, signal bridge, bounded stdout và process integration; sửa shutdown race đã duyệt | `docs/releases/p2-runtime-cli-native.md` |
| Review R1–R4 | Descriptor-pinned input chống FIFO race, canonical selector, hash failure đúng internal error, giảm copy/allocation | Source 603bb32; `docs/releases/g0.2-github.md`, hosted Debug/Release 227/227 tại mốc đó |
| Review S1–S4 | Giữ runtime fault khi output/stop chồng nhau, bảo toàn genuine probe fault, chặn interface sai, lifecycle getter và collect theo key | `docs/releases/g0.2-second-review-native.md`, 252/252 local ba preset |
| Review T1–T8 | Stdout mọi mode, đúng fatal resolution, startup fault trước late cancellation, heartbeat budget, status allocation, mapping và sanitizer CI | `docs/releases/g0.2-third-review-native.md`, 280/280 local ba preset, 159/159 TSan |
| Quy trình checkpoint | Vòng nhỏ focused; full matrix ở milestone, dùng lại evidence khi input không đổi | `docs/development/testing-checkpoints.md` |
| G0.3.1 và review | Đã duyệt tài liệu, contract 1.1 có byte admission, suspend guard cụ thể, clock mode compatibility và I01–I17; đọc kernel image/config mẫu | `docs/architecture/ipc-contract.md`, `docs/development/ipc-contract-review.md`, CP0 |
| G0.3.2A | Pin libzmq 4.3.5/libsodium 1.0.22 stable, standalone PUB/SUB/ZAP + harness; phân biệt raw fail-open và controller giữ auth đến listener closure | `docs/releases/g0.3.2a-zap-spike-native.md`; CP1 native UID 0/65534, 8 nhóm mỗi lượt |
| Thiết kế mở rộng/OTA | Common/payload độc lập, required feature và base feed riêng RPC; signed manifest/migration/rollback/cohort policy | `docs/architecture/service-evolution-ota.md`; phần pure negotiation đã có ở B, updater vẫn thiết kế |
| G0.3.2B | Common/Runtime read proto, DTO/bounded codec/projection, time/compatibility validators, golden/descriptor và generator gates | `docs/releases/g0.3.2b-codec-native.md`; 38 C++ Debug/sanitizer cases, CP1 |
| G0.3.3 | Query transport/OS/auth/budget, lab composition, 32 contexts, full-size pressure và review lifecycle/allocation | `docs/releases/g0.3.3-query-native.md`; CP2 native, bản cuối 20 query cases và process pass |
| G0.3.4 | PUB/subscription/bootstrap/resync/freshness, hai listener/ZAP, process ledger; query cohort cũ/mới | `docs/releases/g0.3.4-status-native.md`; CP2 native, 31 status + 20 query coverage và process pass |
| G0.3.5 / CP3 | R1–R6/O1–O2 đã duyệt/sửa, chốt codec/query/status/lifecycle/auth/budget native | `docs/releases/g0.3-native.md`; source 131 input, Release/ASan 386, TSan 220, Debug coverage/reuse ghi rõ |
| PL06.1 | Đã duyệt/hoàn thành contract và kế hoạch source file config/reset, CP0 tài liệu | `docs/architecture/file-config-contract.md`, `docs/development/pl06-file-config-plan.md`; chưa source |
| PL06.2 | Đã duyệt/triển khai file store + Linux adapter, CP2 native; Debug 441, Release/ASan component 55 | `docs/development/file-config-store.md`, `docs/releases/pl06.2-file-config-native.md`; chưa commit/push |
| PL06.3 thiết kế | Đã cụ thể hóa hai schema site/network, validation và owner flow; plan A nhỏ, B còn gate metadata | `docs/architecture/config-owner-contract.md`, `docs/development/pl06.3-config-owner-plan.md`; chưa source |
| PL06.3A | Đã duyệt/hoàn thành CP2: Debug full 494/494, Release/ASan component 53/53 | `docs/development/site-config-validation.md`, `docs/releases/pl06.3a-site-config-native.md`; chưa commit/push |
| PL06.3B | Đã duyệt/hoàn thành B1–B3 CP2: Debug 544/544; Release/ASan 35 owner +57 storage, TSan 35 owner; process/nonroot đạt | [Technical](docs/development/config-owner.md)/[report](docs/releases/pl06.3b-config-owner-native.md); source 169 input, chưa commit/push |
| PL06.4 | Đã duyệt/hoàn thành C1–C3 CP2 native: Debug coverage599, final owner56/process; Release/ASan56+90, TSan56/nonroot/cohort B | [Technical](docs/development/factory-reset.md)/[report](docs/releases/pl06.4-factory-reset-native.md); source183 input, chưa commit/push hoặc production purge |
| PL06.5 thiết kế | Đã duyệt bước thiết kế, hoàn thành contract v0.1 và plan D1–D4; source chưa mở | [Contract](docs/architecture/manager-config-ipc-contract.md)/[plan](docs/development/pl06.5-manager-config-ipc-plan.md); CP0 Markdown |
| PL06.5 D1–D4 | Đã duyệt source; có Manager config IPC, broker dùng chung, bridge và process lab | [Technical](docs/development/manager-config-ipc.md)/[checkpoint native](docs/releases/pl06.5-manager-config-native.md) |
| PL06.5 bổ sung D4 | Kiểm thay owner, restart IPC, reset qua ConfigOwner local, pending cap và tải hai family | [Báo cáo và evidence](docs/releases/pl06.5-manager-config-native.md) |
| IPC một board | Thử `AF_UNIX` + `SO_PEERCRED` đã đạt Debug và ASan/UBSan trên WSL | [Kết quả](docs/development/manager-unix-ipc-spike.md) |
| NT02 N1 | Planner và participant qua ZeroMQ + CURVE hoàn thành CP2 | [Technical và kết quả](docs/development/net-agent-lab.md) |
| NT02 N2 | Backend Linux lab áp dụng và hoàn tác IPv4 tĩnh, route WAN | [CP2 N2](docs/development/net-agent-lab.md#checkpoint-n2-trên-wsl) |
| NT02 N3 | DHCP, DNS và phục hồi khi mất lease/phiên trong namespace lab | [CP2 N3 và chốt NT02 lab](docs/development/net-agent-lab.md#checkpoint-n3-trên-wsl) |

## Git và checkpoint đã chốt

Ngày 26/11/2026, commit sửa `cd7133c` và [Native Linux run 45758444875](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875) hoàn thành checkpoint bốn job. Chỉ chạy lại job Debug vì một fixture áp lực hàng đợi lỗi ở lượt đầu. Dùng lại các kết quả đạt của ba job khác. [Báo cáo publication](docs/releases/pl06-github.md) giữ log và checksum.

Ngày 26/11/2026 đã push thường source [42382c2](https://github.com/test2012vnz/sbk_linux/commit/42382c262123bdd6f4cd6ec061582d1306e253a8), 124 file. Đối chiếu 207 input, trong đó ba file C++ được Git chuẩn hóa CRLF thành LF. [Run 45744564133](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133) kết thúc `failure` trên đúng source SHA. Debug và Release mỗi job 645 pass +1 skip, TSan 292/292, ASan/UBSan 602 pass +1 skip +43 lỗi. Đây là lượt CI gốc trước bản sửa trên `cd7133c`. Thay đổi ngoài phạm vi và 11 file đã ghi checksum giữ nguyên.

Ngày 24/11/2026 người dùng yêu cầu **đóng G0.3 và commit/push**. Đã push thường 100 file bằng [a725eb3](https://github.com/test2012vnz/sbk_linux/commit/a725eb31387a27f64a5b2a5ffe9121a1185b1179), gồm 65 source/build/schema/test và 35 Markdown; 131 input trong Git blob khớp toàn bộ CP3, 41 artifact/44 record giữ đúng hash. [Native Linux run 45421533819](https://github.com/test2012vnz/sbk_linux/actions/runs/45421533819) completed/success trên đúng a725eb3: Debug/Release/ASan mỗi job **385 pass +1 compiler-probe skip**, 0 fail/inventory 386; TSan **220/220**, không skip. [Báo cáo Git/CI G0.3](docs/releases/g0.3-github.md) lưu thời gian và checksum log. Commit tài liệu kết quả dùng `[skip ci]`, không đổi source hoặc lặp local matrix. Giữ nguyên bốn file UI ngoài phạm vi, không đưa build/cache/credential; G0.3 chỉ native/lab, chưa target/production.

Đã push S1–S4/T1–T8 cùng tài liệu checkpoint/session vào main bằng commit [bee60bf](https://github.com/test2012vnz/sbk_linux/commit/bee60bf2e45b9416b6ad94da2d72f5129f411572), 54 file. Baseline trước push là 2860d471e91acadca8cc6b9f36896647b22d76de; repo private, push thường không force. Cả 73 committed source input khớp snapshot native.

[GitHub run 45175546186](https://github.com/test2012vnz/sbk_linux/actions/runs/45175546186) completed/success trên đúng bee60bf: Debug/Release/ASan 280/280 mỗi job, TSan 159/159. Đã kiểm API và log bốn job; [báo cáo Git/CI](docs/releases/g0.2-review3-github.md) lưu số liệu/checksum. Đây là CP3 đã chốt; không chạy lại local matrix khi chỉ bổ sung Markdown. Commit tài liệu kết quả sau source dùng `[skip ci]`, giữ source nguyên byte.

Snapshot G0.2 đã chốt: 73 source/build/schema/fixture/workflow input, aggregate SHA-256 `d7cb6f7a0ab76011ec778f6f6af43ebbbcdd67eea4f11676bf200c315f5e57aa`. Sau A, root lock thay đổi có chủ đích, 72 input cũ còn lại giữ nguyên. Năm source/build/dependency/test input A có aggregate SHA-256 `b36686e6cd1eb5e76d135f165c9b7be134124d1cd170a01c5c77d8fdeda2f127`, xem manifest/report A. Evidence và stage đều được ignore; không đưa build/cache/binary/log hoặc credential vào Git.

Snapshot B có 104 input, aggregate SHA-256 `a1807ae1143d0864f62bf013632fd09e2f36d7653388df45ca212e866f55d11d`. So với 73 input G0.2, chỉ root CMake, dependency helper/lock và tests CMake đổi; 69 input cũ còn lại nguyên byte. Runtime source/CLI/hardware schema không đổi, graph executable không link IPC/Protobuf/ZeroMQ. Descriptor SHA `64d9087b87ff00c9c1067ddac0a6f0fcc003a9d5401e38c7ede6e57bad307bb8`, vẫn khớp bốn cấu hình G0.3.3.

Snapshot G0.3.3 có 116 input, SHA `c1e8b21fae87c9ab0cf4a78698e7b808e0ac4ec4d075baa0e4d0323c2860da54`; so với B có 7 input đổi, 12 mới, 97 input cũ nguyên byte. Evidence `build/evidence/g0.3.3-query/manifest.json` SHA `b0e770471002ef912ecce3aba7187c886eea9fdf9740fb09eac206c42e8a2f1d`, 26 artifact records, logs/flags/archive/descriptor/link hashes. Bản cuối query Debug 6,668 s; ASan/UBSan 6,086 s; TSan 5,825 s; Release UID 65534 5,540 s. Không có commit/CI G0.3 mới.

Snapshot G0.3.4 có **128 input**, SHA `2b432c41c511da5123d109b308739bb6e639037e2f169c8a74fe3c5053666a48`; 10 input sửa, 12 mới, 106/116 input G0.3.3 nguyên byte. Evidence `build/evidence/g0.3.4-status/manifest.json` SHA `e0c64fe18f7b2aba6facb62b2b5efcf6a0c24cb8a29c41f194d154a698272fe8`, 32 artifact và 64 log/record. Source ZIP SHA `2c8c5b6bcf1d0726aecbc17de3c47a922e31b742f258c327114f1447ea61521e`; schema/descriptor/pin giữ nguyên. Có cả log thất bại harness và focused pass; report phân biệt coverage dùng lại với lượt full sạch. Chưa CP3 hoặc commit/CI mới.

## Quyết định giữ cho phiên sau

- PL06.5 đã qua kiểm chốt D4. Manager dùng family marker và payload 32–47, Runtime read-v1 giữ descriptor. Broker bounded theo domain và process encoded ledger được dùng chung. Runtime chỉ observer cho schema hiện có và net-agent participant là test model.

- PL06.4 source C1–C3 mục2–6 đã được duyệt/hoàn thành, không cần duyệt lại từng file/pha. Một factory_reset, trusted factory defaults theo inventory, root corrupt không blind wipe, pending intent chỉ forward recovery; store3 reader floor bắt buộc. Lab participants/sentinel purge không là real service purge, signed maintenance/OTA admission, boot A/B hoặc secure erase. Scope kế tiếp PL06.5 phải có contract/plan trước source.

- PL06.2 mục 4, PL06.3A mục 2–5, B1–B3, C1–C3 và PL06.5 D1–D4 đã duyệt source. B metadata2/owner/apply và C reset/floor3 dùng cùng worker. Real appliers, signed OTA, production health/maintenance và chạy trên board là các phạm vi riêng.
- Sau khi đóng/push G0.3, người dùng “duyệt bước tiếp theo”; theo bước 1 đã trình, PL06.1 hoàn thành thiết kế/plan file Config owner và contract factory reset. Source PL06.2–5 chưa được mở tự động; scope đề xuất làm trước là PL06.2, ghi rõ file/component, triển khai, migration và CP0/CP1 trong kế hoạch. Không sửa/commit UI, dependency/schema hoặc source ở checkpoint này.
- Ngày 24/11/2026, CP0 tài liệu tiếp theo: người dùng chọn **config persistent bằng file để dễ quản lý**. Đã đồng bộ kế hoạch tổng mục 3.4/8.1/19, proposal storage/reset, layout, README storage và bước kế tiếp G0.3: Manager sở hữu file JSON có schema/revision, atomic generation/active pointer và recovery; không có config DB hoặc hai nguồn config. SQLite dành cho history/event/audit/outbox; PL06 không thêm SQLite chỉ để lưu cấu hình. Cơ chế file/generation còn là thiết kế, chưa duyệt source; factory reset vẫn một hàm, nút giữ 10 giây tích hợp sau. Chỉ kiểm Markdown/link/diff, không build/CTest hoặc sửa schema/runtime/build/dependency.
- Ngày 24/11/2026, CP0 tài liệu: người dùng yêu cầu phương án storage tối ưu và thu gọn reset thành một hàm factory reset; board thật sẽ gắn nút cứng giữ liên tục 10 giây. [Đề xuất mục 5/10](docs/proposals/functional-gap-review-2026-11-24.md) đã ghi layout critical/hot, SQLite WAL/FULL + batch, archive chọn lọc/quota, benchmark và flow reset có intent/generation. Đây là đề xuất storage và yêu cầu chức năng reset, **chưa duyệt source** hoặc tích hợp baseline kế hoạch tổng. Chỉ kiểm Markdown/link/diff; không build/CTest, commit/push hoặc thao tác dữ liệu/board.
- Mọi sửa source/test/schema/build/dependency phải có kế hoạch và người dùng “duyệt” đúng scope. G0.3 và PL06 đã chốt native/lab. NT02, production/OTA và tự động phân mức CI là các scope riêng.
- G0.3 đã đóng phạm vi native/lab; commit/push và kiểm hosted CI đã được người dùng yêu cầu ngày 24/11/2026, kết quả theo report publication. Không tự kèm production/OTA/board hoặc mở tính năng mới.
- Mỗi đợt code cập nhật technical docs tương ứng; SESSION tóm tắt không thay đặc tả component hoặc report nghiệm thu.
- CP0 chỉ incremental build/focused test; CP1 kiểm component; CP2 tích hợp; CP3 chốt milestone. Không lặp full matrix sau chỉnh Markdown hoặc khi source/test input không đổi.
- Lab/mock không phải production, không fallback từ driver thật sang mock. Consumer dùng immutable envelope, không mở thêm bus owner.
- OTA thường xuyên: phiên bản release/IPC/config schema độc lập; capability không cấp quyền. Base PUB feed có version riêng, không encode per-subscriber. Rootfs A/B là default, app-only transaction có gate riêng; migration qua persistent owner và rollback giữ software/data pair, không replay control sau boot.
- Field I/O, northbound protocol server, Web/API, SQLite owner, IPsec/OTA production, QEMU ARM64 và board/HIL thuộc các mốc tiếp theo. VP01 có evidence QEMU x86_64 cho smoke hai peer và ma trận packet bốn nút.

## Việc tiếp theo và backlog

VP03.4 đã hoàn tất CP0.2 ownership và CP0.3 native memory-envelope evidence (CP0.3A–E). Credential operation nối vào Manager Client/Server bằng source contract, ACK và một delivery slot nhiều peer. 2 MiB vẫn chỉ là app-owned ledger, không phải tổng queue/RSS cap. Production reservation chưa chốt vì chưa có RAM target; status PUB chưa enforce số subscriber. [Kế hoạch/checkpoint VP03.4](docs/development/vp03-credential-activation-plan.md) · [Thiết kế/evidence CP0.3](docs/development/vp03-cp0.3-memory-envelope-plan.md) · [Manager IPC technical](docs/development/manager-config-ipc.md) · [Contract](docs/architecture/manager-config-ipc-contract.md) · [Kết quả VP03.3B.2](docs/development/vp03-ipsec-credential-plan.md#8-kết-quả-vp033b2-ngày-28112026).

NT03 đã xuất bản và đạt Native Linux CI. Nếu IPC query tái hiện lỗi, dùng JSON phản hồi để xác định lỗi transport hay điều phối fixture trước khi thay hành vi. QEMU, board/HIL và IPsec thực thuộc các mốc tích hợp riêng.

[NT02 N3.0–N3.3](docs/development/nt02-n3-dhcp-dns-plan.md) đạt CP2 và đã duyệt xuất bản. QEMU, board/HIL, IPsec thực tế, quiesce/purge của reset với service thật và quyền production thuộc các mốc tích hợp sau.

Pressure query tại G0.3.3 (lịch sử): 8 connection 1/2 principal, app peak 266240 byte, Release FD 17→41→17, peak RSS 35244/35840 KiB. PUB G0.3.4 hiện tại: app peak 524288, Release FD 20→44→20, peak RSS 23952/24544 KiB gồm hai phía cùng process. Process server Release nonroot FD 21→21, peak RSS 9040→12184 KiB. Không là hard process bound. Cache `/tmp` mất object làm phát sinh compile lại; đã dùng cache Linux persistent và build directory mới khi đổi dependency source path, không sửa preset. Không lặp full matrix cho vòng nhỏ hoặc Markdown.

O23/C2–C5, entropy retry production, OS file-input leaf separation và tách mock-specific binding khỏi domain còn backlog/gate riêng. Xem đối chiếu A–E và production plan; không tự mở rộng review sửa code chỉ vì đổi session.

## Checkpoint VP03.4 CP0 — API credential nhiều peer (28/11/2026)

Người dùng duyệt nối credential operation/data source vào Manager IPC và khóa outstanding delivery xuyên peer. Đã thêm request/reply gắn `generation`, `credential_ref`, `trust_ref`; ACK gắn UUID request delivery; source interface trả bytes kèm lifetime pin; Client giữ frame trong move-only lease và xóa frame trước ACK. Server chỉ gửi sau role/feature/source checks, giữ một credential slot toàn cục đến ACK, trả `busy` cho request khác, giữ ACK retry idempotent có giới hạn và một session/principal khi có source. Client credential đặt HWM 1; ROUTER giữ HWM 4 sau khi HWM 1 làm response/multipart timeout. Regression 8 peer nằm trong `tests/unit/ipc/manager_config_test.cpp`.

Code và technical docs đã cập nhật trong `schemas/ipc/manager_config/v1/manager_config.proto`, `libs/ipc/manager_config/{client,server,codec,projection}.cpp`, public IPC headers, transport listener, `tests/unit/ipc/manager_config_test.cpp`, `docs/development/manager-config-ipc.md` và `docs/development/vp03-credential-activation-plan.md`. Chưa có provider nối trực tiếp `CredentialStore`: store hiện tại chưa persist remote CA/CRL hoặc bundle DER đầy đủ.

Rà soát tĩnh bổ sung sửa dải payload tag trong technical docs (credential extension 48–51), làm rõ slot chỉ giữ metadata, và sửa regression descriptor đơn lẻ để đi qua đúng server guard. Build đầu tiên bắt lỗi `-Werror=missing-field-initializers`; trường source nay có default rỗng, giữ tương thích initializer cũ. Lượt test đầu bắt ba timeout khi ROUTER HWM=1 và pressure fixture thiếu cap 160 KiB; đã giữ ROUTER HWM=4, client HWM=1, sửa decoder test cap, rồi targeted rerun **5/5**. Sau đó scenario 8 peer được đổi sang gửi 7 request đồng thời và pass **10/10** lần lặp; GNU `time -v` đo peak RSS của test process Debug là **18,508 KiB**.

**Kết quả CP0 native:** build `sbk-edge-manager-config-tests` và `sbk-edge-manager-config-lab` đạt; CTest `-L manager_config --output-on-failure --parallel 2` đạt **45/45** trước lần tăng concurrency. Phiên bản scenario 8 peer đồng thời đạt **10/10** và peak RSS quan sát được **18,508 KiB** cho test process Debug; không tách riêng copy/kernel queue của libzmq và không là hard bound. Descriptor được tạo bằng protoc 36.2; fixture SHA-256 `6da2c22df2694b0ad96db57c449f40bb336da737ac794e8dcfc3a20cdfd44ca8`. `git diff --check` đạt. Ban đầu WSL không hiện distro ở context thường; dùng distro sẵn có `sbk-edge-linux-ubuntu` trong elevated context. Trong lúc khôi phục đã tạo thêm distro `SbkCp0Ubuntu2404`; giữ nguyên, chưa xóa. Chưa commit/push.

**Bước kế tiếp tại thời điểm CP0:** hoàn tất memory evidence bằng đo queue/RSS/copy của libzmq, rồi lập kế hoạch riêng cho provider từ CredentialOwner/Store và recovery khi peer disconnect/server epoch đổi. CP0.2 đã thực hiện phần đo đầu tiên; xem checkpoint dưới đây.

## Checkpoint VP03.4 CP0.2 — application backing và ZeroMQ queue (29/11/2026)

Người dùng duyệt rà soát ownership/copy của libzmq, giữ `ByteBudget::Credit` theo lifetime của outgoing backing trong Runtime và Manager, thêm pressure/query regressions, cập nhật technical docs và SESSION. Không đổi wire/schema/dependency.

`transport::Buffer` và Manager `Frame` nay chuyển buffer + credit vào callback-backed `zmq::message_t`; Runtime status publication charge thêm backing của bản copy xuất bản. Helper được chuyển vào `transport/internal.hpp` để tránh vòng phụ thuộc header; namespace riêng `message_detail` tránh đụng `ipc::detail`. Thay đổi nằm tại `libs/ipc/transport/{internal,common,query}.hpp/.cpp`, `libs/ipc/manager_config/{server.cpp,transport_support.hpp}`, `tests/unit/ipc/{query_test.cpp,manager_config_pressure_test.cpp}`, `docs/architecture/manager-config-ipc-contract.md` và `docs/development/manager-config-ipc.md`.

Build đầu tiên bắt lỗi thứ tự khai báo `Credit` và xung đột tên namespace `detail`; đã sửa trong cùng phạm vi. Build Debug sau sửa đạt cho `sbk-edge-manager-config-tests` và `sbk-edge-ipc-query-tests`. Query suite đạt **25/25**; Manager transport suite đạt **6/6**; pressure + global credential-slot regression đạt **4/4**; message-lease regression đạt **1/1**. Sau khi fixture đổi tên/điều kiện dừng, test `EightSlowPeersCanQueueMoreThanApplicationLedgerCovers` đạt và lặp **10/10**.

Trong mỗi lượt pressure cuối: ROUTER HWM4, DEALER HWM1, 8 peer, frame160KiB; **35–36 reply chưa đọc**, tương đương **5,734,400–5,898,240 byte**, trong khi app ledger đạt **1,966,080 byte**. RSS delta mẫu **6,056–6,088 KiB**. Mỗi peer gặp lúc app budget từ chối; HWM-blocked routes vẫn0, nên regression này đo ranh giới giữa app ledger và payload đã chuyển xuống transport/kernel, không phải HWM tối đa. Callback giải phóng khi libzmq nhả backing; điều đó có thể xảy ra sau khi libzmq copy/chuyển bytes sang queue, trước khi peer đọc. Do vậy **2MiB chỉ là app-owned encoded ledger, không phải tổng queue hoặc hard RSS cap**.

Technical docs đã ghi rõ cách ownership hoạt động, giới hạn của ledger và phép đo. Cần CP0.3 lập phương án memory envelope cho production dựa trên số route active tối đa, effective SND/RCVHWM hai đầu, reply cap và đo combined Manager/Runtime; cân nhắc protocol credit/ACK nếu yêu cầu là hard aggregate bound trước khi peer đọc. Đây là kế hoạch mới, chưa sửa source thêm. Chưa commit/push, chưa chạy full matrix, QEMU hoặc board/HIL.

## CP0.3 — thiết kế memory envelope (29/11/2026)

Người dùng đã duyệt hoàn thành bước thiết kế, chưa duyệt code. Đã đối chiếu giới hạn hiện tại: Runtime tối đa 32 route; Manager 32 route khi không có credential source, 8 route khi source bật; Runtime RPC HWM4/4 và 256 KiB; status PUB/SUB HWM2/2; Manager ROUTER HWM4, client HWM4 hoặc credential HWM1, reply 128/160 KiB. Sizing danh nghĩa cho payload queues là 104 MiB với credential source hoặc 128 MiB nếu không có source, chưa gồm overhead/kernel và chưa phải hard bound. CP0.1 đo 7 reply/route ở HWM4/1, lớn hơn phép tính HWM danh nghĩa; CP0.2 cho thấy ledger app 1.875 MiB có thể đi cùng 5.47–5.625 MiB chưa đọc khi callback backing đã được libzmq nhả.

Khuyến nghị thiết kế: giữ 2 MiB là app-owned ledger và trước tiên giới hạn topology route/HWM/reply cap theo RAM target, đo riêng per-process/cgroup/socket memory. Nếu yêu cầu là hard cap tới khi client tiêu thụ thì lập protocol credit/ACK feature riêng. Board RAM target chưa chốt; 104/128 MiB chỉ là phép sàng lọc cực đại policy hiện tại. [Kế hoạch CP0.3](docs/development/vp03-cp0.3-memory-envelope-plan.md).

## Checkpoint VP03.4 CP0.3A — combined Manager/Runtime pressure (29/11/2026)

Người dùng duyệt kế hoạch test-only combined pressure. Thêm `ManagerConfigPressure.CombinedBudgetedRepliesKeepFastPeersResponsiveUnderPressure` trong `tests/unit/ipc/manager_config_pressure_test.cpp`; không đổi production source, API, schema, wire, HWM, dependency hoặc CMake target. Hai RPC family chạy cùng `shared_context()`/`process_budget()`, mỗi family có 7 slow principal + 1 fast principal (tổng 8 theo ZAP policy), hard-cap reply Manager 160 KiB/Runtime 256 KiB, ROUTER SND/RCVHWM4 và DEALER SND/RCVHWM1. Fixture là transport-only, không gọi Manager/Runtime service handlers, Hello/session admission hoặc pending gate. `CapLane` đo app-budget refusal tách khỏi HWM refusal và sample ledger peak sau khi tạo callback-backed message.

Build Debug incremental `sbk-edge-manager-config-tests` đạt. Lệnh `--gtest_filter=ManagerConfigPressure.CombinedBudgetedRepliesKeepFastPeersResponsiveUnderPressure --gtest_repeat=10 --gtest_break_on_failure` đạt **10/10**; focused filter `ManagerConfigPressure.*:ManagerConfigTransport.CredentialDeliveryHasOneGlobalOutstandingBundleAcrossPeers` đạt **5/5**. Trong 10 lần, accepted-but-unread payload là **4,390,912–5,832,704 byte**, app-ledger peak **1,966,080–2,064,384 byte**/2,097,152; RSS sample delta (10 ms trong pha pressure) **0–7,484 KiB**; FD **5 baseline → 71 peak → 5 final**. HWM refusal từ 0–2 slow principal/family; các peer chậm còn lại bị app-budget refusal. Cả hai fast peer phản hồi trong 10/10. Manager gửi 6–21 frame và Runtime 7–16 frame qua các lượt: shared ledger không bảo đảm fair-share. Đây là số đo host process, không phải hard queue/RSS bound và không đo kernel/cgroup memory.

Technical đã cập nhật sau checkpoint CP0.3A–E; multi-process và `ss`/cgroup snapshot có evidence riêng ở dưới. Chưa chạy full matrix, QEMU hoặc board/HIL; chưa commit/push. CP0.3 native hoàn tất; production reservation và PUB admission còn phụ thuộc RAM target cùng quyết định deployment trust boundary.

## Checkpoint VP03.4 CP0.3B — Manager/Runtime process riêng (29/11/2026)

Người dùng đã ủy quyền tự động toàn CP0.3. Thêm test-only child process fixture tại `tests/unit/ipc/manager_config_pressure_test.cpp`; không sửa production code/API/schema/HWM/dependency. Build Debug `sbk-edge-manager-config-tests` đạt; `SeparateProcessesUseIndependentLedgersAndStayResponsive` lặp **10/10**, focused pressure+credential-slot lúc đó đạt **6/6**.

Manager 8 route nhận 32 reply/5,242,880 byte unread, ledger peak 1,966,080 byte. Runtime 8 route nhận 23–27 reply/6,029,312–7,077,888 byte unread, ledger peak 1,835,008 byte. Fast peer hai process phản hồi; mọi slow principal bị app-budget refusal, HWM refusal 0. Child FD ổn định 24; parent FD 4→43→4. `ss` transmit queue 2,102,272–2,797,312 byte; cgroup `/init.scope` là WSL-wide. [Plan/evidence](docs/development/vp03-cp0.3b-multiprocess-pressure-plan.md).

## Checkpoint VP03.4 CP0.3C — RPC route tối đa (29/11/2026)

Thêm route-level warm/index/refusal masks và max-topology pressure case trong cùng test file, vẫn test-only. Build target đạt; case đạt một lượt, lặp **10/10**; focused sau CP0.3E đạt **8/8**.

Manager 8 route: 32 reply/5 MiB unread, 7 slow route app-budget refusal. Runtime 32 route: 80–90 reply/20–22.5 MiB unread, 28 slow route app-budget refusal. Ledger peak Manager/Runtime 1,966,080/1,835,008 byte; HWM refusal 0; fast peer hai bên sống. Runtime RSS sample delta 8,576–10,216 KiB; child FD 24/48 ổn định; parent 4→91→4. `ss` queue transmit 6,040,832–7,662,592 byte. [Plan/evidence](docs/development/vp03-cp0.3c-max-route-pressure-plan.md).

## Checkpoint VP03.4 CP0.3D — PUB/SUB 32 subscriber (29/11/2026)

Mở rộng `tests/unit/ipc/status_transport_test.cpp`: 8 và 32 CURVE/ZAP SUB, prefix status đúng production, callback-backed budget, một fast subscriber và slow cohort. Build `sbk-edge-ipc-status-tests` đạt; test mới lặp **10/10**; full status target **38/38**.

Với 32 SUB, 31 slow readers giữ 62–63 frame 256 KiB (16,252,928–16,515,072 byte); mỗi route giữ 2 frame, có một lượt/route overshoot tới3. Fast nhận16/16, publisher drop0. App-ledger peak1,310,720 byte; RSS delta30,844–32,652 KiB; FD20→116→20. Rà soát cho thấy PUB endpoint không đếm số SUB/session: 32 là profile đo, không phải cap cưỡng chế. [Plan/evidence](docs/development/vp03-cp0.3d-pub-subscriber-pressure-plan.md).

## Checkpoint VP03.4 CP0.3E — Runtime RPC+PUB cùng budget (29/11/2026)

Mở rộng process fixture để một Runtime child có ROUTER và PUB cùng `ByteBudget`; supervisor tách context client RPC/SUB. 32 route mỗi loại, 8 principal×4, 28 slow RPC +31 slow SUB, một fast RPC/SUB. Không dùng `QueryServer` handler/session admission và không đổi production code.

Build `sbk-edge-manager-config-tests` đạt; test mới lặp **10/10**; focused pressure + credential slot đạt **8/8**. Tám status publication/0 drop; fast SUB nhận warm-up +8 event; slow SUB giữ62 frame/15.5 MiB. RPC nhận34–48 frame/8.5–12 MiB unread, sau đó 28 slow RPC route bị app-budget refusal; fast RPC đáp ứng. Ledger peak1,835,008 byte; RSS delta10,736–11,892 KiB; FD child84→84; parent4→143→4; `ss` transmit646,400–3,799,040 byte. [Plan/evidence](docs/development/vp03-cp0.3e-runtime-rpc-pub-combined-plan.md).

`ManagerConfigPressure.*:ManagerConfigTransport.CredentialDeliveryHasOneGlobalOutstandingBundleAcrossPeers` đạt **8/8** sau thay đổi cuối. `git diff --check` và kiểm link là bước cuối của phiên; không chạy full matrix, QEMU/HIL, commit hoặc push. Kết luận CP0.3: native design/evidence đã xong; production RAM envelope chưa thể chốt khi thiếu board RAM/reservation và status subscriber admission policy.

## Checkpoint VP03.4 CP0.3F — profile IPC 256 MiB (29/11/2026)

Người dùng duyệt áp dụng mục 3 CP0.3F và giao triển khai tự động. Đã thêm profile tùy chọn `ResourceProfile::low_memory_256_mib` cho Runtime và Manager. Runtime áp tối đa 4 principal và 1 session/principal, pending 8 tổng và 2/principal, tắt PUB, đọc snapshot qua RPC. Manager giới hạn 1 session và 1 pending/principal, 8 pending tổng. Reply thường tối đa 64 KiB, credential multipart giữ cap 160 KiB và global slot chờ ACK. Composition chọn profile lúc tạo server hoặc client. [Thiết kế và cách bật](docs/development/vp03-cp0.3f-256mib-low-memory-profile-plan.md).

CP1 Debug WSL **156/156**, gồm codec 40, query 26, status 39 và Manager 51. Smoke QEMU x86_64 `-m 256` **6/6**, 0 swap, Linux thấy 213.356 KiB `MemTotal`. Tải 8 route Manager + 4 route Runtime cho kết quả **5,625 MiB** unread payload trên host và guest, fast peers đều phản hồi. Trace build, JUnit, RSS, FD, serial và hash ở `build/evidence/vp03-cp0.3f/`. Technical Runtime, status và Manager đã cập nhật. Lượt này chưa commit hoặc push. Mốc board tiếp theo lấy profile vào composition của image, đo RAM toàn hệ thống với IPsec, Modbus/IEC104 và OTA trên board thật.

## Checkpoint VP03.4 CP0.3G — giảm cấp phát cho profile 256 MiB (29/11/2026)

Người dùng duyệt tối ưu đường trả snapshot, thử cap thấp hơn và đo lại QEMU. Runtime bỏ copy danh sách resource từ cache khi trả snapshot. Codec dựng một Protobuf cho mỗi frame và lấy credit trước output allocation. Cap reply thường của profile 256 MiB giảm từ 64 xuống 32 KiB. Network v2 ở trần số cổng và luật cho Desired 18.464 byte và ApplyDelivery 18.629 byte. Credential multipart giữ ca bundle 128 KiB.

CP1 Debug WSL **158/158**, QEMU x86_64 256 MiB **8/8**, 0 swap. 90 frame chờ đọc ở tải 12 route giảm từ 5,625 xuống **2,8125 MiB** payload, hai fast client vẫn phản hồi. `MemAvailable` thấp nhất theo mẫu trong guest là **146.708 KiB**. Evidence ở `build/evidence/vp03-cp0.3g/`. [Kết quả IPC](docs/development/vp03-cp0.3g-256mib-encoding-and-pressure.md) · [Tiêu chí image 256 MiB](packaging/buildroot/README.md#profile-ram-256-mib). Chưa commit/push. Mốc nghiệm thu sản phẩm cần image đích và đo chung IPsec, Modbus/IEC104 và OTA trên board.

## Thiết kế profile 256 MiB — giới hạn Ethernet và tunnel (29/11/2026)

Người dùng yêu cầu tối đa 4 cổng Ethernet vật lý và 8 tunnel IPsec. Ghi yêu cầu cho profile 256 MiB. Rà soát xác nhận Network v2 và net-agent hiện xử lý một tunnel. [Kế hoạch triển khai](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md) chia theo admission phần cứng, cấu hình/IPC nhiều tunnel và backend tích hợp. Lượt này cập nhật tài liệu để trình duyệt, chưa đổi mã nguồn/schema hoặc chạy build/test.

Theo quyết định tiếp theo của người dùng, tạm lùi phần tunnel C2/C3. Ưu tiên ngân sách RAM cho OS, ứng dụng hiện tại và dịch vụ sẽ thêm. C1 giới hạn Ethernet giữ phạm vi riêng.

## Baseline Release QEMU 256 MiB — Runtime và Manager (29/11/2026)

Người dùng duyệt đo Release. Hai target lab build đạt và Manager process smoke WSL 1/1. Baseline QEMU x86_64 đạt **4/4 lượt** với BusyBox/ext4, 2 RS485 và hai mức 2/4 Ethernet mock. Mỗi lượt kiểm 40 Runtime snapshot và 40 Manager desired. `MemAvailable` thấp nhất dưới tải **176.820 KiB**, `MemTotal` **213.356 KiB**, swap 0. Sau khi dành 25% headroom còn 120,6 MiB trên lab. Tăng 2 lên 4 Ethernet thêm 2 thread và 31–140 KiB Runtime PSS trung vị khi polling cùng lượt. [Phương pháp và bảng đo](docs/development/ram256-release-baseline.md).

Fixture tạm và logs nằm dưới `build/`. Không sửa mã sản phẩm hoặc schema. Bước tích hợp đo lại với image và board đích khi thêm driver, net-agent và các app. Nhiều tunnel tiếp tục lùi.

## Chốt Ethernet cho profile 256 MiB (29/11/2026)

Người dùng giảm giới hạn từ 4 xuống 2 cổng Ethernet vật lý. Dùng mẫu một WAN và một LAN. Bước tiếp theo là duyệt C1 để thêm policy chặn cấu hình từ 3 cổng trước startup/apply. Lượt này cập nhật kế hoạch và packaging docs. Số đo QEMU 4 Ethernet được giữ làm dữ liệu so sánh lịch sử. Phần nhiều tunnel vẫn lùi. [Kế hoạch C1](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#c1-giới-hạn-cổng-theo-profile).

## Checkpoint C1 — tối đa hai Ethernet trên profile 256 MiB (29/11/2026)

Người dùng duyệt C1. Loader và hai đường khởi động Runtime áp cùng giới hạn 2 cổng khi chọn `HardwareCapacityProfile::low_memory_256_mib`. CLI chọn qua `--profile-256-mib`. Vượt trần báo `hardware_capacity_exceeded` ở `/ethernet_ports` và chặn trước khi Runtime gọi backend. Mẫu WAN/LAN bind theo ID, profile chung vẫn nhận fixture 4 Ethernet.

CP1 Debug WSL **162/162** gồm loader 56, site config 65, Runtime core 27 và CLI 14. Logs/JUnit ở `build/evidence/c1-two-ethernet/`. Technical hardware, Runtime và CLI đã cập nhật. Chưa commit/push. Bước sau bật policy trong image đích, kiểm preflight và đo lại trên board. Phần nhiều tunnel tiếp tục lùi. [Kế hoạch và kết quả](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#c1-giới-hạn-cổng-theo-profile).

## C1 — tích hợp preflight trên image QEMU 256 MiB (29/11/2026)

Người dùng xác nhận chưa chốt board và tiếp tục QEMU. Dùng Release và cùng một image lab x86_64 cho hai lượt boot. Preflight policy 256 MiB chạy trước Runtime/Manager. Ca 2 Ethernet đạt exit 0 rồi đọc đủ 40 snapshot và 40 cấu hình mạng qua IPC với WAN `eth_1` và LAN `eth_2`. Ca 3 Ethernet đạt kết quả reject mong đợi với exit 4 và không tạo thư mục dịch vụ hay cấu hình lưu bền.

Hai ca đạt, 0 swap và không ghi OOM. Ca tải có `MemAvailable` thấp nhất 176.972 KiB. Rootfs nén, log và SHA-256 ở `build/evidence/c1-qemu-image/`. Lượt này chỉ thêm fixture trong build và tài liệu. Nghiệm thu board cần chốt model/BSP và đưa policy vào production bootstrap P3/P4. [Tài liệu tích hợp QEMU](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#4-kiểm-tra-image-qemu-chưa-cần-board).

## Đề xuất checkpoint QEMU WAN/LAN 256 MiB (29/11/2026)

Giữ guest 256 MiB, tối đa hai Ethernet theo mẫu một WAN và một LAN. Đề xuất kiểm nhận diện hai NIC ảo và chạy đồng thời Runtime, Manager, net-agent trong topology N3. Đo RAM và kiểm WAN mất rồi phục hồi trong lúc LAN vẫn truy cập được. Phần tunnel để sau. [Phạm vi và tiêu chí](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#5-checkpoint-qemu--wanlan-trong-256-mib).

## Checkpoint CP2 QEMU WAN/LAN 256 MiB (29/11/2026)

Người dùng cho phép tự động triển khai và sửa mã. Thêm runner, init, scenario, fixture MAC, client tải IPC observer và target test-only. Nguyên trạng service code, schema, IPC và file store. Build Release hai target liên quan đạt. QEMU x86_64 **1/1**. Hai NIC được nhận diện, DHCP WAN mất rồi apply lại, LAN ARP **3/3**, Runtime snapshot **40/40** và Manager owner status **40/40**. `MemAvailable` thấp nhất **123.656 KiB** trên `MemTotal` **213.356 KiB**, swap 0, không OOM.

Evidence tại `build/evidence/qemu-wan-lan-256mib-r6/`, HEAD `e0008b24c57d` có sửa đổi cục bộ. Chưa commit/push và chưa chạy full matrix. Tunnel vẫn để sau. [Kết quả và kế hoạch](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#kết-quả-cp2-x86_64-ngày-29112026).

## Boot smoke QEMU ARM64 256 MiB (29/11/2026)

QEMU 8.2.2 `virt` Cortex-A53 và Linux Ubuntu `6.8.0-151-generic` boot **1/1**. Guest `aarch64` nhận hai NIC, dùng MAC để phân biệt LAN `eth0` và WAN `eth1`. Time namespace và `unshare -n` đạt. `MemTotal` **208.328 KiB**, `MemAvailable` boot **174.472 KiB**, swap 0. Evidence ở `build/evidence/qemu-arm64-256mib-boot/`. Lượt này thêm artifact lab dưới `build/` và tài liệu. Build và chạy dịch vụ thuộc checkpoint tiếp theo. [Phạm vi ARM64](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#phạm-vi-tích-hợp-ứng-dụng-qemu-arm64).

Toolchain ARM64 đã tạo thành công ELF từ probe C++20. Đã đối chiếu phiên bản và SHA-256 của host protoc. Bước build ứng dụng được triển khai theo checkpoint tiếp theo.

## Checkpoint CP2 QEMU ARM64 WAN/LAN 256 MiB (29/11/2026)

Người dùng duyệt tích hợp ARM64. Thêm toolchain/sysroot Linux lab, đường opt-in cross-build ZeroMQ/libsodium, chế độ `serve-256mib` trong hai executable lab và runner QEMU ARM64 dùng chung scenario N3. Cross-build Release đạt, kiểm ELF/loader và preflight qua QEMU user-mode đạt. Native Release IPC **3/3**. Tunnel để sau.

QEMU ARM64 chức năng **2/2** với hai vCPU Cortex-A53 và đồng hồ ảo TCG. Hai NIC đúng MAC, LAN ARP **3/3**, WAN mất lease rồi nhận lại, Runtime snapshot **40/40**, Manager owner status **40/40** mỗi lượt. `MemAvailable` thấp nhất **103.680 KiB** trên `MemTotal` **208.332 KiB**, swap 0, không OOM. Evidence ở `build/evidence/qemu-arm64-wan-lan-256mib-r5/` và `build/evidence/qemu-arm64-wan-lan-256mib-r6/`, log build tại `build/qemu-arm64/`. HEAD `e0008b24c57d` có sửa đổi cục bộ, chưa commit/push. Độ trễ TCG thời gian thực, net-agent điều khiển trực tiếp NIC virtio và board thật còn mở. [Chi tiết CP2 ARM64](docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#kết-quả-cp2-arm64-ngày-29112026).

## Checkpoint CP2 net-agent dùng NIC virtio trực tiếp (29/11/2026)

Người dùng ủy quyền tự lập và triển khai kế hoạch QEMU trong phạm vi đã chốt. Thêm gate MAC/bus virtio và namespace, TAP/WAN DHCP/LAN peer cách ly, chạy cùng 256 MiB và hai NIC. Native N3 **3/3**, gồm ca veth giả shape/MAC bị từ chối trước write. ARM64 direct virtio **1/1** với đồng hồ ảo. WAN hai DHCPACK, LAN ping **3/3**, runtime snapshot **40/40** và Manager **40/40**, snapshot DUT khớp baseline sau stop. RAM khả dụng thấp nhất **125.160 KiB**, swap 0 và không OOM. Evidence ở `build/evidence/qemu-arm64-direct-virtio-r2/`. Lượt TCG thời gian thực còn hai biểu hiện lỗi ở capture IPC và receipt apply. Phần tunnel để sau. [Kế hoạch và kết quả](docs/development/qemu-direct-virtio-plan.md).

## Checkpoint IPC capture quá ngân sách (29/11/2026)

`GetSnapshot` chờ tối đa một nhịp capture kế tiếp khi lần capture vượt 5 ms và deadline còn đủ. Clock guard thực vẫn fail-closed. Native Release query/clock **25/25**, process IPC **2/2**, status/PUB Debug và Release đều **39/39** sau khi thu hẹp vòng đời buffer của fixture `ScriptedFeed`. QEMU ARM64 direct với đồng hồ ảo đạt, RAM thấp nhất **120.280 KiB**, LAN ping **3/3**, IPC **40/40** mỗi dịch vụ. Evidence `build/evidence/qemu-arm64-direct-virtio-capture-retry/`. Timing TCG thời gian thực chưa đạt. Bước kế là kiểm ảnh hưởng carrier WAN qua QMP trong cùng guest. [Chi tiết](docs/development/qemu-ipc-capture-overrun-plan.md).

## Probe carrier WAN trên QEMU ARM64 (29/11/2026)

QMP private socket chuyển WAN carrier down/up, giữ admin-up. QEMU ARM64 256 MiB đạt **1/1**. Khi xuống carrier, LAN ping được peer, WAN còn lease và route có `linkdown`. Lượt lease-loss tiếp theo IPC **40/40** mỗi dịch vụ, RAM thấp nhất **120.240 KiB**. Evidence `build/evidence/qemu-arm64-direct-virtio-carrier-r2/`. TCG thời gian thực không ổn định qua nhiều lần, kể cả một luồng. Bước QEMU tiếp theo theo kế hoạch tổng là kiểm PTY serial trước khi gắn simulator. [Carrier](docs/development/qemu-direct-virtio-plan.md#kiểm-chuyển-trạng-thái-carrier-wan) · [PTY](docs/development/qemu-arm64-pty-plan.md).

## Probe RS485 PTY trên QEMU ARM64 256 MiB (29/11/2026)

Hai cổng logic mở hai cặp PTY riêng, 9600 8N1 raw, **2/2 chiều** trên mỗi cổng, không lẫn dữ liệu. `TIOCGRS485` trả `ENOTTY` ở cả hai cổng. Checkpoint WAN/LAN cùng guest vẫn đạt IPC **40/40** mỗi dịch vụ và RAM thấp nhất **116.016 KiB**. Evidence `build/evidence/qemu-arm64-pty-256mib/`. Bước tiếp nối W2/G2 là thử đọc Modbus RTU bằng libmodbus trên simulator riêng mỗi PTY. [Kế hoạch và kết quả](docs/development/qemu-arm64-pty-plan.md).

## Probe Modbus RTU trên hai PTY QEMU ARM64 (29/11/2026)

Libmodbus ARM64 `3.1.10-1ubuntu1` đọc đúng hai bộ register `[100, 200]` và `[101, 201]` trên hai bus. Cả exception và timeout đều được phân biệt. Checkpoint Ethernet sau probe đạt IPC **40/40** mỗi dịch vụ, LAN **3/3**, RAM thấp nhất **114.640 KiB**. Evidence `build/evidence/qemu-arm64-libmodbus-rtu-256mib/`. Bước kế tiếp theo roadmap DV01 là tách transport owner từng bus và kiểm nhiều bus dưới cùng ngân sách. Tunnel để sau. [PTY/RTU](docs/development/qemu-arm64-pty-plan.md) · [DV01](docs/development/dv01-rs485-transport-plan.md).

## DV01 CP1 native và CP2 tích hợp QEMU ARM64 (29/11/2026)

Theo ủy quyền tự triển khai QEMU, thêm `PtyRtuPool` và fixture với một owner/context mỗi ID RS485, chỉ trong target lab opt-in. Phản hồi muộn sau timeout bị cách ly. Giữ schema, IPC, guest 256 MiB, hai Ethernet và để tunnel cho mốc riêng. Native Debug, Release, ASan/UBSan và TSan Clang 19 đều đạt **3/3** profile 1/2/3 bus, `build-variant-contract` đạt **1/1**. Log `build/evidence/dv01-native/`.

QEMU ARM64 direct virtio đạt **1/1**, gồm kiểm timeout một bus và đọc **81 lần/bus** dưới tải IPC cùng chu kỳ mất/khôi phục WAN. LAN ping **3/3**, IPC **40/40** mỗi dịch vụ. RAM thấp nhất **116.328 KiB** trên **208.332 KiB** (**55,8%**), swap 0, không OOM. Evidence `build/evidence/qemu-arm64-dv01-256mib/`. HEAD `e0008b24c57d` với thay đổi cục bộ, chưa commit/push hoặc chạy CI. Đo điện, parity, DE/RE và driver target thuộc board thật. [Chi tiết DV01](docs/development/dv01-rs485-transport-plan.md) · [Kế hoạch DV02](docs/development/dv02-tcp-pool-scheduler-plan.md).

## DV02.1 CP0 pool kết nối Modbus TCP (30/11/2026)

Thêm `TcpPool` đọc FC03 qua các endpoint cấu hình trong lab, dùng deadline monotonic chung và giới hạn một giao dịch mỗi endpoint. Debug fixture đạt **1/1**. Peer khỏe tái sử dụng một kết nối trong lúc peer kia timeout. Client đóng stream timeout, áp backoff rồi đọc lại trên kết nối mới. RTU Debug hai bus đạt **1/1** sau cập nhật target libmodbus dùng chung. Evidence `build/evidence/dv02-tcp-native/debug.log`. HEAD `e0008b24c57d` với thay đổi cục bộ, chưa commit/push. Tiếp tục DV02.2 scheduler và CP2 QEMU 256 MiB, hai Ethernet, tunnel để sau. [Kế hoạch và kết quả DV02](docs/development/dv02-tcp-pool-scheduler-plan.md).

## DV02.2 CP1 scheduler và CP2 QEMU ARM64 (30/11/2026)

Scheduler dùng worker chung và queue hữu hạn theo endpoint ID. Native Debug, ASan/UBSan, TSan Clang 19 đạt **1/1** nhóm scheduler mỗi bản, cùng fixture TCP `check` và `serve`. QEMU ARM64 direct virtio đạt **1/1** với hai NIC, 256 MiB và tunnel để sau. TCP loopback đạt **88** lượt đọc khỏe và **33** timeout ở peer im lặng. Cả hai bus RTU đạt **82** đọc/bus, Runtime và Manager IPC **40/40** mỗi dịch vụ, LAN ping **3/3**, WAN lấy lại lease. RAM khả dụng thấp nhất **115.260/208.332 KiB (55,3%)**, swap 0, không OOM. Evidence `build/evidence/dv02-tcp-native/` và `build/evidence/qemu-arm64-dv02-256mib/`. HEAD `e0008b24c57d` với sửa đổi cục bộ, chưa commit/push hoặc chạy CI tại checkpoint. Mốc kế là đưa số đo vào canonical point, quality và snapshot. [DV02](docs/development/dv02-tcp-pool-scheduler-plan.md) · [Kế hoạch DV03](docs/development/dv03-canonical-point-plan.md).

## DV03.1 CP0 canonical point và snapshot (30/11/2026)

Port tập điểm đo đầu từ catalog Aster. `DeviceSnapshot` bất biến mang stamp phiên bản, Runtime epoch, binding và sequence. `read` kiểm tuổi từng sample với TTL monotonic và bỏ value khi stale. Debug **6/6** ở `build/evidence/dv03-domain/debug.log`. HEAD `e0008b24c57d` với sửa đổi cục bộ, chưa commit/push. Mốc kế kiểm publication theo binding/sequence rồi ghép simulator RTU/TCP trên QEMU. [Kế hoạch DV03](docs/development/dv03-canonical-point-plan.md) · [Contract domain](docs/architecture/device-snapshot.md).

## DV03.2 CP1 publication snapshot (30/11/2026)

`DeviceSnapshotSlot` kiểm binding tin cậy, sequence tăng và thời điểm nhận không lùi. Rebind retire view cũ, từ chối publish trễ và cho phép sequence mới bắt đầu lại. Debug và TSan Clang 19 đều **9/9**, log `build/evidence/dv03-domain/publication-*.log`. HEAD `e0008b24c57d` với thay đổi cục bộ, chưa commit/push. Tiếp tục composition RTU/TCP với quality và snapshot trên QEMU. [Kế hoạch và evidence DV03](docs/development/dv03-canonical-point-plan.md#kết-quả-dv032-cp1-native-30112026).

## DV03.3 CP2 snapshot từ Modbus lab ARM64 (30/11/2026)

Native `serve-snapshot` qua **2/2** fixture, ARM64 QEMU **1/1** trong guest 256 MiB với hai Ethernet. RTU **82 snapshot `partial`/bus** từ block optional giả lập trả exception. TCP **88 snapshot `good`**, **34 snapshot `unavailable`** từ timeout. Mỗi publisher kiểm stale và chuyển epoch mô phỏng, IPC **40/40** mỗi dịch vụ, LAN ping **3/3**, WAN phục hồi. RAM thấp nhất **114.832/208.332 KiB (55,1%)**, swap 0, không OOM. Evidence `build/evidence/dv03-domain/` và `build/evidence/qemu-arm64-dv03-256mib/`. HEAD `e0008b24c57d` với thay đổi cục bộ, chưa commit/push. Luồng telemetry qua IPC và restart Runtime thật có gate tiếp sau. Tunnel để sau. Tiếp tục DV04 với profile read-only. [DV03](docs/development/dv03-canonical-point-plan.md) · [Kế hoạch DV04](docs/development/dv04-device-profile-plan.md).

## DV04.1–DV04.3 CP1 và CP2 PM5300 (30/11/2026)

Port profile RTU FC03 `schneider.pm5300` revision 1 dạng JSON. Loader và decoder kiểm schema, giới hạn, điểm trùng, giá trị và output. Native Debug/ASan+UBSan **6/6** mỗi bản, domain **9/9**, PTY native có **8 `good` và 8 `partial`**. QEMU ARM64 256 MiB qua **1/1**, meter **41 `good` và 41 `partial`**, IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM thấp nhất **120.480/208.328 KiB (57,8%)**, swap 0, không OOM. Evidence `build/evidence/dv04-native/` và `build/evidence/qemu-arm64-dv04-pm5300-256mib/`. HEAD `e0008b24c57d` với sửa đổi cục bộ, chưa commit/push. Phép đo dấu PCC và model/firmware thực chờ bench. Tiếp theo là profile đọc FC04 Sungrow SG33CX. [DV04](docs/development/dv04-device-profile-plan.md).

## DV04 SG33CX và CP2 hai profile ARM64 (30/11/2026)

Thêm FC04 RTU và profile v2 `sungrow.string-inverter` revision 1, variant `sg33cx`. Giữ PM5300 v1. Debug/ASan+UBSan **9/9** mỗi bản, domain **9/9**, variant **1/1**. QEMU ARM64 256 MiB, hai Ethernet, đạt **1/1**. Hai profile mỗi bên **41 `good` và 41 `partial`**, inverter xác minh device code. TCP khỏe **88** lượt, peer im lặng **33** timeout, IPC **40/40** mỗi dịch vụ, LAN ping **3/3** và WAN phục hồi. RAM thấp nhất **116.676/208.328 KiB (56,0%)**, swap 0, không OOM. Evidence `build/evidence/dv04-native/` và `build/evidence/qemu-arm64-dv04-meter-inverter-256mib/`. HEAD `e0008b24c57d` với sửa đổi cục bộ, chưa commit/push. HIL và control còn mốc riêng. Tiếp tục PCS/BESS qua TCP. [DV04](docs/development/dv04-device-profile-plan.md) · [Kế hoạch DV05](docs/development/dv05-pcs-bess-plan.md).

## DV05 PCS/BESS CP1 native và CP2 ARM64 (30/11/2026)

Thêm profile EH12 v3, FC04 TCP, miền SOC/SOH và feedback theo binding, fault, tuổi mẫu và giới hạn cấu hình. Profile Debug/ASan+UBSan **12/12**, domain/trace Debug/ASan+UBSan/TSan **15/15** mỗi bản. QEMU ARM64 256 MiB hai Ethernet đạt **1/1** với telemetry và **1/1** với feedback. Lượt cuối EH12 **88** poll, **11** mỗi kịch bản. Dispatch mô phỏng, readback FC03 sai −300 W bị chặn, FC03 −200 W được xác minh và hiệu ứng được quan sát ở mẫu FC04 sau. IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **119.984/208.332 KiB (57,6%)**, swap 0, không OOM. Evidence `build/evidence/dv05-native/` và `build/evidence/qemu-arm64-dv05-eh12-feedback-256mib/`. HEAD `e0008b24c57d` có sửa đổi cục bộ, chưa commit/push. Ghi thật và HIL có gate riêng. Tiếp tục DV06 cho các mức 60/100/200/300 thiết bị. [DV05](docs/development/dv05-pcs-bess-plan.md) · [Kế hoạch DV06](docs/development/dv06-fleet-capacity-plan.md).

## DV06 tải fleet CP1 native và CP2 ARM64 (30/11/2026)

Thêm fixture JSON, bốn level TCP, một slot mỗi thiết bị và watermark trong scheduler. Native Debug, ASan/UBSan và TSan đạt 8 sweep mỗi bản. Queue test **1/1** ở Debug và TSan, cấu hình lỗi bị chặn. QEMU cuối **1/1** trên 256 MiB và hai Ethernet, có lần lượt **59/60, 99/100, 199/200, 299/300** mẫu mỗi sweep với một peer im lặng. Giữ **0/60/100/200** slot khi tăng mức. Tổng **67 sweep**, gồm 59 sweep bổ sung ở mức 300. Queue **16/16**, IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM thấp nhất **115.676/208.332 KiB (55,5%)**, swap 0, không OOM. Evidence `build/evidence/dv06-native/` và `build/evidence/qemu-arm64-dv06-fleet-carryover-256mib/`. Sửa đổi cục bộ, chưa commit/push. [DV06](docs/development/dv06-fleet-capacity-plan.md) · [Kế hoạch CT01](docs/development/ct01-site-aggregation-plan.md).

## CT01 tổng hợp công suất và shadow CP1/CP2 (30/11/2026)

Thêm `libs/control` cho PCC/PV/PCS và đề xuất giảm công suất theo dữ liệu canonical. Native Debug và ASan/UBSan **8/8** mỗi bản. QEMU ARM64 256 MiB, hai Ethernet đạt **1/1**. Từ snapshot của ba profile Modbus, **41** lần đánh giá cho đề xuất, **35** lần bị chặn vì thiếu mẫu production; hai ca PCC quá tuổi và mất owner được chặn riêng. Độ lệch mẫu tối đa **123,12 ms**, lời gọi C++ tối đa **12,416 µs**. IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **111.696/208.332 KiB (53,6%)**, swap 0. Peak PSS shadow **775 KiB**. Evidence `build/evidence/ct01-native/` và `build/evidence/qemu-arm64-ct01-shadow-256mib/`. Source local tại `e0008b24c57d`, chưa commit/push. Mốc tiếp theo là CT02 ownership, TTL và executor mô phỏng. [Kết quả CT01](docs/development/ct01-site-aggregation-plan.md#checkpoint-ct01) · [Technical](docs/architecture/site-power-shadow.md) · [Kế hoạch CT02](docs/development/ct02-command-arbitration-plan.md).

## CT02 arbitration và feedback CP1/CP2 (30/11/2026)

Thêm bộ phân xử một thiết bị theo binding, lease, ID tăng dần, quyền ưu tiên và deadline. Debug **15/15** gồm 7 ca CT02 và 8 ca hồi quy CT01, ASan/UBSan **7/7** CT02. QEMU ARM64 256 MiB, hai Ethernet **1/1**. Probe EH12 chặn ID lặp, lệnh hết hạn, lệnh cũ sau khi đổi epoch và receipt muộn sau mất quyền. Lệnh −200 W có dispatch mô phỏng, readback hợp lệ sau **203 µs**, effect từ FC04 sau **125,566 ms**. IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **118.348/208.332 KiB (56,8%)**, swap 0. Evidence `build/evidence/ct02-native/` và `build/evidence/qemu-arm64-ct02-arbitration-256mib/`. Source local trên `e0008b24c57d`, chưa commit/push. Quyền ghi production, actual write và HIL còn mốc riêng. [Kết quả CT02](docs/development/ct02-command-arbitration-plan.md#kết-quả-ct02) · [Technical](docs/architecture/command-arbitration.md) · [Kế hoạch CT03](docs/development/ct03-anti-export-solar-ceiling-plan.md).

## CT03 anti-export và Solar ceiling CP1/CP2 (30/11/2026)

Thêm cắt theo PCC, nới theo mẫu mới và chờ đối soát ticket. Solar ceiling dùng tổng phát ngược công tơ nhánh, giữ cap qua lỗi nhánh và chỉ nới theo bước dưới dải hysteresis. Debug và ASan/UBSan **16/16** mỗi cấu hình gồm hồi quy CT01. QEMU ARM64 256 MiB, hai Ethernet **1/1**. Mẫu Modbus thật từ fixture đưa PV từ cap **10.100 W** xuống **0 W**, giữ qua lỗi công tơ nhánh, rồi nới **800 W**. Chặn PCC lặp sau cleanup, mẫu mới cấp tăng site **118 W**. Phản ứng fixture lớn nhất **272,384 ms**, hai hàm C++ lớn nhất **2,400 µs**. IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM khả dụng thấp nhất **110.476/208.332 KiB (53,0%)**, swap 0. Evidence `build/evidence/ct03-native/` và `build/evidence/qemu-arm64-ct03-control-limits-256mib/`. Source local trên `e0008b24c57d`, chưa commit/push. Ghi thật và bench còn phạm vi riêng. [Kết quả CT03](docs/development/ct03-anti-export-solar-ceiling-plan.md#kết-quả-ct03) · [Technical](docs/architecture/export-limits-shadow.md) · [Kế hoạch CT04](docs/development/ct04-bess-tou-plan.md).

## CT04.1 lịch TOU native (30/11/2026)

Thêm evaluator lịch tuần với UTC, offset phút, biên cuối loại trừ và kiểm overlap qua nửa đêm. Kết quả giữ revision và clock generation, chặn mục tiêu khi clock chưa tin cậy. Debug và ASan/UBSan **6/6** mỗi cấu hình. Evidence `build/evidence/ct04-native/`. Source local, chưa commit/push. Tiếp tục CT04.2 để phân bổ theo SOC/BMS/PCC, đổi chiều qua 0 W đã xác minh và kiểm chung trên QEMU. [Technical lịch TOU](docs/architecture/tou-schedule.md) · [Kế hoạch CT04](docs/development/ct04-bess-tou-plan.md).

## CT04.2 phân bổ BESS và xác nhận 0 W CP1/CP2 (30/11/2026)

Thêm allocator theo SOC, BMS, capability, bước W và budget site. Guard giữ scope lease/clock, đối chiếu readback và snapshot effect 0 W trước khi đề xuất hướng mới. Debug **19/19**, ASan/UBSan **13/13**. QEMU ARM64 256 MiB và hai Ethernet **1/1**. Đã xác nhận 0 W sau **125,463 ms**, mẫu sau đó mở sạc **−200 W** theo ngân sách PV lab, effect sau **125,487 ms**. BMS fault, mất health, mất lease và time generation cũ bị chặn. Xả theo lịch giới hạn **500 W** trong budget PCC fixture và cần xác nhận 0 W lại. IPC **40/40** mỗi dịch vụ, LAN **3/3**, WAN phục hồi. RAM thấp nhất **117.820/208.332 KiB (56,6%)**, swap 0. Evidence `build/evidence/ct04-native/` và `build/evidence/qemu-arm64-ct04-bess-tou-256mib/`. Source local tại `e0008b24c57d`, chưa commit/push. Ghi thật, budget composition và HIL còn phạm vi riêng. [Technical](docs/architecture/bess-dispatch.md) · [Kết quả CT04](docs/development/ct04-bess-tou-plan.md#checkpoint-ct042) · [Kế hoạch NB03](docs/development/nb03-northbound-projection-plan.md).

## NB03 projection EVN và Modbus LAN CP1/CP2 (30/11/2026)

Thêm canonical projection EVN, encoder Float32 ABCD, ADU read và listener lab bind LAN. Debug **15/15**, ASan/UBSan **9/9**. QEMU ARM64 256 MiB, hai Ethernet **1/1** với **11** transaction từ master TAP, FC04 IR1–24 trùng từng byte giữa legacy/2026 và P-out **2,5 kW** từ PM5300. Thiếu PCC giữ quality communication_error, gửi zero theo EVN và bật Device_Status. IPv4 WAN từ chối connect, một client frame dở timeout trong khi master đọc tốt. IPC **40/40** mỗi service, LAN **3/3**, WAN phục hồi. RAM thấp nhất **114.872/208.332 KiB (55,1%)**, swap 0. Evidence `build/evidence/nb03-native/` và `build/evidence/qemu-arm64-nb03-evn-lan-256mib/`. TCG wall-clock dừng ở đăng ký net-agent, lượt đạt dùng đồng hồ ảo mặc định. Worktree local trên `e0008b24c57d`, chưa commit/push. Tiếp tục control map EVN và ghép với Runtime cho NB03.2, rồi SolarBK và IEC104 theo kế hoạch. [Technical](docs/architecture/evn-northbound.md) · [Kết quả NB03](docs/development/nb03-northbound-projection-plan.md#checkpoint-evn-projection-và-đọc-lan).

## NB03.2 lệnh EVN và Runtime owner CP1/CP2 (30/11/2026)

Thêm converter dấu PCC, mapping kW/% theo profile, FC01/FC03/FC05/FC06/FC16 và owner commit trong RAM. Debug **22/22**, ASan/UBSan **6/6**. QEMU ARM64 256 MiB, hai Ethernet **1/1**, TAP master **11** giao dịch đọc cơ sở và **39** giao dịch control. FC16 echo trước commit, FC03 giữ policy cũ. Lệnh +12,5 kW thành **−12.500 W** canonical. Đã nhận **6**, commit **4**, hết hạn **1**, revoke khi disconnect **1**. Policy cuối revision **5**, target **−10.000 W**. IPC **56/56** mỗi service, LAN **3/3**, WAN phục hồi. RAM thấp nhất **120.368/208.332 KiB (57,8%)**, swap 0. Evidence `build/evidence/nb03-native/` và `build/evidence/qemu-arm64-nb03-evn-control-256mib/`. Quyền, basis và policy RAM theo fixture. Chưa nối IPC/config production, ghi actuator thật hoặc HIL. Worktree local tại `e0008b24c57d`, chưa commit/push. [Technical](docs/architecture/evn-northbound.md#mapping-điều-khiển) · [Kết quả](docs/development/nb03-northbound-projection-plan.md#checkpoint-evn-control-và-runtime-owner) · [Kế hoạch SolarBK](docs/development/nb03-solarbk-legacy-plan.md).

## NB03 SolarBK.1 gateway header CP1 và QEMU smoke (30/11/2026)

Thêm `solarbk.legacy-v1` FC04 IR0–60 và Unit 100 trên listener LAN lab. Aster `e7dd23d1fc6d` là chuẩn wire. Workbook lệch kiểu IR25–26 và ý nghĩa IR59–60, đã ghi trong technical. Debug **5/5** và ASan/UBSan **5/5** với ba golden và **5.673** cửa sổ, evidence `build/evidence/nb03-solarbk-native/`. QEMU ARM64 256 MiB hai Ethernet đạt **1/1**, **7** giao dịch SolarBK, hồi quy **11** đọc và **39** control EVN. PV **28.000 W**, PCC **−2.500 W**, mất PCC trả 0. IPC **56/56** mỗi service, LAN **3/3**, WAN phục hồi, RAM thấp nhất **111.704/208.332 KiB (53,6%)**, swap 0. Evidence `build/evidence/qemu-arm64-nb03-solarbk-header-256mib/`. Worktree local trên `e0008b24c57d`, chưa commit/push. Tiếp tục SolarBK.2 cho inverter/meter, coverage và full FC04 map. [Technical](docs/architecture/solarbk-northbound.md) · [Checkpoint và bước kế tiếp](docs/development/nb03-solarbk-legacy-plan.md#checkpoint-solarbk1).

## NB03 SolarBK.2 device map CP1 và QEMU smoke (30/11/2026)

Mở FC04 IR0–5649 cho `solarbk.legacy-v1`. Xếp theo device ID với 30 slot inverter, 15 slot meter, trả 0 ở vùng irradiation và báo coverage. Slot giữ metadata khi offline, map đọc điểm theo cửa sổ từ snapshot bất biến. Native Debug **30/30**, ASan/UBSan **9/9**. QEMU ARM64 256 MiB hai Ethernet đạt **1/1**, **14** giao dịch SolarBK và **50** hồi quy EVN. SG33CX code **14**, PM5300 code **38**, import **1.250 Wh**. Mất PCC vẫn giữ code meter, online 0. IPC **56/56** mỗi service, LAN **3/3**, WAN phục hồi, RAM thấp nhất **117.924/208.332 KiB (56,6%)**, swap 0. Evidence `build/evidence/nb03-solarbk-map-native/` và `build/evidence/qemu-arm64-nb03-solarbk-map-256mib/`. Worktree local trên `e0008b24c57d`, chưa commit/push. Kế tiếp SolarBK.3 cho FC03, lệnh và Runtime lease. [Technical](docs/architecture/solarbk-northbound.md) · [Checkpoint và bước kế tiếp](docs/development/nb03-solarbk-legacy-plan.md#checkpoint-solarbk2).

## NB03 SolarBK.3 control chung Runtime CP2 (30/11/2026)

Thêm FC03/FC06/FC16, feature probe HR16–19, lệnh PV/PCS nguyên tử và ghi tách kênh. SitePolicyOwner dùng chung lease/revision cho hai profile. Native Debug **887/887**, ASan/UBSan **22/22**, có kiểm TTL **180 giây** bằng clock tiêm vào. QEMU ARM64 Release 256 MiB, hai Ethernet **1/1**, **14** đọc và **24** điều khiển SolarBK, **11** đọc và **42** hồi quy điều khiển EVN. Commit chung PV **26.000 W** và PCS **−500 W**, FC03 giữ policy cũ cho tới commit. Mất PCS và disconnect xóa target. IPC **72/72** mỗi service, LAN **3/3**, WAN phục hồi, RAM thấp nhất **116.700/208.332 KiB (56,0%)**, swap 0. Evidence `build/evidence/nb03-solarbk-control-native/` và `build/evidence/qemu-arm64-nb03-solarbk-control-256mib/`. Giới hạn PV/PCS trong QEMU là cấu hình mô phỏng. Actuator thật, readback thiết bị và liên động production chưa nghiệm thu. Worktree local trên `e0008b24c57d`, chưa commit/push. Tiếp tục IEC104.1. [Technical](docs/architecture/solarbk-northbound.md#holding-register-và-điều-khiển) · [Checkpoint](docs/development/nb03-solarbk-legacy-plan.md#checkpoint-solarbk3).

## NB03 IEC104.1 mapping và dependency, CP1 đang mở (30/11/2026)

Thêm encoder IEC104 cho EVN legacy và 2026. IOA 1–12 dùng chung projection, 2026 thêm IOA 501 và trạng thái timestamp 101/102. Khóa lib60870-C **2.4.1** theo commit `7a388e3e133999e1ca77ba7521d55d074b7cd2bc`, kiểm SHA-256 trên archive đã tải. Bật dependency bằng `SBK_EDGE_ENABLE_IEC104_LAB=ON`, giới hạn bốn slot CS104. Đã đối chiếu bốn vector payload bằng phép tính độc lập và kiểm cú pháp script. Bộ **7 ca** CTest đã được thêm. Build Debug và ASan/UBSan trên WSL bị automatic approval review từ chối do hết credits trước khi thực thi. Chưa xác nhận compile/link Linux, CTest hoặc ARM64. Worktree local trên `e0008b24c57d`, chưa commit/push. Tiếp theo chạy CP1 rồi tích hợp listener và master trên QEMU. [Technical](docs/architecture/iec104-northbound.md) · [Kế hoạch NB03.3](docs/development/nb03-northbound-projection-plan.md#nb033-iec104).

## NB03 IEC104.1 và IEC104.2 hoàn tất checkpoint QEMU (30/11/2026)

Build WSL tiếp tục được. Dùng filesystem Linux để giải nén dependency, pin lib60870-C 2.4.1. Golden IEC104.1 đạt **7/7** trên Debug, ASan/UBSan và ARM64 user-mode. IEC104.2 thêm listener LAN chỉ đọc, cùng projection với Modbus EVN. Debug toàn bộ **894/894** ở snapshot tích hợp, listener cập nhật đạt Debug **1/1**, ASan/UBSan **8/8** và Clang 19 TSan **1/1**. QEMU ARM64 Release 256 MiB, hai Ethernet đạt **1/1**. Master kiểm **4 GI**, **3 GI âm** và **11** giao dịch đọc Modbus. Có STARTDT/STOPDT, áp tải hai phiên, stale và reconnect. IPC **72/72** mỗi service, WAN phục hồi, LAN **3/3**, RAM thấp nhất **111.424/208.332 KiB (53,5%)**, swap 0. UTC trong guest lấy từ nguồn mô phỏng fixture. Evidence `build/evidence/nb03-iec104-native/` và `build/evidence/qemu-arm64-nb03-iec104-lan-256mib-r4/`. Worktree local trên `e0008b24c57d`, chưa commit/push. [Technical](docs/architecture/iec104-northbound.md#listener-lan-iec1042) · [Checkpoint IEC104.2](docs/development/nb03-northbound-projection-plan.md#checkpoint-iec1042).

## NB03 IEC104.3 codec điều khiển CP1 (30/11/2026)

Thêm giải mã IOA **11–13**, phân biệt kW/% của EVN legacy và 2026, và select gate một slot mỗi phiên có hạn **10 giây**. Golden kiểm signed W, COT, CA/IOA, basis, originator, revision và expiry. Debug **10/10** và ASan/UBSan **10/10** cho codec cùng hồi quy monitoring. Lượt QEMU IEC104.2 vẫn là bài listener chỉ đọc. Tiếp tục nối select/execute vào owner chung và kiểm outcome, quyền ghi cùng cạnh tranh với Modbus. [Technical](docs/architecture/iec104-northbound.md#codec-điều-khiển-iec1043) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#checkpoint-iec1043).

## NB03 IEC104.3 điều khiển LAN qua Runtime CP2 (30/11/2026)

Đã nối select/execute và outcome IEC104 vào SitePolicyOwner dùng chung với Modbus. Debug tập trung **34/34**, ASan/UBSan **34/34**, Clang 19 TSan **2/2**, Debug tích hợp **899/899**. QEMU ARM64 256 MiB hai Ethernet đạt **1/1**. Master TAP kiểm **19 yêu cầu**, commit **4**, thu hồi **1 lệnh chờ** qua STOPDT và xác nhận Modbus đọc **12,5 kW** từ policy đã commit. IPC **96/96** mỗi dịch vụ, LAN **3/3**, WAN phục hồi và RAM thấp nhất **113.152/208.332 KiB (54,3%)**. Lượt đầu hết thời gian chờ host trước guest exit. Lượt đạt giữ deadline guest và dùng watchdog host 180 giây. SolarBK QEMU hồi quy **1/1**, gồm 38 giao dịch SolarBK và 50 giao dịch EVN. Evidence `build/evidence/nb03-iec104-control-native/`, `build/evidence/qemu-arm64-nb03-iec104-control-256mib-r2/` và `build/evidence/qemu-arm64-nb03-solarbk-after-iec104-256mib/`. Worktree local trên `e0008b24c57d`. [Technical](docs/architecture/iec104-northbound.md#codec-điều-khiển-iec1043) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#checkpoint-iec1043).

## NB03 IEC104.4A và nền storage IEC104.4B CP1 (30/11/2026)

Đã thêm encoder `M_ME_TF_1`, giữ CP56Time2a lúc lấy mẫu và giới hạn IOA **1–12**. Codec đạt **12/12** trên Linux Debug, ASan/UBSan và QEMU ARM64 user-mode. SQLite **3.54.1** đã khóa và test WAL/FULL đạt **2/2** trên cả ba môi trường. Evidence `build/evidence/nb03-iec104-archive-native/`. Worktree local trên `e0008b24c57d`, chưa commit/push. Kế tiếp là storage owner có quota, retention và cursor bền vững, rồi QEMU end-to-end cho replay. [Technical](docs/architecture/iec104-northbound.md#asdu-lịch-sử-iec1044a) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#nền-storage-iec1044b).

## NB03 IEC104.4B–4C kho lịch sử và reboot CP1/CP2 (30/11/2026)

Đã thêm storage owner SQLite WAL/FULL, schema v1 với identity/CA, quota số mẫu/page và volume riêng. Worker giữ batch tối đa 16 mẫu, expire theo UTC và commit cursor sau ACK APCI. Native Debug **16/16**, ASan/UBSan **16/16**, kho ARM64 user-mode **4/4**. QEMU ARM64 256 MiB, hai Ethernet, **2/2 boot**. Từ chối batch vượt quota bảy record, xóa một mẫu quá 10 ngày, giữ cursor 2 khi ngắt TCP trước ACK của mẫu 3, gửi lại mẫu 3 khi reconnect. Boot mới mở cùng image ext4 16 MiB ở cursor 3, master nhận mẫu 4–7 và cursor chốt 7. IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3**, WAN phục hồi, RAM khả dụng tối thiểu **112.336 KiB**. Kịch bản kiểm cuối chờ commit trước STOPDT. Evidence `build/evidence/iec104-archive-store-native/` và `build/evidence/qemu-arm64-iec104-archive-ack-256mib-r2/`. Worktree local trên `e0008b24c57d`, chưa commit/push. Tích hợp Connector production, UTC thật và nghiệm thu mất nguồn eMMC còn mở. [Technical](docs/architecture/iec104-northbound.md#replay-và-cursor-iec1044c) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#triển-khai-kho-và-replay-iec1044b4c).

## NB03 IEC104 phục hồi WAL và ACK đến muộn CP1/CP2 (30/11/2026)

Sửa store và worker để ACK đến sau retention kết thúc ở `expired`, giữ cursor và tiếp tục từ mẫu còn hiệu lực. Debug **7/7**, ASan/UBSan **7/7**, ARM64 user-mode **5/5**. QEMU ARM64 256 MiB hai Ethernet đạt **2/2 boot** với `--archive-crash`. Sau SIGKILL, DB chính có cursor **0** và WAL **32.992 byte**. Boot sau khôi phục cursor **3** từ cùng đĩa, gửi mẫu **4–7** và lưu cursor **7**. Replay ghi **56 KiB** và **112 KiB** trên đĩa ảo tương ứng hai boot. RAM tối thiểu **107.376 KiB**, IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3**, WAN phục hồi. Lượt đầu dừng ở ca lấy mẫu PCS **−200 W**, lượt đạt giữ điều kiện này. Evidence `build/evidence/iec104-archive-expiry-native/` và `build/evidence/qemu-arm64-iec104-archive-crash-256mib-r2/`. Worktree local trên `e0008b24c57d`, chưa commit/push. Nghiệm thu mất nguồn eMMC và tích hợp Connector production còn mở. [Technical](docs/architecture/iec104-northbound.md#replay-và-cursor-iec1044c) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#phục-hồi-wal-và-ack-đến-muộn).

## NB03 Connector IEC104 và archive CP1/CP2 (30/11/2026)

Chuyển listener và worker vào thư viện IEC104, thêm executable `sbk-edge-connector` làm owner của listener/DB. Config v1 kiểm LAN, station, giới hạn DB và retention. Schema archive hiện tại được mở lại trực tiếp. Debug **20/20** và ASan/UBSan **20/20**, gồm ca Connector nhận snapshot mới và lưu vào SQLite. QEMU ARM64 **256 MiB**, hai Ethernet WAN/LAN, đạt **2/2 boot**. Hai boot nhận **15** và **14** snapshot từ adapter pipe cách ly, đều từ chối snapshot trùng. Boot đầu SIGKILL Connector tại cursor **3**. Boot sau giữ cursor **3** từ WAL và gửi mẫu **4–7**. IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3**, WAN phục hồi, RAM tối thiểu **109.232 KiB**, peak PSS Connector **2.620 KiB**. Hồi quy control trên listener dùng chung đạt **1/1 QEMU** với **19** yêu cầu, **4** commit và **1** thu hồi. Evidence `build/evidence/iec104-connector-native/`, `build/evidence/qemu-arm64-iec104-connector-256mib/` và `build/evidence/qemu-arm64-iec104-control-after-connector-256mib/`. Worktree local trên `e0008b24c57d`, chưa commit/push. Nguồn snapshot production từ IPC Runtime và packaging Connector còn mở. [Technical](docs/architecture/iec104-northbound.md#iec104-trong-connector) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#connector-sở-hữu-listener-và-kho-iec104).

## NB03 snapshot Runtime qua ZeroMQ vào Connector CP1/CP2 (30/11/2026)

Runtime Read v1.1 cấp snapshot EVN bằng `telemetry.evn.read`. Connector dùng khóa CURVE riêng, chỉ được đọc telemetry, và giữ timestamp monotonic cùng quality từ Runtime. CMake đóng gói executable ARM64 đã strip cùng config mẫu. Chạy CP1 Linux Debug **47/47** ca IPC và **2/2** ca Connector subprocess. CP2 QEMU ARM64 **256 MiB**, đúng **hai Ethernet WAN/LAN**, đạt **2/2 boot** bằng executable từ gói. Runtime và Connector chạy riêng. Connector nhận **10** và **11** snapshot qua IPC, từ chối feed trực tiếp ở cả hai boot. Boot đầu gửi lại mẫu 3 khi mất TCP trước ACK và lưu cursor **3**. Boot sau khôi phục cursor **3** từ WAL trên cùng đĩa ext4, gửi mẫu **4–7** và lưu cursor **7**. LAN master đọc được, WAN master bị từ chối, WAN phục hồi sau khi bỏ lease. RAM khả dụng tối thiểu **111.384 KiB**, peak PSS Connector **5.995 KiB**. Evidence `build/evidence/iec104-connector-ipc-native/` và `build/evidence/qemu-arm64-iec104-connector-ipc-256mib/`. Bước trên board thật còn cần nối publisher của vòng poll thiết bị, chốt ABI và cấu hình triển khai service. Worktree local trên `e0008b24c57d`, chưa commit/push. [Technical](docs/development/ipc-query-transport.md#đọc-snapshot-telemetry-evn) · [Checkpoint](docs/development/nb03-northbound-projection-plan.md#snapshot-runtime-qua-zeromq-vào-connector) · [Đóng gói](packaging/README.md#connector-arm64-cho-qemu).

## NB03 Connector phục hồi khi Runtime restart CP1/CP2 (30/11/2026)

Tiếp tục theo quyền tự động triển khai đã giao. Sửa endpoint telemetry để yêu cầu HardwareViewEnvelope `running`/`degraded` và epoch khớp snapshot. Regression trước sửa tái hiện cả ba nhánh chưa chạy, sai epoch và đã dừng. Connector thêm diagnostic `ipc_epoch_changes`; hai test subprocess kiểm snapshot/SQLite và Runtime crash/reconnect. Full Debug trên source cuối đăng ký **903 ca**, **902 đạt**, **1 skip**, **0 lỗi**. Ca skip là VPN credential lab chưa bật. ARM64 Release build và gói Connector đạt. QEMU **256 MiB**, hai Ethernet WAN/LAN, đạt **2/2 boot**, mỗi boot SIGKILL riêng Runtime trong khi Connector giữ process, chuyển dữ liệu hết hạn sang INVALID rồi nhận epoch mới, sequence **1**, đọc lại **3,5 kW**. Archive phục hồi cursor **3** từ WAL và chốt **7** ở boot sau. IPC **72/72** mỗi dịch vụ mỗi boot, LAN **3/3**, WAN phục hồi. Trong bài tải, RAM khả dụng thấp nhất **111.028 KiB**, peak PSS Connector **5.882 KiB**. Evidence `build/evidence/iec104-connector-recovery-native/` và `build/evidence/qemu-arm64-iec104-connector-recovery-256mib-r3/`. `source-inputs.sha256` và SHA-256 gói đã kiểm lại. Các lượt đầu sửa guard để nhận `degraded` và sửa kỳ vọng test theo giá trị projection sau điều khiển. Worktree local trên `e0008b24c57d`, chưa commit/push/CI. Chưa chạy sanitizer ở checkpoint này; board/HIL, UTC thật, provisioning service và publisher từ vòng poll production còn mở. [Technical](docs/development/ipc-query-transport.md#đọc-snapshot-telemetry-evn) · [Kế hoạch và kết quả](docs/development/nb03-connector-runtime-recovery-plan.md).

## Runtime sở hữu polling thiết bị và cấp telemetry CP1/CP2 (30/11/2026)

Theo yêu cầu tự động triển khai, đã thêm `DevicePolling` trong Runtime, đọc config v1, sở hữu pool RTU/TCP và dùng decoder/profile canonical hiện có. Runtime dựng telemetry từ register, xuất qua ZeroMQ cho Connector. Simulator có mode chỉ phục vụ register. Đã kiểm config sai, identity probe, descriptor RS485, từ chối owner thứ hai và telemetry dựng sẵn. CP1 **5/5**. CP2 full Debug **904 đạt**, **1 skip** trên **905 ca**, ca skip là credential lab chưa bật. Hồi quy cuối sau chỉnh thứ tự clear slot/join owner đạt **5/5**. ASan/UBSan **1/1** và Clang 19 TSan **1/1** với halt-on-error. QEMU ARM64 Release **256 MiB**, hai Ethernet WAN/LAN, đạt **1/1** trên source cuối. Master ngoài guest qua TAP kiểm tám pha live, lỗi/phục hồi PCC, WAN down/up, thiết bị không phản hồi và Runtime kill/restart. P-out **2,5 kW**, production **29,7 kW**, **25** request TCP, **1** identity reject. Bus timeout giữ quarantine tới khi Runtime mở lại owner. Connector giữ process, nhận epoch mới và archive ghi dữ liệu từ poll. Tại các điểm đo, RAM khả dụng thấp nhất **110.152 KiB**, PSS Runtime **6.495 KiB**, Connector **5.758 KiB**. Evidence `build/evidence/runtime-device-polling-native/` và `build/evidence/qemu-arm64-runtime-polling-256mib-final/`, source manifest và checksum đã kiểm. Worktree local trên `e0008b24c57d`, chưa commit/push/CI. Driver/thiết bị thật, bootstrap/provisioning và config owner production, capacity tối đa/HIL còn mở. Tunnel tiếp tục để sau. [Technical](docs/development/runtime-device-polling.md) · [Checkpoint](docs/development/runtime-device-polling-plan.md#kết-quả-ngày-30112026).

## Manager polling MRP1–MRP4 CP1/CP2 (30/11/2026)

Theo quyền tự động lập kế hoạch/sửa code/kiểm thử, đã thêm logical polling v1 và catalog ID/revision, `PollingConfigOwner` trong cùng Manager, store file `devices.json` có CAS/confirmed/recovery, capability `manager.polling.v1`, Runtime applier/foreground và supervisor development có restart budget. Config logical tách physical PTY binding. Gói CMake `RuntimeService`, `GatewayDevelopment` và `Connector` giữ production guard. [Technical](docs/development/manager-runtime-polling.md) · [Kế hoạch/evidence](docs/development/manager-runtime-polling-plan.md).

CP1 owner/validator **3/3**, Manager codec/transport **54/54**. Full Debug baseline **911 đạt, 1 skip trên 912 ca**, ca skip là VPN credential lab chưa bật. Review sau baseline tái hiện retry attempt hết hạn; sửa clear owner/restart và kiểm deadline sau RPC. Regression trước sửa fail, sau sửa owner/apply **4/4**, ba process integration **3/3**. ASan/UBSan cuối đạt bảy ca và một foreground case chạy lại sau sửa fixture cách ly cổng, tổng scope **8/8**; TSan **8/8**, foreground isolation chạy đồng thời ASan/TSan **1/1** mỗi variant. Không gắn full-suite baseline với toàn bộ source cuối.

QEMU ARM64 Release **256 MiB**, đúng hai Ethernet WAN/LAN, binary từ package đạt **2/2 boot** sau sửa deadline. Cùng data image giữ revision **4**, boot ID đổi, PTY cấp lại. Master ngoài guest đạt **13 pha**, telemetry **2,5 kW**, WAN deny và WAN down/up. Tại điểm đo, RAM khả dụng tối thiểu **100.596 KiB**, sampled PSS Manager **7.744 KiB**, Runtime **7.197 KiB**, Connector **5.798 KiB**, supervisor Python development **12.220 KiB**, không swap/OOM. Evidence `build/evidence/manager-runtime-polling-native/` và `build/evidence/qemu-arm64-managed-polling-256mib-expiry/`. Worktree trên `e0008b24c57d`, chưa commit/push/CI. Board/HIL, init/hardening, startup dependency theo zone và factory reset polling participant còn mở. Tunnel để sau.

## Startup LAN và reset polling CP1/CP2 (30/11/2026)

Người dùng yêu cầu tự động hoàn thiện startup theo mạng và factory reset polling, test QEMU 256 MiB/hai Ethernet WAN/LAN, tunnel hoãn. Đã viết [plan](docs/development/startup-polling-reset-plan.md) và [technical](docs/development/startup-polling-reset.md). Supervisor thêm dependency/LAN gate và durable maintenance, Manager dùng polling reset participant/journal trong cùng factory reset coordinator. Không tăng cap bốn generation; thêm GC/retry bounded khi capacity. Native owner đầu **6/6**, supervisor **1/1**, process reset đạt; review Manager kill trước release đạt **7/7**. Có log lỗi capacity trước sửa.

Full Debug baseline **916 đạt, 1 skip trên 917 ca**. Source C++ cuối sau review bootstrap/slot đạt **10/10** ca liên quan, ASan/UBSan **9/9**, TSan **9/9** halt-on-error. Supervisor adoption bổ sung chờ PID/start-time cũ thoát trước start Manager/proof quiesced; regression supervisor **1/1** và process reset **1/1** đạt. Lượt adoption chỉ sửa Python, tái dùng subset không liên quan; hai case lifecycle chạy lại đạt **2/2** mỗi sanitizer. Không gắn baseline full Debug với toàn bộ source cuối.

Gói cuối có script adoption tại `build/evidence/qemu-arm64-startup-polling-reset-256mib-adoption/` đạt **2/2 boot, 15 pha**, QEMU ARM64 256 MiB/hai Ethernet WAN/LAN, không swap/OOM. Connector restart count **0** mỗi boot. Reset site/network+polling về cùng epoch mới/revision **1**, kill Manager trước release vẫn phục hồi và epoch giữ qua reboot. LAN đọc **2,5 kW**, WAN deny/down/up đạt. Min MemAvailable tại điểm đo **101.024 KiB**, sampled PSS Manager/Runtime/Connector/supervisor lần lượt **7.703/7.197/5.789/13.025 KiB**. Checksum hai gói và source input manifest đã kiểm. Native evidence `build/evidence/startup-polling-reset-native/`. Source local trên `e0008b24c57d`, chưa commit/push/CI. Scope config giữ keys/hardware/catalog/binding/archive; reset toàn sản phẩm, GPIO 10 giây, HIL/eMMC power-cut và production init còn mở. Tunnel hoãn.

## Review startup/reset polling CP1/CP2 (30/11/2026)

Người dùng tiếp tục ủy quyền tự động rà soát/sửa startup mạng và factory reset polling, QEMU 256 MiB/hai Ethernet WAN/LAN, tunnel để sau. [Review và evidence](docs/development/startup-polling-reset-review-2026-11-30.md), [technical](docs/development/startup-polling-reset.md). Sửa supervisor validation luôn chạy với Python optimized, bounded input/marker, một deployment owner, durable marker lỗi phải teardown, log/readiness đúng nguồn và confirmed fallback. Manager bind operation/token/lease, không xác nhận reset mới bằng completed cũ; polling completion có reserved slot/generation để không mở fence mới; retry pending không crash và bootstrap chờ publication. Không đổi schema/protobuf/dependency.

Regression trước sửa tái hiện lỗi; sau sửa owner/environment **8/8**, supervisor review **9/9**, supervisor cũ **1/1**, process fault-secondary/retry/restart/reset lần hai **1/1**. Full Debug source cuối **919 đạt, 1 skip trên 920**, không failure; ASan/UBSan và Clang 19 TSan subset **12/12** mỗi loại, halt-on-error. ARM64 Release build đạt. Native evidence `build/evidence/startup-polling-reset-review-native/`.

QEMU `build/evidence/qemu-arm64-startup-reset-review-256mib-r1/` đạt **2/2 boot, 19 pha**, RAM 256 MiB/hai Ethernet WAN/LAN. Master LAN **2,5 kW/quality 0** mọi pha, WAN deny/down/up, LAN mất/khôi phục, Connector fallback restart và reset hai lần đạt. Epoch cuối/revision **1** giữ qua reboot. Connector restart do injection **1/0** hai boot, không có restart ngoài số này. Min sampled MemAvailable **107.432 KiB**, sampled max PSS Manager/Runtime/Connector/supervisor **7.662/7.207/5.793/13.501 KiB**; không swap/OOM, không là hard reservation. Checksum hai gói và **223 input** đã khớp source; verification JSON/source manifest ở native evidence. Scope review hoàn tất; bước tiếp theo là checkpoint Git/CI nếu yêu cầu rồi trở lại roadmap P0, không tự mở tunnel/board. Source local trên `e0008b24c57d`, chưa commit/push/CI trong lượt này; board/GPIO/eMMC power-cut/production init còn mở.

## Git/CI startup/reset polling (30/11/2026)

Người dùng yêu cầu commit/push startup mạng và factory reset polling, theo dõi CI và tự sửa nếu chưa pass. [Kế hoạch/checkpoint](docs/development/startup-polling-reset-git-ci-2026-11-30.md). Remote trước đó ở VP02 `e0008b24c57d`, nên commit bao gồm dependency source/build/test đã phát triển cho polling/IPC/Connector/archive và technical docs tương ứng. Giữ ngoài AGENTS, đề xuất UI và user manual. Thêm job native gateway integration bật RTU/TCP/IEC104/archive, pin source libmodbus 3.1.10/SHA-256 và helper build vào DESTDIR riêng; TSan chạy thêm nhóm reset worker/supervisor. Helper và syntax/YAML đạt; nhóm gateway với libmodbus source mới đạt **13/13**, 113,07 giây, evidence `build/evidence/startup-reset-git-ci/`.

Đã push source **354f35c38ad6bde76881f011b7178721fcc3dbbd** lên `main`, remote SHA khớp. [GitHub run 46426584590](https://github.com/test2012vnz/sbk_linux/actions/runs/46426584590) **success 6/6 job**: gateway **13/13**; Debug/Release/ASan mỗi job **888 đạt, 5 skip trên 893**; TSan **307/307 + 9/9**; IPsec lab **11/11**. Không failure, không cần sửa code sau push. Skip optional được liệt kê trong checkpoint, không nhận là test đạt. Log/metadata/test-summary lưu cùng evidence local. Ghi kết quả bằng commit chỉ Markdown `[skip ci]`, không chạy lại matrix cho docs. Scope commit/CI hoàn tất; không mở rộng tunnel/board, QEMU evidence trước vẫn 2 boot/19 pha. Bước tiếp theo trở lại roadmap P0 theo yêu cầu tiếp theo.

## Provisioning và quyền service CP1 (30/11/2026)

Người dùng yêu cầu tự động triển khai kế hoạch tiếp theo: provisioning idempotent và phân quyền service, config vẫn bằng file, QEMU 256 MiB/hai Ethernet WAN/LAN, không mở tunnel. [Plan](docs/development/gateway-provisioning-permissions-plan.md), [technical](docs/development/gateway-provisioning-permissions.md). Thêm provisioner root có manifest/lock/identity/default-preserve/immutable key/atomic no-replace/descriptor walk; supervisor drop UID/GID/groups/caps, no-new-privileges và environment allowlist. IPC opt-in 0750/0660 giữ private key 0700/0600 từng UID và CURVE/role; marker root-owned group-read cho Manager. Native kiểm ba UID; QEMU thêm UID net-agent, CAP_NET_ADMIN/NET_RAW/NET_BIND_SERVICE và inherited init-netns FD kiểm type/identity thay quyền ptrace. Không đổi config/protobuf/store schema hoặc production guard.

Native evidence `build/evidence/gateway-provisioning-permissions-native/`: provisioner **6/6**, credentials **2/2**; Debug/ASan/TSan CP1 **31/31** mỗi loại trước fixture umask/env cuối. Strict umask cuối **1/1**, ASan/UBSan và TSan cuối **6/6** mỗi loại; full Debug source cuối **924 đạt, 1 skip trên 925**, 204,83 giây, không failure. QEMU r1/r2 fail closed tại fixture permissions và init-netns proof, đã sửa cùng scope; r3 **2/2 boot, 19 pha**, UID riêng cho cả bốn service, net-agent capability chính xác **0x3400**, không SYS_ADMIN/SYS_PTRACE. Mỗi boot bốn thao tác file ngoài quyền bị kernel từ chối; identity giữ qua reset/reboot, epoch/revision **1**, LAN **2,5 kW/quality 0**, WAN deny/down/up và LAN restore đạt.

QEMU `build/evidence/qemu-arm64-service-permissions-256mib-r3/`: RAM **256 MiB**, hai Ethernet WAN/LAN, không swap/OOM. Min sampled MemAvailable **95.304 KiB**, max sampled PSS Manager/Runtime/Connector/supervisor **7.711/7.293/5.741/13.334 KiB**, không là hard reservation. Checksum hai package/**227 input** khớp; net-agent stripped đối chiếu guest hash và pin bổ sung namespace source, verification JSON/source manifest ở native evidence. CP2 chốt development; CI workflow thêm root gate permissions nhưng chưa commit/push/hosted CI trong lượt này. Source local trên `7be9156`, giữ thay đổi người dùng ngoài scope. Không tự migrate layout root cũ hoặc chốt production/board. Kế tiếp health của apply/telemetry, sau đó time service/OTA; tunnel hoãn.

## Health config apply/telemetry CP1 (30/11/2026)

Người dùng duyệt bước health tiếp theo; [plan](docs/development/service-health-plan.md), [technical](docs/development/service-health.md). Reporter opt-in Manager/Runtime/Connector tách process/listener ready khỏi health hiện tại; full config ACK, PCC age/quality, RPC, archive/time source. Supervisor validate stdout/version/sequence/clock/check bounds, scope typed khớp Manager → Runtime → Connector và generation-bound observed window; `trial_candidate` chưa confirm OTA. Fallback vẫn phục vụ nhưng config_current false, Manager treo không dừng polling local, Runtime treo làm Connector INVALID. Không đổi protobuf/config store schema hoặc production gate.

Native evidence `build/evidence/service-health-native/`: CP0 **4/4**, CP1 **7/7**, ASan/UBSan **7/7**, TSan **7/7** trước review binding; source có typed scope/biên clock cuối **4/4**, ARM64 Release đạt. Full Debug cuối **928 đạt, 1 skip trên 929**, 267,83 giây, không failure; ASan/UBSan cuối **6/6**, TSan cuối **6/6**, halt-on-error. QEMU r1 host master hết hạn startup 90 giây sau fault guest; r2 tăng riêng master startup wait 180 giây, giữ mọi gate DUT/RAM và watchdog host.

Chốt CP2 QEMU `build/evidence/qemu-arm64-service-health-256mib-r2/`: **2/2 boot, 19 pha**, RAM 256 MiB/hai Ethernet WAN/LAN/UID riêng. Manager stall thu hồi candidate nhưng giữ polling/process; Runtime stall cho IEC104 INVALID rồi restart phục hồi. **17 pha** healthy/candidate/scope-consistent, **2 pha** fallback degraded/candidate false vẫn đọc 2,5 kW; window test 500 ms phải tích lũy lại sau fault/PID/generation/reset. Không swap/OOM, MemAvailable min sampled **98.784 KiB**, PSS max sampled Manager/Runtime/Connector/supervisor **7.811/7.252/5.797/14.035 KiB**, không là hard reservation. Hai reset, identity/epoch/revision **1** qua reboot, WAN deny/down/up và LAN restore đạt; checksum hai gói và **235 input** khớp, verification JSON/source manifest ở native evidence.

Scope development hoàn tất, source local trên `7be9156`, chưa commit/push/hosted CI mới, giữ thay đổi người dùng ngoài scope. `trial_candidate` chưa bind OTA job/release/slot/boot attempt/migration hoặc nghiệm thu board. Kế tiếp time service/UTC-RTC-NTP rồi OTA theo roadmap; tunnel tiếp tục hoãn.

## Time service CP0–CP2 (30/11/2026)

Người dùng duyệt time service và tiếp tục ủy quyền tự lập kế hoạch/triển khai/kiểm lỗi theo roadmap đến khi có lệnh dừng hoặc hết quota. [Plan](docs/development/time-service-plan.md), [technical](docs/development/time-service.md). Đã có core policy/CSV/immutable snapshot, Linux read-only clock/RTC/chronyc worker deadline300ms/cap2048, Manager coordinator và IPC opt-in manager.time.read.v1 tag56/57/role32, Connector UTC reader riêng và health time scope. Không set clock/RTC hoặc daemon host; fixture lab tạo fault ảo. Policy/config vẫn file JSON; manual/SCADA writer và real chronyd image/board còn mở.

CP0 core ban đầu8/8; sau subprocess regression9/9, codec feature/schema/health đạt, gateway-time-service-process đạt83,65s. Ca role riêng ban đầu fail fixture thiếu umask0177 (không là bypass auth), đã sửa fixture và chạy lại role đạt; đang chạy lại integration với strict config và duplicate-sequence guard. ARM64 Release build đang chạy; chưa nhận CP2/QEMU/sanitizer/CI pass. QEMU giữ256MiB/hai Ethernet WAN/LAN, tunnel hoãn; source local trên7be9156, chưa commit/push. Bước sau: hoàn tất CP2 rồi trở lại OTA health integration theo roadmap.

Chốt CP2 sau đoạn CP0 trên: strict config/duplicate guard cuối2/2; ASan/UBSan14/14 và Clang19 TSan14/14 halt-on-error. Full Debug941 ca có939 đạt/1 skip/1 lỗi test build graph thiếu dependency alias time; sửa riêng harness và build-variant-contract đạt1/1, hợp nhất940 đạt/1 skip; không lặp full suite cho thay đổi harness. ARM64 Release đạt. QEMU r1 peer DHCP NAK do clocks host/icount khác tốc độ; r2 wall-clock không đạt registration; r3 cấu hình lease riêng10 phút vượt watchdog360s, giữ2 phút các scenario khác, không đổi app guard.

QEMU r3 **2/2 boot,19 pha**,17 candidate/2 degraded fallback; virtual time faults/history pause/health/restart/RTC window đạt, UID riêng, WAN/LAN/reset và identity/config epoch/revision1 qua reboot. Min sampled MemAvailable98.680KiB, PSS max Manager/Runtime/Connector/supervisor7.962/7.288/6.986/14.176KiB, không swap/OOM, không là reservation. Hai tarball và244 input rows còn tồn tại khớp; scratch inputs đã cleanup ghi riêng. [Evidence/chốt scope](docs/development/time-service-plan.md#cp2-thực-chạy). Workflow có thêm root time integration gate nhưng chưa commit/push/hosted CI. Real chronyd/NTP/RTC/manual writer/HIL, real suspend transport resume và history clock-generation metadata chưa nghiệm thu. Tiếp tục tự động OTA U1 theo [plan](docs/development/ota-trial-health-plan.md); tunnel hoãn.

## OTA U1 CP0/CP1 (30/11/2026)

Tiếp tục theo ủy quyền tự lập kế hoạch/sửa/kiểm lỗi; mục tiêu tự động đang active tới quota/lệnh dừng. [Plan](docs/development/ota-trial-health-plan.md), [technical](docs/development/ota-trial-health.md). Thêm core TrialHealthGate single-owner/noncopyable, binding job/release/slot/attempt/boot/hardware/config/data, sequence/age/gap/graph, fixed MONOTONIC/BOOTTIME baseline và deadline terminal. Eligibility không phải mark-good, không có side effect hoặc endpoint giả. Core không link Runtime/Connector, không đổi wire/config/archive schema; actor/backend authentication/manifest admission/journal chưa triển khai.

`build/evidence/ota-u1-trial-health/` Debug9/9 và ASan/UBSan9/9 halt-on-error, ARM64 Release library build đạt. Không chạy lại full941, không nhận QEMU time pass là OTA pass. Source local chưa commit/push/CI. Bước tiếp theo [U2.1 journal boot trial](docs/development/ota-trial-journal-plan.md), rồi U2.2 owner/backend: persist intent, current-context/deadline recheck và reconcile sau mất ACK/crash; không lưu eligibility qua reboot. Giữ256MiB/hai Ethernet, tunnel/board hoãn, bảo toàn thay đổi người dùng ngoài scope.

## OTA U2.1 journal CP0/CP1 (30/11/2026)

Mục tiêu tự động active, phạm vi theo [plan](docs/development/ota-trial-journal-plan.md), [technical](docs/development/ota-trial-journal.md). Thêm TrialJournal file JSON/checksum cap8192, root riêng/flock, explicit idle bootstrap, immutable CAS revision, trial/confirm/rollback intent/receipt và fsync publication. Không persist health/eligibility hoặc đổi deadline origin khi restart. Dùng DurableFiles PL06, không thêm DB/Manager catalog, không block device; chưa thực thi Backend action.

Nhóm đầu23/23; review cached valid replay/missing current tái hiện2/2 trước sửa rồi thêm last-verified/exact pending watermark và fenced mutator. Source cuối Debug38/38 (25 OTA+13 DurableFiles), ASan/UBSan25/25 halt-on-error, ARM64 Release update_state build đạt. SIGKILL bootstrap và active trước/sau rename phục hồi đúng authoritative record; không là eMMC power-cut/real A/B. Evidence `build/evidence/ota-u21-trial-journal/`, source-inputs.sha256; không lặp full matrix hoặc TSan cho serial component. Chưa chạy journal trên QEMU, commit/push/hosted CI mới.

Kế tiếp [U2.2 confirmation owner/UpdateBackend](docs/development/ota-confirmation-owner-plan.md): durable intent trước action, kiểm lại expiry/current context sau I/O, reconcile lost ACK/crash và chỉ xác nhận effect thật từ Backend; nối actual supervisor health rồi QEMU256MiB/hai Ethernet. Signed bundle/RAUC/real boot/data migration còn ở các gate tiếp theo, tunnel/board hoãn. Giữ thay đổi người dùng ngoài scope.

## OTA U2.2A confirmation owner CP0/CP1 (01/12/2026)

Theo ủy quyền tự động đang active; [plan](docs/development/ota-confirmation-owner-plan.md), [technical](docs/development/ota-confirmation-owner.md). Owner nối health gate/journal với Backend contract: durable intent trước effect, lease/deadline/context recheck sau I/O, receipt mới xác nhận terminal, bounded retry/backoff, explicit boot attempt mới. Review sửa pending bị báo waiting_health và rollback đến trong cooldown bị rơi; regression trước sửa có log.

Evidence `build/evidence/ota-u22-confirmation-owner/`: Debug63/63 (50 OTA+13 DurableFiles), strict ASan/UBSan50/50 và ARM64 Release update_state build đạt. Không chạy full matrix hoặc TSan cho serial component; chưa actual-service/QEMU OTA/RAUC/real A/B. Chưa commit/push/CI mới. Kế tiếp B1 adapter health typed từ service thật, B2 lab executable/file Backend và CP2/QEMU256MiB/hai Ethernet; tunnel/board hoãn. Giữ thay đổi người dùng ngoài scope.

## OTA U2.2B1 service health CP0/CP1 (01/12/2026)

Tự lập kế hoạch/triển khai theo ủy quyền active, [plan](docs/development/ota-confirmation-owner-plan.md), [technical](docs/development/ota-service-health.md). Manager bổ sung typed site/hardware identity, Runtime hardware, Connector archive schema/station/profile; supervisor giữ producer sequence và process instance. Development C++ adapter kiểm expected binding/cross-service scope, TTL từ min original sample, duplicate/partial progress không renew, replay/negative thu hồi probation, PID/graph đổi tích lũy lại. Metadata extraction/probe không là admission hoặc confirm OTA.

Evidence `build/evidence/ota-u22-service-health/`: source cuối Debug13/13, ASan/UBSan12/12 halt-on-error; actual Manager/Runtime/Connector riêng UID, process1/1,82,24 giây (không skip),7 pha healthy/2 fallback bị chặn và4 fault time/stall, hai reset/restart. Review tái hiện2 lỗi check false mới bị bỏ qua và unknown scope được nhận, sau sửa regression đạt. ARM64 Release adapter/Manager/Runtime/Connector compile đạt. Giữ contract IPC/config/archive layout, không thay clock/mạng host. Chưa full Debug/TSan/QEMU/package cho scope mới; chưa commit/push/CI mới, giữ file người dùng ngoài phạm vi. Kế tiếp B2 file Backend + updater development process/health pipe, lost ACK/restart/receipt rồi CP2/QEMU256MiB hai Ethernet WAN/LAN; tunnel/board/real A/B hoãn. Mục tiêu tự động còn active.

## OTA U2.2B2 updater/file Backend CP1 (01/12/2026)

Theo quyền tự động active; [plan](docs/development/ota-confirmation-owner-plan.md), [technical](docs/development/ota-file-backend.md). Backend ledger độc lập/checksum/fingerprint/lease/context trước rename marker, idempotent receipt/reconcile và fallback boot model. Updater development dùng clock/bootID thật, private roots/anonymous health pipe/strict bounds/EOF/cancel, UID21005/cap rỗng; fault86 sau effect để kiểm mất ACK. Review sửa seen-storage bị mất sau corrupt/delete và log stable_ms50ms làm đầy pipe4096. Không thay journal v1 hoặc IPC/protocol/schema persistent service.

Evidence `build/evidence/ota-u22-file-backend/`: final-test Debug14/14 (13 Backend+1 process gồm6 scenario), strict ASan/UBSan14/14, actual gateway1/1,101,25 giây (stall Manager/invalid time chặn, full probation sau recover, fault86/restart exact receipt/zero second dispatch). ARM64 Release app build; runner mode --ota-confirmation/UpdateDevelopment/package/CI definition đã có. Chưa nhận QEMU/full CP2/hosted pass. CP2 full Debug remainder và QEMU2boot256MiB/hai Ethernet đang chạy, source freeze; chỉ docs được cập nhật khi job active. Không commit/push, không board/tunnel/real A/B. Sau CP2 trở lại signed manifest/RAUC/boot pipeline/migration pairing theo roadmap, mục tiêu tự động vẫn active.

## OTA U2.2B2 CP2 confirmation development (01/12/2026)

[Technical/evidence](docs/development/ota-file-backend.md#chốt-cp2-confirmation-development), `build/evidence/ota-u22-file-backend/cp2-verification.json`. Native aggregation1019 registered:1018 pass/1 skip VPN optional/0 fail;14 focused+actual gateway tái dùng và1004 remainder chạy một lần654,64s. C++ giữ nguyên sau baseline; fixture QEMU-only nhánh reboot sửa restore LAN/chờ Connector stopped sau lỗi r1 `/proc/None/status`. r2 hủy có chủ đích để bổ sung wait, r3 source cuối pass2/2boot19pha256MiB/hai Ethernet WAN/LAN.

Actual trial bị Manager stall/time invalid chặn; recover probation, fault86 sau durable marker, restart và bootID mới giữ operation/Backend revision2/journal3, zero confirm dispatch trên resume. Identity/config epoch/revision1, WAN deny/LAN permit/reset/UID/capability vẫn đạt. Min sampled MemAvailable101748KiB, sampled PSS max Manager/Runtime/Connector/supervisor/updater8041/7251/7102/14211/1984KiB, không là reservation.263 input rows+87 build package rows+2 tarball SHA khớp;20 cleaned scratch paths không claim verify. Backend13 unit và process7 scenario Debug/ASan cuối đạt; case rollback request/cooldown/pending/same-boot rejection/restart thay process6 case cũ trong aggregate, không lặp full suite. No TSan mới cho serial updater, CI YAML local parse đạt, chưa commit/push/hosted CI.

Đây là confirmation file model qua guest reboot, không là install/RAUC/rootfs A/B hoặc positive QEMU fallback. Positive new-boot rollback chỉ unit model; real slot/software/data pairing/HIL/power-cut còn mở. [Kế hoạch U3](docs/development/ota-release-admission-plan.md) đã khảo sát nguồn RAUC chính thức, chỉ ra Mark API thiếu opID/deadline cần privileged-effect spike; chưa pin dependency hoặc sửa source U3. Mục tiêu tự động P0 tiếp tục active, tunnel/board hoãn và giữ thay đổi người dùng ngoài scope.

Source manifest35 input của B2 SHA `a0af8e96c1e832c6dced05c6f4ab5b8c8a652c452a6a436e9816fbd7cbb760f6` verify35/35; artifact checksums/native aggregation final/QEMU verification ở cùng evidence. Mọi process build/test trong checkpoint này đã kết thúc và được thu kết quả.

## OTA U3A/B release metadata và RAUC host CP1 (01/12/2026)

Tiếp tục quyền tự lập kế hoạch/tự triển khai active; [plan](docs/development/ota-release-admission-plan.md), [technical manifest](docs/development/ota-release-manifest.md), [technical RAUC](docs/development/ota-rauc-bundle-spike.md). U3A parser immutable/bounded/strict và typed compatibility kiểm ABI/layout/security, IPC minor-range/feature minimum, owner rollback/migration và health policy; model fixture chưa là inventory/image thật. Source cuối Debug19/19, strict ASan/UBSan19/19, ARM64 Release library compile đạt; không lặp full matrix/QEMU cho core serial.

U3B pin RAUC1.15.2 commit4fb7c798/source SHA256, build host private prefix r2 với22 package có provenance; không install daemon hệ thống. Spike r4 thật10/10 gate signature/CA/time/EKU/plain/payload/hash/platform, C++ parser đọc manifest đã extract. Finding: payload tamper vẫn info exit0 nhưng full verification/extract từ chối; U3C phải kiểm toàn payload. Evidence `build/evidence/ota-u3a-release-manifest/` và `build/evidence/ota-u3b-rauc-bundle/verification.json`; export allowlist không có private key. Binary RAUC SHA8c31e00e60f4c30da10153d076f53828c76ac002a7e1913c118a8bb53d44fdfc; lab bundle SHA491004c7a3402ca7d0ebef938071a284f144c7ab795234062231a0a196e5a418. Không nhận signer LAB là trust release.

Chưa real admission/catalog/migration/install/Mark grant/A-B boot; chưa commit/push/hosted CI mới. Tiếp tục U3C bounded payload reader bằng engine RAUC pin, rồi owner catalog/prepare và privileged effect gate; QEMU giữ256MiB/hai Ethernet, tunnel/board hoãn. Không sửa các thay đổi riêng của người dùng.

## OTA U3C1 bounded full-payload reader CP0/CP1 (01/12/2026)

Quyền tự động còn active; [plan](docs/development/ota-release-admission-plan.md), [technical](docs/development/ota-release-reader.md). Bridge private API RAUC pin dùng context NONE/verity/codesign-rauc/current time/full payload check; không đọc host config/slot/hook. Controller giữ FD local private, đọc riêng manifest bằng bounded unsquashfs-cat, probe parser C++ thật, bind signed raw hash/version/platform và stat/hash lại cuối. Không unpack rootfs, không install/Mark hoặc cấp durable authority từ report JSON.

Source cuối reader r5 build đạt, CP1 **35/35**, không skip/failure,1,029s. Bao gồm signature/CA/time/EKU/format/payload, signed metadata size/schema/version, input file policy, writer còn mở, pathname replacement/mutation, output cap/deadline sau pipe EOF/descendant cleanup/NoNewPrivs/FD leak/provenance. R1/r2 helper purpose bị chặn, đã sửa đúng upstream ID codesign-rauc, không bypass. Source manifest28 input verify, SHA c9523ed28f98ba73c3017b84e00181152498f8a3eed18a9a3e2075c7e46f90b0; evidence `build/evidence/ota-u3c1-release-reader/verification.json`, không private key. Host peak RSS parent18272KiB/childmax11780KiB không là tổng/reservation/QEMU.

Không full matrix/QEMU/TSan/bridge ASan mới; U3A parser ASan19/19 là checkpoint riêng. C1 host tool chưa native authority/actual catalog/prepare/download/production sandbox; protected staging/native lifetime+owner catalog là C2 kế tiếp, sau đó maintenance/job và D privileged effect grant/real A-B. Không commit/push/hosted CI mới, giữ file riêng người dùng. QEMU256MiB/tối đa2 Ethernet WAN/LAN và tunnel/board hoãn tiếp tục áp dụng. Các job build/test checkpoint đã kết thúc, mục tiêu P0 vẫn active.

## OTA U3C2A native artifact staging CP0/CP1 (01/12/2026)

Tự lập kế hoạch/triển khai theo ủy quyền active; [plan](docs/development/ota-release-admission-plan.md), [technical](docs/development/ota-artifact-staging.md). Linux adapter riêng, root private/owner lock/canonical/no-symlink, một candidate với quota/headroom typed. Copy/hash64KiB, fsync/đóng writer/chmod0400/atomic NOREPLACE publication, readonly pin giữ cả root/lock lifetime; live pin chặn discard. Exact job/hash/size và stat/index/inode recheck, acquire sau reboot rehash, recover chỉ incoming/discarded validated, ready không bị xóa. Không cấp signature/admission từ checksum hoặc JSON.

CP0 Debug19/19; review bỏ hash lại thừa sau import, thêm exception/expiry/lost ACK/root sync và strict root/index/file cases. Sửa cuối leak FD ở fdopendir failure. Source cuối Debug23/23, strict ASan/UBSan23/23, chạy UID/GID65534 không root23/23; build-variant-contract1/1 và ARM64 Release archive AArch64 đạt. Native source/header/CMake/test18 input SHA khớp, manifest25eb5fc99e3b4ae5a47e208003f7f2d1c79066b281466a8056f86f4d33c5e7e8; evidence `build/evidence/ota-u3c2-staging/verification.json` có binary/archive hashes+compile commands. SIGKILL trước/sau publication là process crash, không eMMC power-cut. Không TSan serial/full Debug/QEMU mới khi chưa nối updater.

Các build/test đã kết thúc. Chưa commit/push/hosted CI mới, không thay production guard hoặc file riêng người dùng. Kế tiếp C2B native signature-verified view giữ staged pin, rồi actual target/owner catalog/admission/maintenance/job C3 và privileged effect gate/real A-B. Downloader TLS/resume/direct stream còn mở; giữQEMU256MiB/hai Ethernet WAN/LAN, tunnel/board hoãn. Mục tiêu P0 active, chưa nghiệm thu OTA production.

## OTA U3C2B native signature-verified view CP1 (01/12/2026)

Theo ủy quyền tự động active; [plan](docs/development/ota-release-admission-plan.md), [technical](docs/development/ota-native-release-verifier.md). Native verifier giữ staged pin + immutable ReleaseDocument/tool/keyring FD, digest/path/owner/mode/ELF checks, fixed signature/manifest sandbox roles với NNP/resource caps/PDEATHSIG/expected parent và inherited owner.lock FD7. Posix_spawn process group/closed unrelated FD/pipe caps/waitid-WNOWAIT-kill-before-reap. Bridge v2 thêm verified X509 chain UTC interval, parent kiểm UTC/original cancel/deadline/clock offset/TTL, không renew bằng request mới. Không JSON verified bool → admission, không install/Mark.

CP0 synthetic14/14 rồi18/18; source sau lifetime/policy review native21/21 Debug, không root UID/GID65534 đạt21/21. Pre-fix regression tái hiện writable/sticky/colon library search và NUL tool/root được nhận; đã chặn, staging root guard và private lease accessor không đổi schema/object layout. Native actual signed LAB r3 **14/14**; header-only platform mismatch bị từ chối, signed other-platform content khớp vẫn chỉ authenticated/target unknown/install_authority false. R1 harness expectation nhầm đã sửa fixture, không nới verifier. Python bridge v2 rebuild regression35/35.

Strict ASan/UBSan native21/21 + staging23/23, một actual signed positive dưới ASan/UBSan đạt; Clang19 TSan native21/21 (có cancel thread/owner SIGKILL). ARM64 Release native library+sandbox compile đạt, chưa chạy guest. Evidence `build/evidence/ota-u3c2-native-verifier/`; source đang freeze cho full Debug một lần1082 registered, chưa ghi pass khi job chưa kết thúc. Không CI mới/commit/push/QEMU mới/real A-B/board/tunnel. [Kế hoạch actual target/catalog C2C](docs/development/ota-target-catalog-plan.md) đã khảo sát owners/config/archive lineage, chưa triển khai; direct-kernel không được gắn A/B capability giả. Mục tiêu P0 vẫn active.

Chốt CP2 sau đoạn CP1: full Debug **1081 pass/1 skip/0 fail trên1082 registered**,781,66s; skip optional vpn-credential-store-process, không tính là pass. ARM64 native probe đã link và xác nhận ELF AArch64 (không chỉ static library), chưa RAUC helper ARM/QEMU verifier mới. Evidence verification.json verify **517 source inputs**, source manifest SHA80b957172695262c01b0b48d4d18bde6fa3f2f49bd01ecdfc584a8ad647d5680, binary/compile-command hashes bốn variant và reader v2. Source trên7be9156/dirty chưa commit/push/CI; không private key export. Mọi build/test/verification process đã kết thúc và được thu kết quả; source freeze đã nhả, không lặp tests cho Markdown checkpoint. Tiếp tục tự động C2C theo plan, chưa kết thúc roadmap P0.

## OTA U3C2C1 Manager worker catalog CP0/CP1 (01/12/2026)

Tự lập kế hoạch/triển khai theo quyền active; [plan](docs/development/ota-target-catalog-plan.md), [technical](docs/development/ota-manager-config-catalog.md). Metadata projection dùng chung closed set tám tên document, không body/actor/secret; phân biệt generation format và writer/retention format. Primary inspect_storage authorize riêng/optional CAS; polling dùng cùng queue bốn pending job. Original timestamp/sequence lấy trên worker, worker treo không trả cached view như progress mới. Credit tám sample mỗi owner giữ theo lifetime độc lập completion và owner; không tăng generation retention hoặc pin disk.

CP0 cuối12/12; CP1 component Debug253/253 (primary83/polling10/Manager IPC56/FileConfigStore101/projection3), strict ASan/UBSan12/12 và Clang19 TSan12/12, không skip/failure. Regression deadline sau final authorize, stalled save, retained credits/lifetime, reset fence, CAS/denied, restart producer và generation v1/writer v2 sau upgrade. Manager ARM64 Release compile/link, ELF AArch64; chưa QEMU runtime mới. Không full matrix1082 lặp lại cho component, chưa sửa wire hoặc schema persistent. Evidence `build/evidence/ota-u3c2c1-manager-catalog/verification.json`, source snapshot/hash riêng; các build/test đều kết thúc và đã thu kết quả.

Chưa commit/push/CI mới, giữ thay đổi riêng của người dùng. Metadata chưa là catalog đầy đủ, disk integrity reread, reader-floor/lineage proof, maintenance hoặc install authority. Tiếp tục C2C2 IPC feature/role/provenance/original progress rồi actual target/time-policy/archive completeness; direct-kernel vẫn unknown cho A/B. QEMU256MiB/tối đa2Ethernet WAN/LAN, tunnel/board hoãn; mục tiêu P0 tự động còn active.

## OTA U3C2C2A catalog IPC wire CP0/CP1 (01/12/2026)

Theo quyền tự động active, [plan](docs/development/ota-target-catalog-plan.md#c2c2a-trước-sửa-source-wirerole-đọc-catalog), [technical](docs/development/ota-config-catalog-ipc.md). Feature opt-in manager.config.catalog.read.v1/role64/default disabled; append58/59 và variant26/27, strict nested/presence/enum/4096byte envelope/8 document/schema128. Correlation giữ source/CAS/original sample nằm trong request-reply cùng boot/clock; không tăng connection/HWM/global cap hoặc tự cấp quyền status/time/control. IPC không link Manager/storage, chưa nối worker adapter.

CP0 r1 codec6 đạt, transport2 lỗi fixture umask làm directory thiếu execute; sửa fixture order, giữ policy. CP1 cuối Manager64/64 + Runtime codec41/41, schema contracts2/2; strict ASan/UBSan8/8 và Clang19 TSan8/8 không skip/failure. Old hello golden/Runtime descriptor giữ nguyên; Manager descriptor SHA98fb2719678fc3a0d0180a124c8b70768e1ddf83f31179e54620db919c6570a3 review additive. ARM64 Manager executable compile/link đạt, chưa guest. Evidence `build/evidence/ota-u3c2c2a-catalog-wire/verification.json`; mọi build/test đã kết thúc, không lặp full matrix.

Chưa commit/push/CI mới hoặc bật catalog trong Manager app, không coi synthetic handler là owner capture. Kế tiếp C2C2B bounded pending adapter primary/polling/expiry/reset/restart, rồi process/target/required owner lineage và QEMU256MiB/hai Ethernet WAN/LAN. Tunnel/board/actual install A-B còn mở, giữ thay đổi riêng của người dùng; mục tiêu P0 tự động vẫn active.

## OTA U3C2C2B real owner catalog adapter CP0/CP1 (01/12/2026)

Tự triển khai theo quyền active; [plan](docs/development/ota-target-catalog-plan.md#c2c2b-trước-sửa-source-adapter-tới-worker-thật), [technical](docs/development/ota-config-catalog-ipc.md#c2c2b-adapter-worker-thật-chưa-nối-executable). Static adapter mới dùng worker primary/polling thật, trusted local policy/source/hardware và fallback handler cũ. Cap4 pending bind principal/session/request/source/CAS/token/original deadline/first receive, nonblocking completion; poll không resubmit hoặc renew. Weak owner identity, tick/closed cleanup không join/wait, final policy/provider/deadline checks. Không thêm store writer/listener/thread, không đổi schema/wire hoặc generation retention.

CP0 đầu7/7; review bổ sung stop/hardware/fallback auth, CP1 cuối Debug10/10, strict ASan/UBSan10/10, Clang19 TSan10/10 không skip/failure. Actual same-process CURVE/ZAP low-memory socket đọc primary/polling, worker stalled/exact-key/cap4/expiry/closed, revoked/replaced/stopped provider, late final callback, reset fence/sai hardware và quyền read cũ đều đạt. ARM64 static archive compile, chưa executable wiring/link/runtime mới; C2C2A wire inputs không đổi nên tái dùng checkpoint đó, không full matrix. Evidence `build/evidence/ota-u3c2c2b-catalog-adapter/verification.json`; mọi job build/test đã kết thúc và đã thu kết quả.

Chưa bật catalog trong Manager app/provision updater key hoặc multi-process/QEMU mới, chưa complete lineage/maintenance/admission/install. Snapshot vẫn point-in-time, chuẩn bị OTA phải kiểm lại live CAS/reset/producer và giữ generation thật. Tiếp tục tự động executable/process rồi QEMU256MiB/hai Ethernet WAN/LAN, actual target/time/archive completeness; tunnel/board và boot A/B riêng. Không commit/push/CI mới, giữ thay đổi riêng của người dùng; mục tiêu P0 active.

## OTA U3C2C2C executable/client CP0 và integration finding (01/12/2026)

Tiếp tục quyền tự động active; [plan](docs/development/ota-target-catalog-plan.md#c2c2c-trước-sửa-source-executable-client-và-processqemu), [technical](docs/development/ota-config-catalog-ipc.md#c2c2c-manager-executable-và-updater-typed-client). Manager run-config opt-in catalog_ipc, LAB key/principal role64, adapter nối primary/polling thật. Updater typed client một connection/hai source/cùng deadline≤500ms, original timestamp/progress/expected hardware/boot-clock checks và clock latch; không partial/cache success. Pipe mode riêng, UID21005/cap rỗng/private vault và group traverse Manager, không quyền ghi store hoặc network. Shared native/QEMU helper và packaging runner đã nối, chưa nghiệm thu guest.

CP0 đầu client10/10, native UID/process3/3 và initial ASan client10/process3 + TSan client10 đạt; fixture r1 sai port ID bị validator chặn, đã lấy ID từ hardware.json. Actual gateway r1 kết thúc fail sau reset (88,45s), chưa nhận pass. Tìm thấy C1/C2A nhầm store metadata≤2 trong khi reset control/retention là3; pre-fix projection và real primary reset/reopen đều tái hiện fail. Đã sửa store1..3/generation1..2/unknown4 reject, không schema persistent hoặc descriptor migration; thêm polling reset/reopen và wire roundtrip regression. CLI review thêm drain signal mỗi capture trong batch.

Sau sửa CP0 Debug projection4/primary reset1/polling reset1/wire9 đều đạt, native process cuối4/4 gồm signal batch. Evidence `build/evidence/ota-u3c2c2c-catalog-process/`; source đang freeze cho sanitizer/ARM build và gateway kiểm lại, chưa ghi pass khi job chưa kết thúc. Không full matrix lặp lại; QEMU256MiB/hai Ethernet WAN/LAN chỉ bắt đầu sau native gate. Chưa commit/push/CI, không tunnel/board/real A-B/complete admission; giữ phần riêng người dùng, mục tiêu P0 active.

Chốt CP1/CP2 C2C2C: Debug/strict ASan-UBSan/Clang19 TSan mỗi loại26/26; native process4/4 và ASan process4/4, actual gateway r2 đạt1/1 trong95,79s. Review cuối thêm client case thứ11: actual socket Manager restart giữa hai source read không trả mixed-server/partial catalog; chỉ đổi unit test, Manager/updater/ARM binaries và QEMU input rows được đối chiếu giữ nguyên nên không lặp gateway/guest. ARM64 Manager/updater/Runtime/Connector build/link; QEMU r1 hai boot/19 pha256MiB/hai Ethernet WAN/LAN đạt. Post-reset catalog hai store format3/generation2; stall không renew, recover sequence tăng, reboot đổi producer/Manager/host identity và giữ toàn bộ config pair. Mỗi boot kernel chặn4 file probe cũ +3 catalog probe mới; updater UID21005/cap rỗng/NNP. File receipt vẫn zero confirm dispatch khi resume, không là real A/B.

Evidence verification.json source517 input SHA985cf04037a7b57c2a5bd32c6c80e698712526df2dd2523576062a1db19479e4, QEMU278 input hiện còn+87 package rows khớp,20 scratch đã cleanup không claim verify,17 file export (gồm hai tarball) SHA khớp và không private key. Min sampled MemAvailable99932KiB; max PSS catalog4746/file-model2772/Manager7996/Runtime7267/Connector7069/supervisor14143KiB, không là reservation hoặc simultaneous peak. CTest JUnit cắt stdout, full native report đã lấy từ LastTest.log, không chạy lại gateway chỉ để thu report. Mọi build/test/collector đã terminal/reaped, source freeze đã nhả; không test lại Markdown.

Chưa commit/push/hosted CI mới, giữ file riêng người dùng. Kế tiếp C2C3 actual target/current-fallback và required owner completeness/time-policy/archive lineage/read-floor, rồi prepare/job/signed candidate binding và real install/boot U3D. Config DTO chưa atomic cut/admission/maintenance/disk pin; direct-kernel vẫn thiếu actual A/B. Không kết thúc mục tiêu P0, tunnel/board hoãn, quyền tự động còn active.

## OTA U3C3A archive lineage CP0/CP1 (01/12/2026)

Tiếp tục quyền tự động active theo [plan](docs/development/ota-archive-lineage-plan.md), [technical](docs/development/ota-archive-lineage.md). Store thêm optional branch/origin/operation trong row station, giữ SQLite user_version1/payload/quota/replay; existing legacy không tự adopt, new entropy failure không fallback. Adoption API serial-owner CAS/station/op/deadline/stop và transaction, same-op receipt qua reopen; chưa expose IPC/worker hoặc cấp maintenance. Worker metadata immutable diagnostic, Connector cấp ID Linux và report branch; không nhận cache là heartbeat/physical pin.

Debug cuối17/17 archive, Connector process2/2 và actual frozen old Connector compatibility đạt: new→old capture/replay/ACK→new giữ branch/cursor; old-created legacy→new replay không annotate. Frozen binary SHAbc8839a2df0f08cea9bb369a49ccf5a353f96839beb48bd17c3fb90cd5c698f7. Review thêm generated future metadata: pre-fix table_info bỏ sót và test fail, đã đổi table_xinfo, regression đạt. Empty fixture metadata không thêm page/table/index;100 lần read không tăng WAL, không là eMMC endurance claim. Build đầu test support include thiếu platform header đã sửa bằng TempDir riêng, không thêm dependency platform vào protocol test.

Chốt CP1 và guest integration smoke: Debug/strict ASan-UBSan/Clang19 TSan mỗi loại17/17 archive đạt, compatibility actual old reader/writer đạt ở cả ba current binaries (old binary không instrumentation). Native và ASan mỗi loại Connector process2/2; ARM64 Release build/link + user-mode17/17. Actual gateway đạt1/1 trong100,90s. Không nhận đây là full repository matrix; gom full Debug tại required catalog/completeness ổn định.

QEMU r1 hai boot/19 pha256MiB/hai Ethernet WAN/LAN đạt; branch giữ qua Connector SIGKILL, Manager/Runtime restart, network gate và hai factory reset config. Last sequence176 cuối boot đầu→181 boot sau→221 cuối bài, identity trạm/counter không thay branch. Config pairing, time faults, file-model receipt và4+3 permission denials mỗi boot vẫn đạt. Min sampled MemAvailable98200KiB (~95,9MiB), max sampled PSS Manager7997/Runtime7262/Connector7098/supervisor14211/updater file2768/catalog4748KiB, không là simultaneous peak/reservation hoặc board guarantee.

Evidence `build/evidence/ota-u3c3a-archive-lineage/verification.json`:525 source inputs SHA14ea1031a5fa098d737186262dc7aa2349ee5fe8d7a0dcb0475ed0c60a3457f2;278 QEMU input rows còn tồn tại+87 package rows khớp,20 scratch cleaned ghi riêng chưa verify,17 allowlist export không private key/data disk. Collector thu full native report từ LastTest.log vì JUnit stdout bị cắt. Mọi build/test/collector terminal/reaped, đã nhả freeze; Markdown không chạy lại test. Chưa commit/push/CI, giữ thay đổi riêng người dùng.

Kế tiếp [C3B archive catalog](docs/development/ota-archive-catalog-plan.md) đã lập cụ thể: worker capture có deadline/credits/progress, publisher reuse Manager connection với feature/role riêng, không lấy diagnostic cache làm heartbeat. Sau đó còn time-policy/installed/current-fallback/actual target, prepare/job/U3D. Không chốt OTA/P0;256MiB/hai Ethernet WAN/LAN, tunnel/board hoãn và quyền tự động còn active.

## OTA U3C3B1 serial archive capture CP0 (01/12/2026)

Lượt trước progress C3A đã có source/evidence hai boot, không job còn live. Tiếp tục quyền tự động theo [plan C3B1](docs/development/ota-archive-catalog-plan.md#c3b1-trước-sửa-source-serial-worker-capture), [technical](docs/development/ota-archive-capture.md). Thêm sampler trên cùng serial SQLite worker, producer opt-in zero default disabled, immutable metadata + original timestamp/deadline, sequence và optional branch CAS. Tổng4 credit cho pending/in-flight/retained samples, queue array4, rejected không tạo future. Legacy absence explicit, không auto-adopt hoặc dùng diagnostic cache thay owner progress.

Worker stop đóng pending trước join, running atomic và catch thread exceptions thay terminate; stop giữ DB lock tới destruction. Disabled sampler không pimpl/credits/queue lock mỗi loop. CP0→CP1 ban đầu10/10 capture,17/17 store và Connector process2/2; review giữ valid_until gốc, thay sleep bằng FIFO barrier, disabled test dùng DB riêng khỏe và Threads dependency khai báo đúng.

Chốt CP1 source cuối: Debug/strict ASan-UBSan/Clang19 TSan mỗi loại10/10 capture+17/17 store, không skip/failure; Debug/ASan Connector process mỗi loại2/2. ARM64 Release Connector/lab consumer/capture tests build/link, user-mode Cortex-A53 đạt10/10; chưa full-system guest của source này. Store-test executable cả ba native build giữ nguyên SHA so C3A. Evidence `build/evidence/ota-u3c3b1-archive-capture/verification.json`:528 source inputs SHA90df338b748c49f7c2bc99bcae718990f600982d5ff39a0bc571acaa1f19c67b, flags/binary hashes; mọi job đã terminal/reaped và nhả freeze. Markdown không chạy lại test.

Đây chưa phải wire/publisher/updater archive catalog. [C3B2 đã lập cụ thể](docs/development/ota-archive-catalog-plan.md#c3b2-trước-sửa-wirecomposition-additive-archive-exchange): hai outer tags60/61 với nested action/result để chừa lane mở rộng, feature riêng, publisher role128/key riêng và reader64, original validity/nonrenew, same Manager connection. Chưa sửa proto/role/executable của bước đó. Tiếp tục required completeness/actual target/prepare/job/U3D; không chốt OTA/P0, không commit/push/CI, không board/tunnel. Giữ thay đổi riêng người dùng, quyền tự động còn active.

## OTA U3C3B2 archive exchange/adapter CP0 (01/12/2026)

Lượt trước progress C3B1 source528/SHA90df338b748c49f7c2bc99bcae718990f600982d5ff39a0bc571acaa1f19c67b, không build/test live. Tiếp tục ủy quyền tự động theo [plan](docs/development/ota-archive-catalog-plan.md#c3b2-trước-sửa-wirecomposition-additive-archive-exchange), [technical](docs/development/ota-archive-catalog-ipc.md). Thêm optional feature manager.archive.catalog.v1, outer tags60/61 với nested publish/read và ack/sample, alternatives28/29. Role publisher128 riêng, reader64; time32/status1 không thừa hưởng quyền. Cap archive2KiB, exact original sample/validity, closed nested fields/IDs/schema và correlation. Không đổi persisted SQLite schema hoặc keys/quyền app đang chạy.

Manager adapter giữ một contribution/high-water, bind principal/session/hardware/station/CA, effective window min source/first publish deadline. Duplicate ACK không renew hoặc restore revoked/expired cache; lease đang sống chặn producer/session khác, policy/clock/deadline kiểm lại, fallback/lifecycle forward. Không mở DB hoặc thêm thread/socket. Wire18/18, Manager component74/74; adapter ban đầu10/10, sau review thêm fallback/options thành12. Actual C++ worker→authenticated IPC→adapter→reader đã chạy, stall expires và recovery sequence tiến. Fixture umask/session lỗi đã sửa ở test, không nới production limits.

Chốt CP1 cuối: Debug/strict ASan-UBSan/Clang19 TSan/ARM64 user-mode Cortex-A53 mỗi loại19 wire+12 bridge=31 focused cases đạt, không skip/failure. Full Manager74 snapshot và shared Runtime wire41 đạt riêng; sau thêm golden literal chỉ chạy wire19 vì production/bridge code không đổi, không claim full Manager75 hoặc whole repository matrix mới. ARM target-specific CTest hai case/2 target đạt; global toolchain/target khác giữ nguyên. Probe -L sysroot fail root O_PATH walk, helper explicit ARM loader/-L / sửa harness đúng path mà không nới filesystem policy. Clang nodiscard test đã explicit discard.

Descriptor baseline cũ tái hiện fail. Audit bỏ đúng6 message/ArchiveOrigin/tags60–61 khôi phục nguyên SHA cũ98fb2719…; cập nhật baseline sau review thành1a0bf909677756a768b211365ed7180e463b5fcfeb328a8eebdf0975ccd51c44. Native descriptor2/2, ARM1/1 đạt, Runtime baseline không đổi. Evidence `build/evidence/ota-u3c3b2-archive-ipc/verification.json`:533 source inputs SHAe35338f7ad42dd6a5dffc5ba72fe42deb2ae1bd1c8c80fe20a1fb34ccf481b50, flags/generated code/descriptor/binary hashes. Mọi job terminal/reaped, nhả freeze; Markdown không chạy lại test.

Chưa nối TimeClient publisher/Manager executable/updater required-archive/provision/package, chưa full-system guest mới hoặc whole catalog/admission. Kế tiếp executable wiring rồi gom full Debug/ARM package/QEMU256MiB hai Ethernet WAN/LAN. Tiếp tục quyền tự động, không chốt OTA/P0, không commit/push/CI, không board/tunnel; giữ file riêng người dùng. Trao đổi VMware chỉ xin ý kiến cho máy khác, không là yêu cầu thay môi trường máy hiện tại.

## OTA U3C3B3 executable CP0 (01/12/2026)

Theo quyền tự động active và [plan](docs/development/ota-archive-executable-plan.md), đã nối Connector publisher/Manager binding/updater required-archive mode. CP0 reader16/16, actual config-only process4/4 và archive process3/3 đạt; các job terminal. Three-UID composition kiểm stall expiry/recovery, Connector/Manager restart, persisted branch/producer và permission/time-only key. Loop chỉ chờ10ms khi pending để không sát lease500ms, không renew source deadline. [Technical](docs/development/ota-archive-catalog-ipc.md#c3b3-executable-và-typed-reader) đã cập nhật cùng source. Gateway/provision/package/QEMU/sanitizer đang triển khai/kiểm, chưa ghi pass; schema/wire C3B2 không đổi nên dùng lại evidence đó. Không commit/push/CI mới hoặc thay môi trường máy hiện tại; VMware chỉ là xin ý kiến cho máy khác. Mục tiêu OTA/P0 active, còn completeness/time-policy/target/prepare/job/U3D, tunnel/board hoãn.

## Bổ sung C3B3 CP1/CP2 native (01/12/2026)

Reader16 mỗi Debug/strict ASan-UBSan/Clang19 TSan/ARM-user đạt; native process7 và ASan process7, native gateway1 đạt. Full Debug đã terminal/reaped,1175 pass/1 optional VPN skip/0 fail trên1176,808,45s. Native source536 SHA66a2449be8a26d0729a3c20a29c7ab07483b1134ca913a0f4e8b866ef6429ffe. QEMU r1 chưa đạt: outer watchdog360s dừng sau factory_reset_again, không final report/assertion. Theo plan đã sửa runner-only OTA watchdog540s (dưới peer DHCP lease600s), time-only giữ360s; không đổi TTL500ms/deadline/assertion/icount hoặc binary. Bash syntax và audit binary SHA đạt, [reuse audit](build/evidence/ota-u3c3b3-archive-executable/runner-reuse-audit.json) lưu delta duy nhất và snapshot guest536 SHAa70c030b90389d73804dc84848f8bd2208d20c2ca72c5daa157b2f24948e78c2. QEMU r2 đang chạy ở /var/tmp/sbk-edge-ota-archive-u3c3b3-qemu-r2, chưa ghi pass; không tự test lại native matrix. Technical/evidence cập nhật, không commit/push/CI. [Time-policy plan](docs/development/ota-time-policy-catalog-plan.md) mới chỉ khảo sát/kế hoạch, chưa sửa source: primary owner hiện chỉ chấp nhận đúng hai file site/network, nên không nhét time.json vào đó rồi nhận tương thích. Giữ P0 goal active và phạm vi256MiB/hai Ethernet, tunnel/board hoãn.

## Chốt C3B3 CP2 guest (01/12/2026)

QEMU r2 và collector đã terminal/reaped, hai boot/19 pha RAM256MiB/hai Ethernet WAN/LAN đạt. Updater đọc primary/polling/archive thật qua cùng Manager; Connector stall không renew, recovery sequence tăng, persisted branch giữ qua restart/reset/network/reboot và producer đổi.4+5 permission denials mỗi boot, UID/cap/NNP đúng; file receipt không là real A/B. Min sampled MemAvailable98588KiB (~96,3MiB), max PSS Manager7975/Runtime7215/Connector8098/supervisor14214/updater file2771/catalog4832KiB, không simultaneous/reservation. [Evidence](build/evidence/ota-u3c3b3-archive-executable/verification.json) xác nhận536 source input SHAa70c030b90389d73804dc84848f8bd2208d20c2ca72c5daa157b2f24948e78c2;283 QEMU rows còn tồn tại+87 package rows,20 cleaned scratch tách riêng,17 export hash khớp/không private keys. Native full1175/1skip source66a2449b… reused qua runner-only audit, không full native lần hai. R1 timeout giữ là không đạt, r2 chỉ đổi outer watchdog. Source freeze đã nhả; technical/README đồng bộ. Không commit/push/CI, chưa catalog completeness/target/prepare/install U3D, goal P0 vẫn active. Tiếp tục C3B4 typed time-policy parser rồi owner persistent/catalog theo plan.

## C3B4 T1 typed time-policy parser CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T1](docs/development/ota-time-policy-catalog-plan.md#t1-trước-source-typed-parser-và-timeowner-dùng-chung), thêm target time_config/document immutable original bytes+raw SHA/settings, strict8192byte/depth8/events256/closed keys/types/fixture scope. TimeOwner dùng parser chung, bỏ JSON parser riêng và Policy copy thừa; không đổi clock/worker/IPC/persistent schema. Duplicate backend trên frozen Manager C3B3 thực sự được accept/exit0 (test reject/exit3 fail đúng0!=3), bản mới reject cả duplicate root/policy trước listening. Wrapper check status có lỗi shell quoting, log assertion đã xác minh và không coi đó là lỗi app.

Debug parser15/15+time core9/9, actual process4/4 và native time gateway1/1 đạt; strict ASan-UBSan parser15/15, ARM64 Release Manager/parser link và user-mode15/15 đạt. Không skip/failure, không full matrix/TSan/QEMU mới vì component không đổi concurrency; C3B3 guest là evidence frozen binary trước T1. [Verification](build/evidence/ota-u3c3b4-time-config/verification.json) xác nhận539 source input SHA776d6eab44978299078c88275406e836099cd27067e56b804e42f8ce51fe6a69 và flags/binary/frozen pre-fix hashes. Mọi job terminal/reaped, đã nhả source freeze; [technical parser](docs/development/time-policy-parser.md) và time-service đồng bộ. Chưa time-policy store/revision/enrollment/catalog hoặc OTA authority; tiếp tục T2 serial persistent repository rồi reuse worker/IPC. Không commit/push/hosted CI hoặc đổi máy build, giữ file riêng người dùng; P0 goal active,256MiB/hai Ethernet WAN/LAN và tunnel/board hoãn.

## C3B4 T2A time-policy repository CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T2A](docs/development/ota-time-policy-catalog-plan.md#t2a-trước-source-repository-persistent-serial-chưa-nối-workeripc), thêm serial repository Manager dùng FileConfigStore/T1 parser, một file time.json, explicit enroll IDs/context, save CAS/audit/idempotency và actual normalized persisted bytes/hash. View immutable persisted riêng operation receipt/current; không active/confirmed/pin/OTA grant. Profile/schema/legacy/reset/unknown state không fallback; late cancel/lost ACK/terminal journal latch yêu cầu reconcile. Cap4 generations/quota1MiB, fixed metadata budgets; no-change/getter không ghi log/counter, không auto GC/reset. TimeOwner app hiện chưa nối repository mới.

Prototype21/21 đạt; regression limits1byte fail đúng với3/9/5 mutations trước guard constructor. Sau sửa và chuẩn hóa latch recovery,22/22 mỗi Debug/strict ASan-UBSan/ARM-user/native UID65534 đạt, không skip/failure; ELF ARM64 kiểm. Nonroot lần đầu umask0177 tạo0600 directory bị adapter chặn đúng; fixture đổi0077 như Manager main, UID/GID/cap rỗng/NNP giữ nguyên và có facts. Wrapper Python escaping lỗi đã thay runner riêng, giữ log thất bại không tính pass. [Evidence](build/evidence/ota-u3c3b4-time-store/verification.json) xác nhận542 inputs SHA62e5a52f578e6337194c1ff5f03973000b9a13e3da52940dfff506786ee5941f, flags/binary/static libs/identity; mọi job terminal/reaped, đã nhả freeze. [Technical](docs/development/time-policy-store.md) đồng bộ; không full matrix/TSan/QEMU mới cho serial component chưa nối process. Không commit/push/CI mới, giữ file riêng người dùng. Tiếp tục T2B worker single-owner/save-pending-apply/enrollment/provision rồi T3 catalog feature, actual target/prepare/U3D còn mở; P0 goal active,256MiB/hai Ethernet WAN/LAN, tunnel/board hoãn.

## C3B4 T2B1 worker time-policy CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T2B1](docs/development/ota-time-policy-catalog-plan.md#t2b1-trước-source-reuse-worker-timeowner-và-applied-binding), tách TimeOwner thành target/public header/source, giữ raw-file API; managed component reuse đúng một worker cho repository và time sampling. Explicit enroll khi empty, loaded bỏ qua invalid seed; kiểm expected IDs/hardware, guard trước/sau activation. Saved/applied/hash tách riêng, save chỉ pending_restart, reconcile không apply; source backend/path/port/fixture epoch bất biến qua ordinary save. Queue4 gồm in-flight, pool8, owned lease/stop/deadline, không hot capture I/O/cached progress; atomic close gate/first terminal wins tránh revive và failed oan khi clean stop. Exception sau khi vào durable mutation trả indeterminate/latch tới reconcile; không nhận memory error là chưa ghi.

CP0 đầu21 đạt rồi bổ sung hot-read/concurrent CAS thành23; compile lỗi test nhầm field sha256 của schema metadata đã sửa fixture dùng actual stored bytes, không đổi catalog contract. Vòng đầu23 mỗi Debug/ASan-UBSan/TSan đạt; sau review exception đã giữ log/source cũ, repin và chạy cuối **23/23 mỗi Debug, strict ASan-UBSan, Clang19 TSan, ARM64 user-mode Cortex-A53**. Raw actual process4/4 và native time gateway1/1 (81,59s) đạt, không skip/failure, ARM Manager/worker kiểm ELF AArch64. Không direct allocator injection status-refresh; ghi rõ giới hạn review. [Evidence](build/evidence/ota-u3c3b4-time-worker/verification.json) xác nhận545 inputs SHA6ca041c9f4bb3548c8faae88465a34983babdf891bc045095b8edb31d9b0f500, flags/artifact hashes; mọi job terminal/reaped, đã nhả freeze. [Technical worker](docs/development/time-policy-worker.md), store/time-service đồng bộ; Markdown sau freeze không chạy test lại.

Manager executable hiện vẫn raw-file; chưa managed startup/provision/three-UID integration/time-policy IPC/catalog completeness hoặc OTA authority. Không full matrix/QEMU guest/nonroot-managed/HIL/commit/push/CI mới; không cài VM/đổi môi trường máy này. Người dùng chỉ hỏi ý kiến cài VMware/Linux trên **máy khác**, không yêu cầu migration. Giữ file riêng người dùng, P0 goal active với256MiB/hai Ethernet WAN/LAN; tunnel/board hoãn. Tiếp tục T2B2 opt-in managed app/provision/private commands/process/reset-preserve rồi T3 catalog cùng Client/deadline; retention/read floors/actual target/prepare/U3D còn mở, không coi component pass là hoàn tất OTA.

## C3B4 T2B2 managed time-policy executable CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T2B2](docs/development/ota-time-policy-catalog-plan.md#t2b2-trước-source-managed-executable-và-provisioning), nối actual TimeOwner/FileConfigStore vào Manager run-config2, giữ raw outer1. Deferred bounded seed chỉ đọc khi empty+explicit directive; loaded không cần seed. Strict run-config/request/path/ID, private status/save-file full CAS/audit/reconcile với hạn5s; fixed input buffer8KiB xử lý batch/partial/EOF/SIGTERM. Saved pending_restart khác applied; source fields không đổi qua ordinary save. Provision time-store Manager0700/seed root0644 preserve, IDs ổn định từ factory identity trong fixture; service không mkdir/chown/repair root, generic provisioner không thành writer. Health tuple applied typed/full/Manager-only và time_policy_applied; conditional config digest giữ raw legacy hash. Reset site/polling giữ toàn bộ bytes/version/hash kho thời gian.

CP0 worker25/process9 đạt; gateway đầu fail17,93s vì closed Supervisor scope invalid_report. Đã mở đúng typed scope cả Supervisor và updater, không bỏ health gate; C++ health15/Python7 regression đạt. Review phát hiện old Manager ignore field mới ở outer1, chuyển managed outer2 để fail closed; process kiểm outer1+store và outer2-no-store reject. Frozen C3B3 ASan binary SHA1c181b1c… hash-verify/thực chạy outer2 trảexit2/stdout-stderr0, không coi reject là compatible/read-floor.

CP1 source cuối **worker25/25 mỗi Debug/strict ASan-UBSan/Clang19 TSan/ARM64 user-mode**, **health15/15 Debug/ASan/ARM-user**, managed process9/9 Debug+9/9 ASan, supervisor7/7 và raw process4/4 đạt. Native gateway-update-process1/1 đạt102,84s (CTest104,29s), cùng boot/time/provision/reset flow cộng actual updater/archive/file-slot; hai time-store denial ngoài bốn probe cũ, actual Manager/Runtime/Connector UID riêng, restart/hai reset giữ policy và telemetry2,5kW. Không nhận gateway-time/ota-health riêng đã pass lần cuối. [Evidence](build/evidence/ota-u3c3b4-time-deployment/verification.json) xác nhận547 inputs SHA2f698ebc73dce1ca8a72f494e53c7ec3283b1aa80506514dc945310426eb90c8, flags/artifacts/delta14changed2added/legacy reject. [Technical deployment](docs/development/time-policy-deployment.md), worker/time-service/service-health/provisioning đồng bộ. Không mới full matrix/QEMU guest/256MiB memory measurement/HIL/production auth/real A/B hoặc commit/push/CI/migration môi trường. Các build/test đã terminal/reaped; collector cuối chỉ bổ sung legacy evidence, không build/test lại sau Markdown.

Tiếp tục T3 thêm negotiated time-policy owner/catalog vào Manager/updater trên cùng Client/original deadline, kiểm role/lifetime/stall/pending reset/restart rồi full Debug/QEMU256MiB hai Ethernet WAN/LAN ở composition ổn định. Catalog completeness, actual target/current-fallback reader floors, retention/physical pins/prepare/maintenance/signature/job và U3D install/boot còn mở; không thu hẹp goal P0 thành component pass. Giữ file riêng người dùng, tunnel/board hoãn và không tự commit/push scope mới.

## C3B4 T3A time-policy catalog wire CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T3A](docs/development/ota-time-policy-catalog-plan.md#t3a-trước-source-enumfeaturetransport-boundary), append CatalogOwner.time_policy3/TIME_POLICY_CONFIG3, reuse tags58/59/cap4096, feature manager.config.time-catalog.v1 và role64. Client/Server opt-in mặc địnhfalse; UTC time_reader32 không tự đọc storage metadata. Time query/reply binding time-policy-v1, đúng time.json/sbk.config.time/1 và audited formats2/(2..3); old primary/polling validation/variant/tag giữ. Pre-send Client gate chặn owner3 chưa negotiated; Server request role/feature và reply owner-feature gate độc lập. Không listener/context/thread/role/cap/dependency mới.

CP0 đầu27/28: local reject đúng nhưng reset/backoff làm primary request ngay sau fail deadline; đã giữ session khi chưa send, không sleep/retry để che. R2 đạt28; thêm direct authenticated DEALER bỏ qua Client gate để chứng minh Server role32 forbidden/role64 thiếu feature unsupported/handler0, r3 đạt29. Descriptor byte audit strip đúng1 enum value3 cho lại bytes/SHA1a0bf909… cũ; pin mới b6357057614927a4857f542b989b751f03ff1698e5d4387f34eff73de92f00a5, Runtime9a3d1081…/legacy golden nguyên.

CP1 cuối **50/50 Debug,50/50 strict ASan-UBSan,29/29 ARM64 user-mode**, không skip/failure; descriptor gate ba build và ARM ELF đạt. Debug/ASan gồm12Codec+9Transport+19Catalog+10Archive, ARM19Catalog+10Archive. [Verification](build/evidence/ota-u3c3b4-time-wire/verification.json) xác nhận547 inputs SHA8a8bdb730a27c6d505cf391bee4a78745930f09b100232c512ee6c16f09d95f9,11 existing changed/no added, flags/libs/binary hashes và pre-fix evidence. [Technical](docs/development/ota-time-policy-catalog-ipc.md), architecture/schema docs đồng bộ; mọi job terminal/reaped, nhả freeze. Không mới TSan/full P0/QEMU guest/HIL/commit/push/CI/VM migration; flags/gates không đổi synchronization. Application binary chưa rebuild không được gán wire evidence mới.

Đây mới wire boundary; Manager app chưa advertise, chưa actual TimeOwner adapter/owned lease/cancel hoặc updater required-time. [Plan T3B](docs/development/ota-time-policy-catalog-plan.md#t3b-kế-tiếp-thực-thi-capture-trên-timeowner) đã khảo sát: optional provider+AdmissionLease resolver, pending4 chung/RAII cancellation/future mẫu thật, final auth/provider/phase/applied-CAS/deadline, regression stall/replace/revoke/close/pending/restart rồi ASan/TSan/ARM component. Tiếp tục T3B/T3C/T3D theo full goal P0, gom full native/QEMU256MiB hai Ethernet WAN/LAN khi composition ổn định. Catalog completeness, target/read floors/retention/pins/prepare/signature/job/U3D còn mở; tunnel/board hoãn và không tự commit/push.

## C3B4 T3B actual TimeOwner catalog bridge CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T3B](docs/development/ota-time-policy-catalog-plan.md#t3b-kế-tiếp-thực-thi-capture-trên-timeowner), nối optional provider/owned AdmissionLease vào ConfigCatalogIpcAdapter và actual TimeOwner/FileConfigStore inspect worker. Pending4 chung primary/polling/time, RAII cancellation không cancel nhầm slot khi vector move, original deadline/full expected CAS; generic/dedicated/original/final auth, provider identity/phase/applied version/hardware/producer/sample window kiểm trước publish. Raw/empty/pending/recovery/stopped không thành verified catalog; UTC quality riêng storage metadata. Provider/resolver chỉ socket-owner, lease.valid thread-safe/bounded. Không wire/role/schema/cap/dependency hoặc executable advertisement mới; closed giữ reset/drain reusable để bảo toàn legacy.

CP0 cuối19 time bridge+10 legacy đạt, có actual authenticated Server/Client và UTC-reader denial, stall/revoke/replace/close/cancel/queue4/pool8/save-pending/restart. CP1 r1 Debug/ASan18/19 vì fixture tạo deadline trước chờ worker gate; Clang19 build fail nodiscard trong EXPECT_THROW; ARM19+10 đạt. Đã giữ r1 manifest/logs, chỉ sửa fixture tạo cùng TTL sau setup/barrier inspect không I/O và explicit void; không nới cap/TTL/Werror/assertion. CP1 source cuối **19/19 time+10/10 legacy mỗi Debug, strict ASan-UBSan, Clang19 TSan, ARM64 user-mode Cortex-A53**, không skip/failure. ARM ELF và descriptor T3A cả bốn build đạt. Collector đầu sai literal tên test, đã sửa và chỉ chạy lại collector, không lặp build/test.

[Verification](build/evidence/ota-u3c3b4-time-bridge/verification.json) xác nhận548 inputs SHAc69fade9d92b77b9e0053010b743d77765712f2191ef784dfc6cabb489ae74a2, delta4changed1added, compile flags/static libs/binary hashes và failures r1. [Technical](docs/development/ota-time-policy-catalog-ipc.md#t3b-adapter-với-timeowner-thực) đồng bộ; mọi build/test/collector terminal/reaped, đã nhả source freeze. Không mới full matrix/guest256MiB/process integration/HIL hoặc commit/push/CI; ARM-user không thay QEMU guest acceptance. VMware chỉ là hỏi ý kiến cho máy khác, không cài đặt/migration/thay môi trường máy này. Giữ file riêng người dùng.

Tiếp tục T3C managed Manager app+typed updater required-time dùng cùng Client/original deadline500ms, rồi T3D full native/QEMU256MiB hai Ethernet WAN/LAN. Catalog completeness, actual target/current-fallback reader floors, retention/physical pins/maintenance/prepare/signature/job và U3D install/boot còn mở; mục tiêu P0 active, tunnel/board hoãn, không tự commit/push scope mới.

## C3B4 T3C managed executable và required time catalog CP0/CP1 (01/12/2026)

Theo quyền tự động và [plan T3C](docs/development/ota-time-policy-catalog-plan.md#t3c-trước-source-executable-và-required-time-policy-reader), Manager chỉ advertise time-policy khi catalog+managed outer2, nối actual TimeOwner/provider và owned trusted LAB grant principal catalog/role64. Raw outer1 vẫn UTC-only storage feature absent. Updater thêm CatalogRequirements named archive/time_policy, giữ bool archive overload và owners array2; optional time metadata riêng. Same Client/original deadline500ms cho primary/polling/time/archive, full provenance/hardware/progress và earliest validity; required missing/pending/unverified không partial/cache. CLI cũ giữ, optional trailing --require-time-policy và typed report/shared helper, không cấp updater quyền file time-store. [Technical](docs/development/ota-time-policy-catalog-ipc.md#t3c-executable-và-required-reader)/README đồng bộ.

CP0 r1 reader22/23: malformed sample bị wire correlation chặn sớm đúng thay vì typed progress như fixture mong; immediate recovery test quên reconnect backoff. Giữ logs/manifest, chỉ sửa assertions để valid seq recovery trước malformed/no-catalog failure, không sleep/retry hoặc nới wire gate/TTL. Production source nguyên từ r1. CP1 cuối **23/23 reader mỗi Debug/strict ASan-UBSan/Clang19 TSan/ARM64 user-mode Cortex-A53**, **12/12 managed+4/4 legacy+4/4 archive process mỗi Debug và ASan**, không skip/failure. Managed process kiểm actual UID/cap/NNP, save pending/reconcile/crash restart/source progress, SIGSTOP, UTC-role/raw/empty denial. All-four-source success/deadline qua real transport unit fixture; actual Connector archive process vẫn raw legacy, chưa all-four gateway.

[Verification](build/evidence/ota-u3c3b4-time-reader/verification.json) xác nhận548 inputs SHA34a3f58f3c2ff9724cc19fa16ce3892edb049913bde6ce55e07fe4eb6154eab8, delta9changed/noadded/removed, flags/libs/binaries/descriptor/ELF và r1 chỉ đổi test. Mọi build/test/collector terminal/reaped, nhả freeze. Không full native matrix/package/QEMU guest/256MiB memory measurement/HIL/real A/B/commit/push/CI mới. Giữ file riêng người dùng; không cài VM/đổi máy hiện tại, VMware chỉ tư vấn máy khác.

[T3D plan](docs/development/ota-time-policy-catalog-plan.md#t3d-kế-tiếp-gom-composition-native-và-qemu) đã cụ thể hóa shared gateway required-time/applied CAS+reference qua reboot/updater time-store denials, rồi native gateway/full Debug/ARM package/QEMU256MiB hai Ethernet WAN/LAN. Source T3D chưa sửa tại checkpoint này; không nhận guest cũ là source mới pass. Catalog completeness, actual signed target/current-fallback reader floors, retention/physical pins/maintenance/prepare/signature/job và U3D install/boot còn mở; P0 goal active, tunnel/board hoãn và không tự commit/push scope mới.

## C3B4 T3D four-source gateway CP0 (01/12/2026)

Theo quyền tự động và [plan T3D](docs/development/ota-time-policy-catalog-plan.md#t3d-kế-tiếp-gom-composition-native-và-qemu), shared gateway yêu cầu time-policy cùng primary/polling/archive, đối chiếu actual Manager applied version/producer và root test oracle đọc đúng generation manifest/document/store metadata. Raw document SHA riêng content digest; updater vẫn chỉ IPC/UID21005, thêm time-store read/write denials nên tổng catalog7, giữ provisioning counters riêng. Persisted time tuple/reference qua reboot, producer phải đổi; original500ms/RAM256MiB/hai NIC/watchdog540s giữ. Source chỉ gateway_catalog.py/gateway_update.py/runner assertions, không production C++/schema/dependency. [Technical](docs/development/ota-time-policy-catalog-ipc.md#t3d-composition-native-và-guest)/QEMU README đồng bộ.

Native gateway-update-process1/1 đạt105,85s test/106,93s CTest: actual bốn nguồn/time_policy_verified/UID21005/seven denials, Manager/Connector SIGSTOP failure rồi recovery; config/time/reset/file receipt gates giữ. ARM64 Release targets build đạt; ELF helper đầu nhầm runtime output path (build root đúng), giữ pre-fix log và chỉ chạy lại ELF với existence/architecture checks, không rebuild. Bốn executable AArch64 đạt. Source548 manifest SHA f522f06dac239fa68e8dbc279dc113f2b5c9ebb7080ba18b40b87141803ff844 đang freeze cho full Debug và QEMU hai boot; các job2074/81944 đang live tại checkpoint, **chưa ghi full/guest pass**. T3B/T3C sanitizer/component results giữ riêng; không chạy lại matrix mỗi script edit. Collector T3D đã soạn, chưa là kết quả nghiệm thu.

Đợi terminal/full evidence rồi kiểm package/hash/memory/UID/cap/NNP/reboot và chốt T3D, không coi C3B3 guest cũ là source mới pass. Catalog completeness/actual signed target/current-fallback reader floors/retention/pins/maintenance/prepare/signature/job/U3D install/boot vẫn còn; P0 goal active, không commit/push/CI/board/tunnel hoặc đổi môi trường máy này. Giữ file riêng người dùng.

## T3D native CP2 và QEMU r1 packaging correction (01/12/2026)

Full Debug2074 đã terminal/reaped:1277 pass/1 optional vpn-credential-store-process skip/0 fail trên1278,448,25s, native snapshot548 SHAf522f06dac239fa68e8dbc279dc113f2b5c9ebb7080ba18b40b87141803ff844. QEMU81944 r1 terminal exit1 sau factory_reset_again: ModuleNotFoundError gateway_ota_health do runner chưa đóng dependency import T2B2 vào OTA guest, không là timeout/RAM/TimeOwner fail. Đã preserve r1 serial/log/command/source/artifact hashes, không nhận r1 pass. Chờ full native xong mới sửa source như [plan bổ sung](docs/development/ota-time-policy-catalog-plan.md#t3d-kế-tiếp-gom-composition-native-và-qemu).

Runner chỉ thêm install gateway_ota_health.py, staged-only import smoke trước boot và hash input; tám native/ARM binary SHA nguyên,1278 native test commands không gọi guest script. [Reuse audit](build/evidence/ota-u3c3b4-time-gateway/runner-reuse-audit.json) xác nhận runner-only delta, native snapshot giữ riêng, không rebuild/full native lần hai hoặc nới500ms/RAM256MiB/two NIC/watchdog540s. Guest r2 source548 SHAd31031854a0b463feac9dcbbae0d0b388a7e8f6c920c85456ce7aed64a9f4ec7 đã khóa; job QEMU r2 mới bắt đầu, chưa ghi pass. [Technical](docs/development/ota-time-policy-catalog-ipc.md#t3d-composition-native-và-guest) cập nhật; collector còn phải kiểm terminal/reboot/package/hash/memory/provenance. Không commit/push/CI/board/tunnel/VM migration, goal P0 vẫn active và actual target/read floors/pins/prepare/U3D chưa xong.

## T3D QEMU r2 health failure và r3 diagnostics (01/12/2026)

R2 job45151 terminal/reaped exit1 sau129,444s guest test; packaging smoke OTA_HELPER_IMPORT_OK, actual four-source catalog chạy được, nhưng hồi phục sync sau invalid-time không đạt trial_candidate: Manager/Runtime khỏe, time_policy_applied/time valid, Connector archive_ready=false. Không boot2/pass; health gate giữ, không nới timeout/cap hoặc sửa cumulative faults để né. Đọc source cho thấy archive health dùng cumulative faults, fixture200ms/cap256/retention10ngày; native cuối173records, quota chỉ là giả thuyết cần stats thật, chưa kết luận app bug.

Theo [plan chẩn đoán](docs/development/ota-time-policy-catalog-plan.md#t3d-kế-tiếp-gom-composition-native-và-qemu), chỉ thêm bounded records/cursor/last_sequence/expired/faults/quota_observed quanh OTA phases trong gateway_update.py, không body/secret hoặc production C++/policy/limits. R2 serial/log/manifest/command giữ trong build/evidence/ota-u3c3b4-time-gateway/r2; [diagnostic audit](build/evidence/ota-u3c3b4-time-gateway/diagnostic-reuse-audit.json) xác nhận duy nhất harness file thay/tám binary SHA nguyên. R3 source548 SHA7517e91591e17b2d06a7a646cd06410adb7dc8701602a2981480c61eb6d1c94b đã khóa và QEMU mới đang chạy, chưa là fix/pass. Native-only collector đã đối chiếu đủ1278 test names,1277 pass/1 optional skip sourcef522f06d…; không chạy full lại cho diagnostics hoặc coi snapshot mới đã full pass. Technical cập nhật; P0 goal active, còn root cause/fix/regression/QEMU2boot rồi target/read floors/pins/prepare/U3D, không commit/push/CI/tunnel/board/đổi môi trường.

## T3D R3 observation và pending-capture regression CP0 (01/12/2026)

R3 job92408 và collector95693 đã terminal/reaped. [Observation evidence](build/evidence/ota-u3c3b4-time-gateway/r3-verification.json) xác nhận hai boot/19pha, source548 SHA7517e91591e17b2d06a7a646cd06410adb7dc8701602a2981480c61eb6d1c94b, bốn nguồn/version-content-format giữ qua reboot/producer mới, catalog denials7+time-store provisioning2/boot, import/package/hash đạt. Counters first boot131→150→152→154→158records/fault0/quota=false; min sampled MemAvailable98160KiB, max PSS Manager8160/Runtime7228/Connector8187/supervisor14277/updater file2683/catalog4864KiB, không reservation/peak đồng thời. R3 không tái hiện r2, diagnostics không là fix, chưa đóng finding hoặc lấy binary cũ làm header mới đã guest pass. Full Debug1277/1skip vẫn native snapshotf522f06d…; package r3/export18 files/hash284 rows+87 package rows/20 cleaned scratch giữ riêng.

Sau mọi job terminal mới thực thi [plan pending-capture](docs/development/ota-time-policy-catalog-plan.md#t3d-kế-tiếp-gom-composition-native-và-qemu): worker bị giữ callback, main capture sample1,25 rồi theo due gate capture2,5. Red case1 fail với due=true/fault1/cadence sai và SQLite reopen head2,5, chứng minh mất sample đầu. Đã sửa đúng EvnArchiveWorker::capture_due thêm guard mailbox chưa tiêu thụ, không queue/allocation/thread mới hoặc đổi health/quota/cadence/retention/TTL/RAM. [Worker technical](docs/development/ota-archive-capture.md#pending-telemetry-capture-và-backpressure) đồng bộ; direct capture bỏ qua gate vẫn overflow diagnostic. Không quy chắc r2 cho mailbox khi r2 thiếu counters.

CP0 sau fix **11/11 ArchiveCatalog component đạt**, regression giữ durable head1,25/fault0 và gate mở lại sau consume. [Evidence directory](build/evidence/ota-u3c3b4-archive-backpressure) giữ red/cp0 logs+reports; red header dựng ngược patch có SHA khớp frozen r3, red-source manifest đánh dấu reconstructed/regression source không đổi sau red. Current source548 SHAcdbd8d5020322088569c9de415a8351799b180ca6e19992921445c38e1cf0e9b đang freeze cho CP1 Debug/Clang19 TSan/ARM, ASan tiếp theo; chưa ghi CP1/process/full/QEMU source mới pass. Giữ old reports riêng, không dùng source cũ thay kiểm thay đổi concurrency. P0 active, còn integration/target/read floors/pins/prepare/U3D, không commit/push/CI/board/tunnel/migration máy.

## Pending-capture backpressure CP1, chuẩn bị composition mới (01/12/2026)

Source548 SHAcdbd8d5020322088569c9de415a8351799b180ca6e19992921445c38e1cf0e9b giữ freeze. CP1 **worker11/11+bridge12/12 mỗi Debug/strict ASan-UBSan/Clang19 TSan/ARM64 user-mode Cortex-A53** đạt; Connector process subset3 CTest mỗi Debug/ASan đạt, native gateway1/1 đạt102,07s test/102,14s CTest với fault0/quota=false. Các job18236/89622/10745/3720 đã terminal/reaped. Header sửa đúng pending guard, test durable first-sample chứng minh fix, không thay quota/health/cadence/RAM/TTL. [Technical worker](docs/development/ota-archive-capture.md#pending-telemetry-capture-và-backpressure) cập nhật; red source mapping dựng lại đúng SHA r3, không nhận đó là manifest đã pin trước red.

Sau CP1 mới chạy full Debug và QEMU r4 hai boot với artifacts đã rebuild; jobs mới đang live, chưa ghi pass. Không chạy lại full vì Markdown; lần này production header thay concurrency nên phải kiểm composition mới. R1 missing-module đã sửa, R2 exact cause chưa chứng minh, R3 observation riêng không là fix; không claim mọi lỗi đã hết. Collector mới còn phải đối chiếu full/guest/source/package/hash/memory/provenance trước chốt T3D. P0/OTA active và actual target/current-fallback reader floors/retention/pins/prepare/U3D còn mở; không commit/push/CI/board/tunnel/đổi môi trường.

## Chốt T3D CP2 trên source có backpressure fix (01/12/2026)

Các job full9503/QEMU56303/native-collector66270/final-collector90358 đều terminal/reaped, source freeze đã nhả. [Final verification](build/evidence/ota-u3c3b4-archive-backpressure/verification.json) xác nhận548 inputs SHAcdbd8d5020322088569c9de415a8351799b180ca6e19992921445c38e1cf0e9b, delta so R3 đúng worker header/test, red durable-first-sample failure và guard fix. CP1 worker11+bridge12 mỗi Debug/strict ASan-UBSan/Clang19 TSan/ARM-user, Connector subset3 CTest mỗi Debug/ASan, native gateway1/1 đạt102,07s. Full Debug **1278 pass/1 optional vpn-credential-store-process skip/0 fail trên1279**,412,36s; inventory đối chiếu đủ1279 names gồm regression mới. Caller production EvnListener đã audit dùng capture_due trước capture, không đổi direct overflow/health/quota/cadence/retention/TTL hoặc tăng buffer/thread.

QEMU r4 rebuilt đạt **hai boot/19pha Cortex-A53/RAM256MiB/hai Ethernet WAN-LAN**: actual primary/polling/time/archive catalog, applied/persisted version-content-format giữ qua reboot, Manager/producer/boot mới, Manager/Connector SIGSTOP expiry/recovery, invalid-time chặn trial rồi phục hồi, mọi archive observation fault0/quota=false. Bảy catalog permission denials+hai provisioning time-store read denials/boot; actual service UID/cap/NNP giữ. Min sampled MemAvailable96284KiB (~94,0MiB); max sampled PSS Manager8145/Runtime7226/Connector8166/supervisor14279/updater file2683/catalog4864KiB, không reservation/peak đồng thời hoặc board guarantee. Collector kiểm284 existing QEMU input rows+87 package rows,18 exports/package checksum/no private keys và20 cleaned scratch paths tách riêng; flags/descriptors/binaries/source trước-sau khớp.

[Worker technical](docs/development/ota-archive-capture.md#pending-telemetry-capture-và-backpressure), [composition/limits](docs/development/ota-time-policy-catalog-ipc.md#chốt-composition-t3d-sau-backpressure-fix), plan/QEMU README đồng bộ; Markdown sau final không build/test lại. R1 missing-module fix giữ smoke/hash; R2 exact origin chưa đủ counters để quy chắc, R3 diagnostic pass không được nhận là fix. Pending-overwrite có proof riêng và R4 kiểm binary mới; không claim mọi bug đã hết. File-model lost ACK/reboot receipt không là real A/B/RAUC install/boot trial/mark-good. Không commit/push/CI/HIL/board/tunnel hoặc đổi môi trường máy này; giữ file riêng người dùng.

T3D composition đạt CP2 theo phạm vi đã kiểm; whole C3B4/catalog/P0/OTA chưa hoàn tất. Tiếp tục [actual target/reader-floor handoff](docs/development/ota-target-catalog-plan.md#handoff-sau-time-policy-catalog-actual-target-và-reader-floors): protected platform observation và signed installed current/fallback support, actual updater-owned state/required completeness, cap4 retention/read floors/physical pins/maintenance/prepare/signature/job rồi U3D inactive install/trial/rollback. Direct-kernel QEMU thiếu A/B proof phải unknown/incompatible; không thu hẹp objective thành metadata-only pass. Giữ256MiB/hai Ethernet WAN/LAN, goal active và không tự commit/push scope mới.

## C4A storage/startup reader floors CP1 (01/12/2026)

Tự lập/tự duyệt [kế hoạch C4A/C4A2](docs/development/ota-storage-reader-plan.md) trong quyền tự động active; thay12 source/schema/test/tool files sau snapshotCDBD, không chỉnh file riêng người dùng. Release manifest thêm optional storage_support version1, yêu cầu minor/min-reader≥1 khi field có mặt; old bytes giữ nguyên và frozen old parser fail-closed. Pure storage assessment kiểm cả actual physical/logical formats, toàn bộ writer ranges của candidate/current/fallback, startup version và required owners đủ; missing/COW chưa có branch proof→unknown, mismatch→incompatible, issues≤16. Report không cấp signature/platform/completeness/installed proof hoặc install authority.

[C4A verification](build/evidence/ota-c4a-storage-readers/verification.json) chốt552 inputs SHA9272c288efa58e38814706196cf3607d9394acc0d15d71b165363509b1177c69, release19/storage28/verifier21 mỗi Debug+strict ASan/UBSan đạt, release19/storage28 ARM64 QEMU user-mode đạt và verifier/probe/helper ARM compile. Native signed LAB16 đạt; hai positives chạy riêng strict ASan/UBSan, raw old/new parser đối chiếu đạt, frozen native old reject signed field mới invalid_manifest/child_exit0. Frozen attempt đầu reuse ready staging exit3 không là parser proof; giữ log và sửa harness fresh root, product/source/bundle không đổi. Collector đọc compile_commands đúng Ninja sau lỗi lookup flags.make, không rerun tests; compile flags/binary SHA/ELF/source trước-sau khớp. Mọi handle đã terminal/reaped, freeze nhả; không full P0/QEMU guest/TSan hoặc tự commit/push/CI.

[Technical](docs/development/ota-storage-readers.md) đồng bộ. Đây là CP1 pure metadata/signature fixture boundary, chưa là actual target hoặc software/image support conformance. Tiếp tục C4B actual primary/polling/time/archive/updater-state và startup facts, C4C protected update-platform/installed current-fallback/artifact/ABI/boot/layout; cap4 retention/physical pins/maintenance/prepare/admission rồi U3D real inactive install/trial/rollback vẫn mở. Goal P0 active, giữ QEMU256MiB/hai Ethernet WAN-LAN, tunnel/board và commit/push scope mới để sau. Tư vấn VMware chỉ cho máy khác, không chuyển môi trường máy này.

## C4B1 actual updater journal CP0 và clock continuity review (01/12/2026)

Tự duyệt [C4B1 plan](docs/development/ota-storage-reader-plan.md#c4b1-trước-source-actual-updater-journal-inspection) theo quyền tự động. Thêm read-only TrialJournal::inspect exact full snapshot/CAS và actual disk raw SHA/format/sample/deadline, không init/reconcile/write hoặc mở writer thứ hai; UpdateWindow::sample dùng chung policy với live, local LAB storage-status cùng journal owner và bounded metadata output. Persisted format1/quota/phase/legacy command giữ, no completeness/physical pin/installed grant. [Technical](docs/development/ota-trial-journal.md#c4b1-đọc-kiểm-actual-updater-journal) và updater README cập nhật.

CP0 đầu inspection14+journal17+confirmation24+file-backend13 đạt; ota-update-process1 CTest/9 Python cases đạt9,836s. Review thêm clock1010→1005/offset104→96 giữa hai mẫu thực, dù từng mẫu còn hợp original issued window: regression1 đỏ với observation xuất sai. Copy pre-fix source SHA2ec15ce6d033e7358ab82d584c51c707216b2ab753d5698216d31b9c23955a1f trước sửa; giữ began sample và kiểm continuous_clock(began,sampled), lỗi chỉ window_closed/không fence storage khỏe. Bổ sung actual lost current/future format/unknown entry, inspection18 cases. Red source manifest dựng lại sau run, không nhận là pin trước red.

Current553 inputs SHAd416f06444a4d65600a35e2edb3f1a023d8486d6151a917692e0da89669ffa37 đang freeze CP1 Debug/strict ASan, ARM tiếp theo; chưa ghi post-fix/CP1/QEMU pass. [Evidence directory](build/evidence/ota-c4b1-journal-inspection) giữ CP0/red/log/source. Không full P0/TSan/guest mỗi component nhỏ hoặc commit/push/CI/board/tunnel. C4B2 actual projection/startup/backend-state/outer producer và C4C platform/signed current-fallback rồi retention/pins/prepare/U3D vẫn cần hoàn thiện; goal P0 active. Các câu hỏi tiến độ/build đã trả lời riêng, không chuyển môi trường máy này.

## Điều chỉnh tần suất build/test theo đợt (01/12/2026)

Theo yêu cầu trực tiếp của người dùng, cập nhật [testing checkpoints](docs/development/testing-checkpoints.md#gom-triển-khai-theo-đợt-trước-build-và-test): viết phần lớn luồng trong scope trước, gom một incremental build cho nhóm target ở CP0/CP1; không tự chạy ASan/ARM/full Debug cho mỗi component con. CP2 chốt đợt mới một full Debug và Release/ARM/QEMU cùng sanitizer subset theo thay đổi; CP3 giữ gate cuối và reuse kết quả hợp lệ. Lỗi compile/test cụ thể hoặc memory/race/boundary cần chứng minh vẫn được kiểm sớm, ghi lý do; sửa lỗi cần incremental rebuild, không hứa một lần build tuyệt đối. Chỉ Markdown ở điều chỉnh này, không build lại hoặc thay CI/flags/dependency/môi trường.

Các C4B1 jobs đã bắt đầu trước yêu cầu được thu kết quả để dùng lại; Debug/ASan terminal đạt, ARM vẫn đang chạy tại ghi chú này. Sau chốt source hiện tại sẽ gom bước C4B2/source projection/backend/startup thành đợt chức năng trước mốc kiểm tiếp theo. Goal P0 active, chưa có production release hoặc nghiệm thu boot A/B/board.

## Chốt C4B1 component và áp dụng batching mới (01/12/2026)

Debug91337/ASan65910/ARM57245/collector10381 đã terminal/reaped, source freeze nhả. [C4B1 verification](build/evidence/ota-c4b1-journal-inspection/verification.json) chốt553 inputs SHAd416f06444a4d65600a35e2edb3f1a023d8486d6151a917692e0da89669ffa37, delta9 source/test files so C4A. Inspection18+journal17+confirmation24+file-backend13+verifier21 (**93 unit mỗi Debug/strict ASan-UBSan**) đạt; process1 CTest/9 Python cases mỗi variant đạt10,333s/13,860s, hai signed-positive legacy/storage mỗi variant đạt sau rebuild. ARM64 Release inspection18 đạt user-mode Cortex-A53; updater/signature probe ELF AArch64 compile đạt. Collector kiểm flags/C++20/binary/source SHA và red copied cpp→fix delta khớp; không nhận reconstructed red manifest là pin trước run.

[Journal technical](docs/development/ota-trial-journal.md#c4b1-đọc-kiểm-actual-updater-journal), [file-backend commands](docs/development/ota-file-backend.md), storage-readers và updater README phản ánh kết quả thực. Persisted format1/quota/phase không đổi, inspection không write/init/reconcile hoặc thành physical pin/stable lineage/completeness/install grant. Chưa full P0/QEMU guest256MiB/TSan/HIL/real A/B cho source mới; không lấy CDBD guest cũ thay proof mới. Không commit/push/CI, giữ file riêng người dùng.

Các lượt vừa chốt đã bắt đầu trước yêu cầu giảm test; từ đây áp dụng batching trong testing-checkpoints.md: gom C4B2 contributor/projection/backend/startup và outer provenance thành đợt trước incremental build/test nhóm, CP2 mới full Debug/Release/ARM/QEMU và sanitizer theo phạm vi. C4C protected platform/signed installed current-fallback/artifact/ABI/boot/layout, cap4 retention/pins/maintenance/prepare/admission rồi U3D inactive install/trial/rollback vẫn mở. P0 active với RAM256MiB/hai Ethernet WAN-LAN, tunnel/board để sau, không tự commit/push scope mới.

## C4B2 viết nhóm source trước checkpoint (01/12/2026)

Theo quyền tự động và [batch plan](docs/development/ota-source-catalog-plan.md), đã viết cùng đợt startup raw metadata helper/READY của Manager-Runtime-Connector, Supervisor PID-bound receipt/clear restart, read-only actual FileTrialBackend ledger inspection, UpdateWindow::contains chung policy, source projection/collector và --catalog-config/storage-catalog trong cùng updater. Viết regression/helper/Backend/source/Supervisor và actual gateway oracle; chưa build/test từng component. Collector re-read journal/backend/control exact CAS/raw SHA, một Manager connection required time+archive và original deadline tổng500ms; no source write hoặc installer.

Source facts không giả control/retained formats từ active store metadata; báo unresolved/completenessfalse/persisted-startupfalse/installfalse. Main startup receipt là bytes service đã đọc, chưa là toàn persisted startup inventory hoặc file pin. Golden MODEL IDs site/network/runtime/connector đã khớp actual labels; update.state thêm ledger/admission và updater startup declarations, tổng6; copy fixture cũ vào evidence trước sửa. Tool signed LAB assertion đếm6 cho run mới, không chạy lại16 chỉ vì fixture/đếm hoặc sửa historical reports. [Technical](docs/development/ota-source-catalog.md) tạo cùng code, trạng thái chưa kiểm chứng.

Tiếp theo chốt incremental Debug build/test cả nhóm ở CP1; sanitizer/ARM/full Debug/guest gom CP2 target integration theo yêu cầu mới. Không source freeze/job nào của đợt này trước ghi chú; C4B1 jobs đã terminal. Goal P0 active: actual control/retention/floors, protected platform/installed current-fallback và pins/prepare/U3D còn mở, không commit/push/CI/board/tunnel; giữ file riêng người dùng.

## C4B2 checkpoint Debug: compile correction và source timestamp fix (01/12/2026)

Lượt build559 inputs SHA43df29d111233586202336e02d0f0f22c7ec7db5c6ac69e189823ec44aa7a035 dừng do -Werror range-loop JSON copy trong test mới; đổi đúng const-reference, r2 SHA68f48e4165fb52dc7cad914ef972aae22af6ba5aacf9ac5a3d64d41839f8cdc8, giữ object production và log cũ. Build r2 đạt48,131s; **124 unit** (startup3/source11/readers28/backend19/journal18/confirmation24/verifier21) đạt. Process6/8 đạt, hai lỗi chưa chốt: fixture wait all() trên state rỗng gâyKeyError; actual gateway storage source error5 do freshness lấy min child heartbeat cho cửa sổ500ms, trong khi các service phát health1s không cần đồng pha.

Theo [plan bổ sung](docs/development/ota-source-catalog-plan.md), sửa fixture chờ đủ3 services; Supervisor thêm original registry publication sampled_ms và collector dùng sample này. Giữ timestamp/age/timeout/progress của worker, cadence1s và total capture500ms; không retime child hoặc nới deadline để pass. Regression mới giữ riêng registry clock và worker clock, source tests12. [Technical](docs/development/ota-source-catalog.md) đồng bộ. R3 job8645 đang chạy subset affected, chưa ghi pass; r2 failed log/native trace/source snapshot giữ trong build/evidence/ota-c4b2-source-catalog. Không chạy lại full Debug/ASan/ARM hoặc signed16.

Goal active; unresolved control/retained/persisted-startup/protected installed/platform/pins/prepare/U3D giữ gatefalse. Không commit/push/CI hoặc board/tunnel, giữ file riêng người dùng.

## Chốt C4B2 CP1 theo nhóm, tái sử dụng kiểm thử liên quan (01/12/2026)

Theo [kế hoạch đã tự duyệt trong scope tự động](docs/development/ota-source-catalog-plan.md), viết startup helper/receipts, Supervisor registry sample/PID lifecycle, actual read-only backend và unified source collector/updater/gateway cùng đợt trước build. Sửa compile Werror/test fixture/timestamp/session ownership/launch identity bằng incremental affected targets, không chạy lại full matrix mỗi sửa nhỏ. [Technical](docs/development/ota-source-catalog.md), storage-readers/trial-journal/file-backend đồng bộ. Collector cuối65763 và các jobs96835/34814/8645/4447/38902/71480 đã terminal/reaped, không còn build/test/collector live; source freeze nhả.

[Final verification](build/evidence/ota-c4b2-source-catalog/verification.json) khóa559 inputs SHAe66fced809316b0303fb185235b2eaedf77c0c52f66ebd1c2ed2ae0f17ddc288, base7be91564e60e81596e955ad0841f7b60a1622ade/worktree chưa commit. **126 unit và tám process/gateway cases liên quan đạt**:113 unit r2 còn nguyên inputs, source12/session1 r4, Supervisor3 r3, legacy IPC3 r4, default updater và gateway r5; collector kiểm source/binary/flags còn khớp. Đây là reuse snapshot có phạm vi, không full current-tree CTest. Default file-only chín Python cases chạy lại9,74666s sau fixture identity đổi. Native gateway104,249s kiểm enrolled/process_resumed, năm owner và raw local hashes/startup PID/hash độc lập, lost ACK86/resume zero confirm dispatch, actualUID21005/groups[21001]/cap0/NNP, bảy permission denials, archivefault0/quota=false. Sampled updater PSS12241KiB là native host; shared catalog cùng PID không cộng thành hai process, không reservation/QEMU256MiB/board guarantee.

R2 all(empty) và freshness min worker heartbeat đã sửa: chờ đủ3 services, dùng original Supervisor registry publication sample, không retime health1s hoặc nới500ms. R3/R4 chẩn đoán duplicate session và endpoint permission giữ logs/probe: profile256 cap1 cần cùng client; fixture unified dùng normalized identity đã provision group21001, default file-only vẫn groups[]. Transport catch-all còn có thể báo clock khi startup endpoint exception, không chứng minh clock discontinuity; không bypass clock hoặc mở ACL để pass. C4A signed MODEL4 startup declarations/raw bundle giữ nguyên evidence cũ; MODEL mới6 dùng future run, signed16 không rerun ở đợt này.

Không ASan/TSan/ARM/Release/full Debug/QEMU guest mới ở CP1 này, theo [batching/checkpoints](docs/development/testing-checkpoints.md#gom-triển-khai-theo-đợt-trước-build-và-test); không dùng T3D guest cũ làm proof source mới. Chỉ Markdown sau collector nên không build/CTest lại. Không commit/push/CI/board/tunnel/đổi môi trường, giữ file riêng người dùng. catalog_complete/control_and_retained_inventory/persisted_startup_verified/install_authority luôn false; active Manager metadata chưa là toàn actual disk inventory. Goal P0/OTA còn active: nhóm tiếp theo cần actual read-only control/retained inventory, protected target/signed installed current-fallback, full startup policy và retention/pins/maintenance/prepare/U3D. Gom tối ưu parse startup/context lặp cùng đợt sau thay vì một lượt build riêng.

## C4C1 triển khai inventory cấu hình theo nhóm trước build (01/12/2026)

Tiếp tục goal active, tự duyệt [plan](docs/development/ota-config-inventory-plan.md) trước sửa source. Thêm public owned ConfigStorageInventory/result và FileConfigStore::inspect_storage(fullCAS,FileOperation); decode journal/binding thuần dùng lại strict checks, loader nhận same raw manifest view. Đọc actual control/operations/reset/all bindings và mọi generation kể cả unreferenced, validate payload rồi thả từng generation scratch, re-read raw hashes/directory shape/root trước return. Window≤500ms không renew, giữ no-write/no-sync/no-reconcile/GC và cap4 deployment; không giả ops/retained formats từ active writer. Tối ưu updater skip startup parsing ở file-only/reuse valid context cùng đợt, không tách thành build riêng.

[Technical](docs/development/ota-config-inventory.md) và regression/CMake viết cùng nhóm trước build; **chưa build/test source mới**. Tiếp theo một incremental Debug cho affected targets, file-store/reset/inventory/source và process file-store/updater/gateway; sanitizer/full/ARM/QEMU gom CP2 owner/wire integration. Không proto/descriptor/role migration hoặc complete/install grant; owner IPC handoff/protected target/current-fallback/pins/prepare/U3D vẫn mở. Không commit/push/CI/board/tunnel hoặc đổi môi trường; giữ file riêng người dùng.

## Chốt C4C1 CP1 actual storage inventory, chưa IPC handoff (01/12/2026)

[Plan](docs/development/ota-config-inventory-plan.md)/[technical](docs/development/ota-config-inventory.md)/[verification](build/evidence/ota-c4c1-config-inventory/verification.json) chốt561 inputs SHA3642ab88afcae9058276811b1f280451e4fcccbc72eed2c44458c017abb9c415, sáu source/build/test inputs đổi so C4B2. Viết cả nhóm trước build: API đọc kiểm actual control/operations/reset/all bindings/all generations, strict raw integrity/full CAS/readback/directory/lock proof, metadata owned/window≤500ms/no effects; tối ưu updater skip/reuse startup context cùng đợt. Persisted formats/retention cap4/IPC descriptors/dependency giữ nguyên. Không source riêng người dùng bị ghi đè.

R1 build86,223s đạt; file-store128 có15 failed mới vì đọc reserved owner.lock invalid_path, chưa chạy source/process sau fail. Giữ log/source manifestba8e9e37df609998b6cfc8a2a28375aab45c7c7c9ed4e284db7664a44a4cb90d. Sửa đúng inspector dùng check_root pinned identity+listing size0 trước/sau, thêm nonempty-lock test; không nới adapter/path ACL. R2 rebuild affected14,690s; **129 store/reset/inventory (28 mới)+12 source =141 unit đạt**, process file-store1,28625s/5 Python cases, updater10,0627s/9 Python cases, native gateway100,920s đạt. Gateway giữ actual UID21005/groups[21001]/cap0/NNP, shared IPC one-client/denials7, archivefault0/quota=false, ACK86/resume zero dispatch; sampled native updaterPSS11553KiB không là QEMU256MiB/reservation/board proof. Collector đối chiếu source/binaries/ELF/C++20/Werror/no-sanitize và descriptors, mọi handle80863(exit1)/4141(exit0)/final collector đã terminal/reaped, freeze nhả.

Inventory mới chỉ gọi trực tiếp trong storage tests; gateway là regression new codecs/parse optimization/existing five-owner capture, chưa owner/IPC physical inventory handoff hoặc complete catalog/install grant. Không ASan/TSan/Release/ARM/full Debug/QEMU guest/HIL/CI mới theo batching; Markdown cuối không build/test lại. Không commit/push/board/tunnel/đổi môi trường máy này. Goal P0/OTA active: tiếp tục feature-gated owner/IPC handoff, observed mixed-format ranges và known absence (reset chưa có), giữ writer-floor kiểm cả candidate/current/fallback; rồi protected target/signed installed current-fallback/startup/retention/pins/maintenance/prepare/U3D. Không giả unknown thành version1 hoặc bỏ bản lưu khỏi requirements.

## C4C2 nối actual inventory theo nhóm trước build (01/12/2026)

Tự duyệt [plan](docs/development/ota-inventory-ipc-plan.md) trước source trong quyền active. Đã viết compact storage summary giữ all-generation ranges/known absence, StoredFormat assessment dạng exact/range/absent exclusive; three owner worker/pool8/queue cũ đọc actual theo opt-in, hard disk failure bỏ authority; negotiated feature mới manager.config.storage-inventory.v1 qua optional GetConfigCatalog tag3/ConfigCatalog tag11 giữ tags58/59/legacy bytes. Client/server/pre-scan/role64/correlation/expiry/cap4096, unified updater bắt buộc ba config summaries qua cùng bốn remote calls/session/deadline500ms, projection/report giữ catalog_complete/installfalse. Gateway oracle mới tự hash raw control/binding/manifest roots và gộp actual versions để đối chiếu, không chỉ tin bool/hash từ service.

[Technical](docs/development/ota-inventory-ipc.md) cùng unit storage/readers/owner/adapter/codec/raw-peer/gateway viết trước checkpoint. Protoc36.2 version check và descriptor-only generation đạt, host protoc SHA922558368451cd765731bef4958dbbc707a70400f20f21ced126e18c7d86d6ef; Manager descriptor b659e94a0766ee76ab07ad3c6c70a8971ad17252eed7ce097c64b0f3b9b1baf6, fixture cập nhật, Runtime unchanged. **Chưa build/test source C4C2**, chưa ASan/ARM/full/QEMU; không nhận generator là compile pass. Goal active với256MiB/two NIC, actual protected target/installed current-fallback/startup/pins/prepare/U3D còn mở, không commit/push/CI/board/tunnel/đổi môi trường. Tiếp theo một incremental build và tests cả nhóm, lỗi cụ thể mới rebuild subset.

## C4C2 kiểm theo phạm vi, giữ mở recovery reliability CP2 (01/12/2026)

Theo [plan](docs/development/ota-inventory-ipc-plan.md)/[technical](docs/development/ota-inventory-ipc.md), đã nối actual scan/compact ranges/known absence trên worker primary/polling/time, cùng pool8/queue/session/cap4096, qua negotiated manager.config.storage-inventory.v1 tới unified updater. Old exact stored formats và metadata-only captures giữ; hiện control_and_retained_inventory true chỉ khi ba actual config inventories đủ, catalog_complete/persisted_startup/installfalse. Reader assessment kiểm actual range endpoints và cả writer floors ba phía kể cả known absence. Descriptor Manager b659e94a0766ee76ab07ad3c6c70a8971ad17252eed7ce097c64b0f3b9b1baf6; audit strip hai fields/hai messages/synthetic optional oneofs khôi phục SHA b6357057… chính xác, Runtime unchanged. Initial collector thiếu synthetic oneofs đã sửa ở evidence, không source workaround.

[Final verification](build/evidence/ota-c4c2-inventory-ipc/verification.json) khóa562 inputs SHA09a8b26471fd3e8d502b26e2687bcca111938497b4beaac0dd29ecbcdfc4ea01, base7be91564e60e81596e955ad0841f7b60a1622ade/worktree chưa commit. **449 unit theo mười nhóm đạt**:290 storage/readers/source/primary/time dùng r1 (exercised code không đổi), wire94/client24 r4 dùng composite gate cuối, polling11/config bridge11/time bridge19 relink+run r5. Sáu legacy process results r2 trước composite gate được ghi snapshot riêng; final gateway r5 đạt101,990s, native actual five-owner capture và raw-file fingerprint/ranges đối chiếu độc lập cả ba stores ở enrolled/process_resumed, Manager/Connector stall-recovery, time faults, lost ACK86/resume zero dispatch, UID21005/groups[21001]/cap0/NNP/shared client/denials7, archivefault0/quota=false. Sampled updater PSS12702KiB native không là guest256MiB/board reservation. Không nhận đây là full current-tree CTest matrix.

Review bổ sung tìm composite feature gap phía server: query/reply inventory+time-policy từng chỉ check inventory, client preflight không đủ cho raw peer. Đã sửa server kiểm cả hai trước dispatch/send và raw-peer negative/positive/forced reply regression đạt. R1 test unknown tag3 nay hợp lệ đổi unused4/12; R3 positive helper renegotiate session sửa fresh peer, không nới product. R4 gateway một lần unavailable sau Connector SIGCONT trong healthy8s, cause chưa chứng minh; R5 chỉ thêm failure-only health/archive diagnostic và same binaries pass. **Recovery reliability vẫn mở ở CP2**, không gọi log/rerun pass là publisher/clock fix hoặc kết luận mọi bug hết.

Jobs38856(exit1),45294(exit0),41732(exit1),2249(exit1),86268(exit0),33407(exit0) và collectors đều terminal/reaped; freeze nhả, không còn build/test live. Technical architecture/schema/readers/source/updater docs đồng bộ; Markdown cuối không build/test lại. Không ASan/TSan/Release/ARM/full Debug/QEMU guest/HIL/CI/commit/push/board/tunnel mới, giữ file riêng người dùng. Goal P0/OTA active: tiếp tục protected update-platform/actual ABI-layout-boot và signed installed current-fallback conformance, persisted startup/required source policy, retention/pins/maintenance/prepare/U3D. CP2 phải kiểm reliability issue bằng diagnostics nếu tái hiện, gom matrix theo batching, RAM256MiB/hai NIC WAN-LAN; không gắn production/A-B proof cho metadata/file model.

## C4D1 protected policy và signed release-file inventory trước build (01/12/2026)

Tự duyệt [plan](docs/development/ota-protected-release-files-plan.md) trước source trong quyền active, sau C4C2 collectors terminal. Đã viết immutable strict update-platform/installed-reference documents, schemas/model fixtures, Linux protected root/record/file pins và component hashing64KiB đối chiếu exact live SignatureVerifiedRelease; role/current/fallback/release/manifest/bundle/component set phải khớp, original clock/deadline/cancel/suspend và fresh-view≤500ms không renew. No writes/cleanup/thread/slot effect, bounded bytes/FDs. Trusted bootstrap authority UID default0, unit fixture UID không thay production separation. Platform declarations không tự thành observed capabilities; verified files không là running PID/rootfs/slot/verity/A-B hoặc reader conformance.

Hai target mới + parser/native filesystem/signature-view regression và [technical](docs/development/ota-protected-release-files.md) viết cùng nhóm trước checkpoint; **chưa build/test source C4D1**. Tiếp theo một Debug incremental cho deployment/files và existing verifier21/staging tests liên quan, không ASan/full/ARM/QEMU mỗi component. Không thay IPC/verifier protocol/dependency/persistent config format, không commit/push/CI/board/tunnel hoặc file riêng người dùng. Goal active: target assembly/actual boot+installed current-fallback, persisted startup/required sources/reader floors/pins/prepare/U3D còn mở. C4C2 recovery unavailable sau SIGCONT chưa có cause/fix, vẫn gate CP2.

## C4D1 CP1 Debug và gom kiểm theo nhóm (01/12/2026)

Theo quyền tự triển khai active và yêu cầu gom code trước build, tiếp tục đúng
[plan](docs/development/ota-protected-release-files-plan.md)/[technical](docs/development/ota-protected-release-files.md).
R1 compile lỗi test sha256 field, r2 parser10/files25/26; sửa test giữ đúng original
cancellation và tách clock regression, không nới product guard. Review cùng nhóm
thêm FD/stat pins cho từng intermediate directory dưới protected root, chặn thay
grandparent rồi chuyển nguyên child directory dù leaf inode/mtime/ctime giữ nguyên.
API/schema/verifier/IPC/dependency/persistent config format không đổi trong sửa r3.

[Verification r3](build/evidence/ota-c4d1-protected-files/r3/verification.json) khóa572
source inputs SHA5362f10286d3ce2414243020eb9e4866e7ae8043e32a959163916660ae67ff04,
13 source/build/schema/fixture/test inputs thay đổi so C4C2. Một incremental Debug
build target files đạt9,697s; files28/verifier21/staging23 đạt (72 case chạy mới),
parser10 tái dùng r2 vì exercised inputs không đổi và binary hash giữ nguyên.
82 case theo phạm vi, không full Debug matrix. Job8166 terminal/reaped exit0,
freeze nhả. Không ASan/TSan/Release/ARM/QEMU/HIL/CI/commit/push/board/tunnel mới;
file riêng người dùng giữ nguyên. Markdown cuối chỉ kiểm nội dung/link/diff.

Protected policy và signed matching actual files đã có CP1; synthetic trusted
reader không là cryptography proof. Actual signed bundle + installed files,
running PID/rootfs/active-fallback slot/verity/reader conformance và persisted
startup/required-source/retention/pins/prepare vẫn cần nối target trước CP2/U3D.
C4C2 recovery unavailable sau Connector SIGCONT vẫn mở, chưa có root cause/fix.
Goal P0/OTA active; gom tiếp luồng actual sources trước checkpoint tích hợp,
RAM256MiB/hai NIC WAN-LAN, tunnel/board và real A/B evidence để đúng scope sau.

## C4D2 installed pair và actual signed LAB checkpoint (01/12/2026)

Tự duyệt [plan](docs/development/ota-installed-pair-plan.md) trong quyền active,
gom API/tests/probe/script/technical trước Debug. Đã factor private capture dùng
chung single/pair, tạo immutable VerifiedInstalledPair chỉ sau khi cả current và
fallback hash xong và recheck. Freshness500ms tính sau cả cặp, original deadline/
stop/clock/suspend/wall giữ nguyên. Roles/slot labels/root inodes riêng, lỗi một
bên chặn/fence cả cặp. Typed assess_installed_storage lấy required owners từ
protected policy, kiểm live inputs trước/sau shared reader assessment. Không cấp
installed-running/boot/ABI/actual-target/install proof từ label hoặc report.

[Verification r3](build/evidence/ota-c4d2-installed-pair/r3/verification.json) khóa574
inputs SHA1c1983b42c8b7f2c4cee983891edc401705932024a7c69d7afc2d5c20f6cbaa1,
sáu delta inputs so C4D1. Group build18,823s đạt, files38/39 vì fixture cố import
hai candidate vào staging. Giữ product single-candidate contract: unit thả/discard
old ready, probe dùng ba root LAB riêng cùng serial process. Rebuild files/probe
10,071s, case lỗi0,321s và readers31/0,674s đạt; product library giữ SHA nên reuse38
case r1. **70 unit có evidence đúng snapshot**, không nhận tất cả chạy lại r3.

Native r2 dừng RAUC squashfs4096 quá nhỏ; script MODEL thêm deterministic64KiB,
không đổi production C++. R3 native-only **12 signed integration cases đạt2,541s**,
three distinct-release bundles xác thực bằng pinned RAUC/native verifier, actual
component bytes match; tamper/missing/role/slot/digest/CA errors bị chặn. Synthetic
storage/startup requirements được đánh dấu fixture; MODEL không bootable rootfs,
không actual owner catalog/current-running/verity/slot/boot/A-B proof. Binaries và
library không đổi trước/sau; keys LAB mới chỉ ở /var/tmp cách ly, không source/log.

[Technical](docs/development/ota-installed-pair.md) đồng bộ code/lifetime/limits;
jobs3213/56780 exit1 và59855 exit0 terminal/reaped, freeze nhả. Không source schema/
IPC/verifier protocol/dependency/persistent format đổi; API additive/enum append.
Không sanitizer/full Debug/Release/ARM/QEMU/HIL/CI/commit/push/board/tunnel mới,
file riêng người dùng giữ nguyên. Goal active: nối actual Linux platform/ABI/RAM,
running PID/rootfs/boot/current-fallback provenance và persisted startup/owner
composition; maintenance/pins/prepare/U3D tiếp tục sau đó. C4C2 SIGCONT recovery
issue còn mở; chỉ chạy matrix gom CP2 khi cả luồng đã nối ổn định.

## C4D3 actual Linux/startup sources và updater v2 checkpoint (01/12/2026)

Tự duyệt [plan](docs/development/ota-runtime-sources-plan.md) trước source, gom
native/self facts + protected startup equality + collector/app/schema/fixtures/
test/technical vào một đợt. ObservedLinuxSystem đo actual boot/time/mount namespace,
kernel/self ELF/loaded libc và kernel memory; không nhận platform declarations
làm fact. Startup view giữ root/parent/leaf pins,≤8 files16KiB/hash expected từ
applied receipt, không giữ raw secrets. Common FD/Guard tách private header giữ
semantics original stop/clock/window/freshness≤500ms. V2 opt-in root/stable component
paths, authority UID0 ở bootstrap, reader support1..2 đúng fixture; v1 giữ legacy
behavior/output. Collector kiểm boot/ns khớp IPC và trước/sau, không thêm session/
thread/listener/owner hoặc tăng cap/quota. startup_files_match_receipts chỉ là raw
equality; persisted_startup_verified/catalog_complete/install_authority vẫn false.

[Verification](build/evidence/ota-c4d3-runtime-sources/verification.json) khóa580
inputs SHAdd52edf017a504349f1601d43f523ec7765a0cad61f6d5d5c5b36c5225266fc5,
18 delta inputs so C4D2, base7be91564e60e81596e955ad0841f7b60a1622ade/worktree chưa
commit. **Một group incremental Debug51,567s đạt;97 unit mới đều đạt** (runtime11/
files39/source15/readers32). Legacy ota-update-process12,189s; gateway-update
101,835s, một CTest không skip; actual signed MODEL integration12/12 đạt2,373s
với declaration mới, không lặp variant/full matrix mỗi helper.

[Gateway report](build/evidence/ota-c4d3-runtime-sources/native-gateway-report.json)
được collector kiểm v2 enrolled/process_resumed; actual ELF62/x86_64-linux-gnu/
glibc-2.39/kernel/boot/ns/memory qua oracle riêng. Thay file manager startup khi
service vẫn dùng receipt cũ bị chặn, restore exact bytes chỉ fresh capture mới đạt.
UID21005/groups[21001]/cap0/NNP theo fixture, một client, denials7, lost ACK86/
resume zero confirm dispatch, stall recovery và archivefault0/quota=false đạt.
Native MemTotal8054420KiB/sampled updater PSS12460KiB không là board reservation
hoặc guest256MiB evidence. C4C2 SIGCONT unavailable issue trước vẫn chưa có root
cause/fix; pass lần này không đóng reliability gate.

[Technical](docs/development/ota-runtime-sources.md)/README/schema/docs đồng bộ.
Job85624/collector terminal/reaped exit0, freeze nhả; Markdown cuối chỉ content/
link/diff, không test lại. Không ASan/TSan/full Debug/Release/ARM/QEMU/HIL/CI/commit/
push/board/tunnel mới, file riêng người dùng giữ nguyên. Goal active: actual
Supervisor PID/starttime/executable + protected producer và persisted startup
authority, signed current/fallback+platform/owner assembly, maintenance/pins/
prepare/U3D inactive install/trial/rollback. Tiếp tục RAM256MiB/hai NIC WAN-LAN
ở checkpoint target; giữ boot capabilities unknown khi direct-kernel thiếu proof.

## C4D4 Supervisor process source đang triển khai trước checkpoint (01/12/2026)

Tự duyệt [plan](docs/development/ota-supervisor-process-plan.md), C4D3 jobs đã
terminal. Survey thực: root đọc child UID21001 executable, watcher UID21005 pin
pidfd/đọc birth được không thêm ptrace. Đã viết root Supervisor opt-in measured
PID/birth/executable/credentials publication0640 gid reader,100ms cache giữ sample
gốc; native protected read-time publication copy/atomic retirement, live pidfd set,
current-file identity matcher; actual system PID ns/self stamp. Typed Supervisor
view và collector/settings v3 lấy protected receipts, semantic CAS trước/sau IPC,
không FIFO→authority. Reader support1..3/schema/fixtures/test cùng source.

[Technical](docs/development/ota-supervisor-process.md) ghi API/ownership/lifetime/
trust/compatibility; **chưa build/test source C4D4**, không nhận C4D3 pass cho tree
mới. Đã viết C++ atomic/liveness/file-match, Python actual credential/same-PID exec,
gateway writable/stale publisher/forged FIFO và reader-floor regressions; tiếp tục
review tĩnh rồi một Debug checkpoint chung. Source chưa freeze, không job build
live. Full matrix/ARM/QEMU256MiB hai NIC hoãn tới CP2; không commit/push/board/tunnel.
Goal active: nối signed installed pair vào main target assembly, actual boot/image
conformance và maintenance/pins/prepare/U3D còn mở; C4C2 reliability chưa có fix.

## C4D4 checkpoint native protected Supervisor/PID source (01/12/2026)

Theo [plan](docs/development/ota-supervisor-process-plan.md)/[technical](docs/development/ota-supervisor-process.md),
đã nối root Publisher actual PID/birth/ELF stat/credentials,100ms cache giữ sample
gốc, file0640 gid reader; updater cap0 dùng protected root publication + native
pidfd/starttime. Immutable copy chấp nhận atomic inode retirement theo rule riêng,
release/startup files vẫn strict; settings v3 publication root/path riêng để dùng
RAM mà config vẫn persistent. Collector lấy protected receipt, semantic CAS trước/
sau IPC, chặn caller FIFO giả và clamp freshness cả publisher/child samples. API
current-file image match có cả updater self stamp; chưa nối signed installed pair
vào main catalog, không tạo image/boot/install authority từ metadata.

[Verification](build/evidence/ota-c4d4-supervisor/verification.json) khóa582 inputs
SHA35aec766880f05e93d6474ae409ac242ac384e80e0c04c2a4ebbe25d0421ba64,20 delta
inputs so C4D3/base7be91564e60e81596e955ad0841f7b60a1622ade. **Một incremental
group Debug48,196s;106 unit mới đều đạt** (runtime17/files40/sources16/readers33).
Ba process CTest không skip đạt15,098s, gồm4 Python actual UID/image/same-PID exec/
exit tests, existing Supervisor startup/maintenance và legacy updater. Gateway
v3 đạt103,967s wall; collector kiểm actual protected source at enrolled/process_resumed,
kernel PID/image oracle, forged FIFO/writable publication/stale stopped publisher/
changed startup bị chặn và fresh recovery. UID21005/groups[21001]/cap0/NNP, same
client, denials7, lost ACK86/resume zero confirm dispatch, archivefault0/quota=false.
12 actual signed MODEL cases support1..3 đạt2,592s; source/probe types giữ rõ crypto/
file proof riêng actual source/main installed/boot composition còn thiếu.

Native sampled updater PSS12353KiB không là guest/board256MiB reservation; /run RAM
mount/tuổi thọ eMMC chưa được chứng minh bằng temp-root test. C4C2 SIGCONT unavailable
vẫn chưa có root cause/fix, pass này không đóng reliability gate. Job51739 terminal/
reaped exit0, freeze nhả, docs/schema/README/SESSION đồng bộ; Markdown cuối không
test lại. Không ASan/TSan/Release/ARM/full Debug/QEMU/HIL/CI/commit/push/board/tunnel
mới, giữ thay đổi riêng người dùng. Goal active: protected installed trust/bootstrap,
signed current/fallback/candidate + actual PID/owner/platform assembly, real
rootfs/layout/boot/pins/maintenance/prepare/U3D. CP2 gom target256MiB/hai NIC khi
luồng đã nối đủ, không ghi file model hoặc native pass thành actual A-B proof.

## C4D5 đang triển khai theo nhóm trước build (02/12/2026)

Tự duyệt [plan](docs/development/ota-installed-catalog-plan.md) theo quyền P0 active;
[technical](docs/development/ota-installed-catalog.md) ghi actual implementation
và phần chưa kiểm. Đã viết pinned immutable Root bootstrap, strict parser/schema,
source.capture_current, main installed-catalog assessment và native signed MODEL
fixture/helper. Update.state index family v1 và installed-trust startup reader đi
cùng fixtures/regression; không đổi staging bytes/limits hay dependency/IPC.

Theo yêu cầu gom công việc, chưa build/test C4D5 sau từng helper/file; sẽ một
incremental Debug group và direct integration khi static review cả nhóm xong.
Không coi code vừa viết là pass, không full matrix/ASan/TSan/ARM/QEMU mới. Existing
C4D4 results chỉ là baseline. Giữ source uncommitted, không push/CI/board/tunnel;
C4C2 reliability và actual boot/layout/verity vẫn mở. Mục tiêu RAM256MiB/hai NIC
WAN-LAN giữ cho checkpoint target. Không install authority từ signed MODEL.

## C4D5 native installed catalog checkpoint (02/12/2026)

Theo quyền P0 active/[plan](docs/development/ota-installed-catalog-plan.md), đã nối
Root pinned installed-trust bootstrap/strict schema/request parser, ba signed
archives/current-fallback file trees, actual four current executable identities,
source.capture_current và real retained owner/storage/startup readers vào main
updater. [Technical](docs/development/ota-installed-catalog.md) và
[checkpoint](docs/development/ota-installed-catalog-checkpoint.md) phân biệt typed
proof với MODEL/full boot/install còn thiếu. R6 hết credits nên lệnh test chưa
chạy; sau người dùng nạp credits đã tiếp tục đúng checkpoint, không bỏ test gate.

Đã sửa native umask0177 incoming0600 bằng checked-FD0700 và producer freshness
gap: Supervisor opt-in publication100ms độc lập dirty, không renew service health
hoặc nới consumerTTL500ms. Native source diagnostic stage/error giữ lỗi thật.
Model bổ sung actual reset v1 của ba Manager owners, staged index v1/update.state
và installed-trust startup reader; không thay store/index bytes, caps/NNP, IPC,
dependency hoặc số cổng. Fixture Root-owned public reader tools/CA provisions giữ
hash verification và private signer outside gateway; never install host block.

Final [verification](build/evidence/ota-c4d5-installed-catalog/r7/verification.json)
khóa589 inputs SHA24be59453f8185535f5b59a86d20e6f9240a7dbe0bd27b3f1fd61ff509bf8123,
base7be91564e60e81596e955ad0841f7b60a1622ade, worktree uncommitted.142 units liên
quan đạt, fresh files40/source22/readers36 và reuse runtime19/staging25 đúng inputs;
Supervisor2 process CTests/6 Python cases, legacy updater và native gateway104,653s
đạt,12 actual signed-pair cases2,237s đạt. Main shared storage compatible/7 startup
requirements/current four files verified; busy/wrong identity/same bytes wrong
running inode/bootstrap replace đều blocked và restore fresh assess đạt.

Native UID21005/groups[21001]/cap0/NNP, one Manager client/denials7, lost ACK86 và
resume confirm calls0; archive faults0/quota=false, source fault flags kiểm đủ.
Native sampled PSS13382KiB không là target RAM reservation. Artifact checksums và
source unchanged/no unit skip audit lưu trong evidence, mọi job đã terminal/reaped.
Một group Debug75,772s, lỗi mới chỉ narrow build10,551/42,737/17,472/8,159s; Python
và Markdown không rebuild C++. Không full Debug/Release/ASan/TSan/ARM/QEMU/HIL/CI/
commit/push/board/tunnel mới, giữ thay đổi riêng người dùng.

Goal còn active: actual platform/rootfs/layout/boot/counter/image conformance,
maintenance/pins/prepare/U3D install-trial-rollback; target unknown/install=false
giữ đúng. CP2 gom ARM/QEMU256MiB/hai NIC WAN-LAN cùng sanitizer/Release theo phạm vi.
C4C2 SIGCONT reliability vẫn chưa có root-cause fix; không đóng bằng C4D5 pass.
Docs cuối chỉ kiểm link/diff/nội dung, không chạy lại các tests đã đạt.

## U3D1 bắt đầu nền QEMU bootloader (02/12/2026)

Tự duyệt [plan](docs/development/ota-qemu-uboot-plan.md) theo quyền P0 active;
C4D5 source589 checkpoint đã terminal và so unchanged. Đối chiếu official U-Boot/
RAUC docs và actual cached Ubuntu metadata: QEMU direct-kernel không có boot state
để cấp source A/B. Pin u-boot-qemu2025.10-0ubuntu0.24.04.4/all SHA997cd55ca82e64163595249d1b8117732e6ad4c22a67634e605286cc61508c27,
đã viết isolated HTTPS/package prep, không host install hoặc device writes.
[Technical](docs/development/ota-qemu-uboot.md) ghi phần chưa chạy; chưa boot firmware,
chưa A/B Linux/fallback hoặc real gate. Source/catalog hiện tại không được nâng
capability; target/install unknown-false giữ nguyên. Tiếp tục gom boot image/script/
guest assertions rồi một checkpoint Python/QEMU256MiB/hai Ethernet, không C++
full matrix sau từng helper. No commit/push/board/tunnel, giữ unrelated edits.

## U3D1 stock CFI failure và source-build workaround (02/12/2026)

Prep firmware stock SHA/payload đã đạt. Image/script/guest/source594 freeze SHA
d9e42871c737a3b72489fda1cf80c81ef8cb55f03c1077ac6b03ff1e1457408e có shell syntax
và3 Python cases pass, QEMU256MiB/hai NIC đã boot U-Boot thật/chọn B/decrement
B_LEFT0 nhưng CFI saveenv timeout, script chặn trước Linux. Job51942 terminal1,
QEMU killed/reaped theo deadline. Wall-clock control vẫn fail trong0,403s; source
thêm fail-fast để không chờ150s ở error prompt. Không có Linux A/B/install pass.

[Plan](docs/development/ota-qemu-uboot-plan.md)/[technical](docs/development/ota-qemu-uboot.md)
ghi primary QEMU2343 và actual8.2.2 Ubuntu1.18, source package2025.10 orig+distro
hashes verified, private bison/flex deps. Tự duyệt build qemu_arm64 firmware với
one config delta buffered CFI write disabled, giữ real word-programming/saveenv/
CRC. Local format2 metadata không là Core authority. Không sửa cached firmware/
emulator, không apt install/board/host block writes. Build firmware rồi rerun same
readonly images với fresh env, không C++ app/full sanitizer matrix.

## U3D1 actual U-Boot/Linux fallback đã đạt (02/12/2026)

Theo quyền tự động active/[plan](docs/development/ota-qemu-uboot-plan.md), tiếp tục
đúng job dở sau nạp credits, không khởi động trùng. R3/r4 word CFI/env16KiB đơn lẻ
đều boot Linux B rồi timeout lúc saveenv cho A, log giữ riêng; monitor word counter
tiến chứng minh không nên quy kết deadlock. Upstream env/flash.c ghi lại sector dư.
Đã thêm LAB patch no-op đúng port width, pin SHA trong dependency lock, hai config
deltas buffer-write/ENV_SIZE, giữ erase geometry/security/CRC. NOR fresh0xff với
sentinel ngoài environment, bỏ bootstrap saveenv thừa và raw CRC/counter readback.

[Technical](docs/development/ota-qemu-uboot.md)/[checkpoint](docs/development/ota-qemu-uboot-checkpoint.md)
ghi source596 SHA733ba18e961fdbee5ae11c37ceaccc6b89693935b47a0e92871fd1fc3272c3c4,
evidence build/evidence/ota-u3d1-uboot/r5/verification.json.7 Python tests/shell syntax
đạt; firmware49 distro+1 LAB patch SHA2225b16da3423464ee0a504614ddf8f1f70e35074aa0b315fe1bfa9b24fe4c29
build43,458s; public recipe68,649s. QEMU28,495s đạt actual Linux B→A→A, ba BootID,
exact root/serial/counters, raw CRC A_LEFT2→1/B_LEFT0, tail và readonly image hashes.
RAM256MiB/MemTotal209348KiB/hai MAC WAN-LAN; chỉ bare guest, không RAM reservation
full apps hoặc routing/firewall evidence. Job29526 terminal0/reaped, source unchanged.

Target/install unknown-false giữ nguyên; signed RAUC install/health grant/Mark,
protected Linux boot source, redundancy/power-cut/secure counter/dm-verity/full apps
chưa kiểm. Goal tiếp tục Linux actual boot/layout source và one-owner effect gate,
rồi signed install/trial/confirm/fallback với config/data pairing. C4C2 reliability
vẫn mở. Không C++ full Debug/Release/ASan/TSan/ARM-app/CI/commit/push mới hoặc board/
tunnel/host block writes. Docs cuối chỉ link/diff, không rerun tests đã đạt.

## U3D2A kernel MTD availability đã đạt (02/12/2026)

Tự duyệt [plan](docs/development/ota-linux-boot-source-plan.md) và triển khai pin
gói extra đúng kernel6.8.0-151.151/ARM64 từ Ubuntu signed metadata; package123054272
bytes/SHA4abe76cb05a8c2ce72bb732bc4368c8fb0b9c734003072d14e470c6ecc2638ba. Private
prep extract91 MTD modules, validate ABI/vermagic/readelf và copy closure9 theo
dependency order; không host module install. R1 dừng trước VM vì hyperbus-core
dependency có '-' hợp lệ; đã normalize sang '_' và chặn trùng sau normalize.

[Technical](docs/development/ota-linux-boot-source.md), evidence r2 tại
build/evidence/ota-u3d2-boot-source/r2/verification.json khóa598 source
SHA9a1723fb3e473a4ca80ac6902ae5e5df3916129fb33287d9dd20765ca04d6d1d.10 Python cases/
shell syntax và QEMU30,689s đạt B→A→A/counter/CRC/tail/readonly hashes. Linux thấy
mtd0/0.flash NOR128MiB, erase256KiB,90:0 cả ba boot. Env host64MiB là bank1, nên
native reader phải dùng MTD offset64MiB, không suy offset0 từ envstore image.
Firmware U3D1 giữ nguyên hash/config/patch, không rebuild; RAM256MiB/hai NIC.
Job2703 terminal0/reaped và source unchanged. Bare guest, chưa full app reservation.

Chưa native protected boot source hoặc real RAUC install/grant; target unknown/
install=false giữ nguyên. Tiếp tục native reader/profile/effect gate theo U3D2.
Không C++ app/full Debug/Release/sanitizer/CI/commit/push mới/board/tunnel; docs
cuối chỉ content/link/diff, giữ unrelated edits và C4C2 reliability vẫn mở.

## U3D2B native NOR boot-source checkpoint (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-linux-boot-source-plan.md), đã thêm
typed policy/parser/opaque read-only Linux boot source, native unit và ARM lab
probe/package. Đọc proc root/cmdline/sysfs serial, kernel MTD char/MEMGETINFO/exact
geometry và bounded NOR region; CRC/full order/hex tries/duplicate/limits được kiểm.
Giữ original boot/namespaces/clock/cancel,500ms lifetime và SHA nội bộ; check lại/
latch invalid, không export raw environment hoặc cấp install permission.

[Technical](docs/development/ota-linux-boot-source.md)/[checkpoint](docs/development/ota-linux-boot-source-checkpoint.md)
và evidence build/evidence/ota-u3d2-native/r1/verification.json khóa603 inputs
SHA82de9c011abb9f07ba7624c810a9948a96ce3b6b3b78bebbd5336268526e3a1a. Native Debug
group17,867s, ARM probe/component48,298s song song;9 units/10 Python cases trong
2 CTests đạt. Firmware không rebuild. QEMU32,890s ba boot B→A→A, native/kernel/
UART/raw host CRC/counters/root/boot cùng khớp; wrong geometry/root/cancel/expiry
guards đạt. Module closure9/ELF libs6 có hash, probe ARM330032 bytes; root images
64MiB, RAM256MiB/hai NIC. Bare MemTotal209344..209348KiB không full app reservation.

Job75505/two builds terminal0/reaped, source/artifacts unchanged. Profile là LAB
fixture, bootname A/B chưa là canonical installed-slot identity; main catalog vẫn
unknown/install=false. Bước tiếp theo protected slot mapping/publication và
one-owner privileged effect grant/readback, RAUC target/inactive install/trial/
health/fallback/data pairing. U3D chưa chốt; C4C2 reliability còn mở. Không full
Debug/Release/ASan/TSan/app matrix/hosted CI/commit/push/board/tunnel mới; chỉ docs
link/content/diff sau checkpoint, không chạy lại test đã đạt. Giữ unrelated edits.

## U3D2C Linux NOR marker write/readback đạt (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-uboot-env-tools-plan.md), build fw_env
ARM64 đúng source/config U-Boot đã pin4,376s; output68208 bytes SHAbe70e7dbd17fd07f793d953dc2fa07f0c2bc725343789e5d1100359a5b4ddaf9,
firmware/config không đổi. Shared ELF staging dùng cùng libs hash, fixed LAB profile
MTD0/offset64MiB/env16KiB/sector256KiB, /run tmpfs chứa lock/transaction. Chỉ B ghi
SBK_LAB_MARKER một lần, không writer boot counters hoặc host MTD/block IO.

R1 packaging collision dừng trước VM vì loop variable che executable name;
regression red đã tái hiện, sửa và thêm shared-library conflict-preserve test.
[Technical](docs/development/ota-uboot-env-tools.md)/[checkpoint](docs/development/ota-uboot-env-tools-checkpoint.md)
và build/evidence/ota-u3d2-env-tools/r2/verification.json khóa604 inputs
SHA1a914df4077aa4eb0cec8127ea97e8e13e0f91d8d01b09ca05682de1c2275311.2 Python CTests/
12 cases đạt;9 native units/ARM probe đúng source+hash reuse, không C++/firmware
rebuild. QEMU35,006s B→A→A/RAM256MiB/hai NIC: marker giữ qua hai process exits,
fw_printenv/native reader sau write/raw host CRC/marker/counters/tail và readonly
disk hashes khớp. Job32896 terminal0/reaped, sources/artifacts unchanged.

Chưa signed install/Mark/health/effect grant. Source RAUC default ghi nhiều key
riêng và mark-bad bỏ bootname khỏi order; B parser full-order chưa hỗ trợ transition
này. Trước integration phải chốt subset/disabled counters/map canonical slot,
guarded batch/lease sát effect/receipt/quiescence/redundant power-cut. Catalog
install=false, C4C2 reliability vẫn mở. Không full matrix/hosted CI/commit/push/
board/tunnel mới; docs cuối content/link/diff, giữ file riêng người dùng.

## U3D3 RAUC target/private D-Bus checkpoint đạt (02/12/2026)

Tự duyệt [plan](docs/development/ota-rauc-target-plan.md), hoàn thiện mapping canonical
slot/bootname/serial và subset/empty order giữ đủ counters. Target RAUC1.15.2 build
service/JSON từ source pin với27 packages hash vào sysroot mới; giữ SDK/firmware cũ.
Native/ARM group18,032s/27,107s song song,11 units và3 Python CTests/15 cases đạt.
Guest r1 mất diagnostic vì controller dừng sớm, r2 assertion sai câu lỗi set/get;
đã sửa harness, reuse C++/tests không đổi, không chạy full matrix mỗi lần sửa.

[Technical](docs/development/ota-rauc-target.md)/[checkpoint](docs/development/ota-rauc-target-checkpoint.md)
và build/evidence/ota-u3d3-rauc-target/r3/verification.json khóa616 inputs
SHA11cda744baf9db7cc985477fbf78265276ae2d160dbd777a40c3198ec487a650. QEMU56,555s
đạt actual B→A→A/RAM256MiB/hai NIC: RAUC RPC status khớp root/native/UART,
primary A khác booted B cuối thử; Mark-good bị handler deny exit3, environment
SHA trước/sau bằng nhau. Actual RAUC/D-Bus UID0/CapPrm0/CapEff0/NNP1 và nonroot
socket EACCES đạt. CRC/counters/tail/marker persistence/readonly images giữ đúng.
Max sampled RAUC PSS8230/D-Bus2686KiB, min MemAvailable172576KiB; bare service,
không full gateway/install peak hoặc reservation. Jobs terminal0/reaped, source
và artifact hashes không đổi. Firmware không rebuild, fw_env cùng runtime mới.

Tiếp tục Root per-operation effect grant/deadline/guarded writer/readback/quiescence,
signed inactive install/trial/health/fallback/data pairing; U3D/P0 chưa chốt và main
catalog install=false. Single env power-cut/redundancy, C4C2 reliability vẫn mở.
Không hosted CI/full matrix/commit/push/board/tunnel/host block writes mới. Docs
cuối chỉ content/link/diff, giữ unrelated user edits.

## U3D4A guarded NOR primitive đạt (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-boot-effect-gate-plan.md), thêm
guarded envtools clone với private C wire v2/hook sát MEMERASE, kiểm original
clock/boot/parent/lease và full preimage+candidate sector SHA. Parent LAB dùng
sealed script, exact proposal/key scope, một owner, intent fsync trước permit,
wait/reap/readback rồi receipt fsync. Sau permit không kill writer vì timeout;
giữ lease/chờ quiesce. Không Root production grant hoặc main install authority.

[Technical](docs/development/ota-boot-effect-gate.md)/[checkpoint](docs/development/ota-boot-effect-gate-checkpoint.md)
và build/evidence/ota-u3d4a-nor-guard/r5/verification.json khóa622 source inputs
SHA6d5ad351c6f46d2c3333addf01ea39926f28347d78ecfe607325ba80739700e9.
Native/ARM coordinator10,146s/13,305s song song, reuse hook v2 không đổi.6 guard+
11 boot-source units và15 Python cases đạt. QEMU66,070s/RAM256MiB/hai NIC đạt
sáu denial/full sector unchanged và một batch order change B A→A B, LAB receipt/
marker qua B→A→A/cold restart. Đây là controlled transition, exhaustion evidence
baseline giữ riêng. Readonly RAUC RPC/Mark-denied tiếp tục đạt, không mở quyền.

Independent debugfs read-only audit intent/receipt trong journal ext4 guest16MiB
khớp operation/boot/after, one dispatch, readback/quiesced/install=false. DiskSHA
6dc543dd2cb3bebd7548f2344a2ba46a110e7a1a2735c522098563baeda1fafd;
boot/root readonly, raw NOR CRC/counter/tail/marker giữ đúng, firmware/config gốc
không đổi. Job16861 terminal0/reaped, source/artifact hashes unchanged.

R1 sửa JSON type/private tools, R2 giữ compiler alias để .config byte-identical;
r3 pass sơ bộ, r4 thêm candidate tail binding/wire2/wrong-boot/outside-scope;
r5 sửa post-permit cleanup, reuse hook. Chưa owner crash/late handler/reconcile,
strict production journal corruption recovery, Root full admission/RAUC write
context/signed inactive install/full-app health/data pair/redundant power-cut.
C4C2 reliability còn mở. Tiếp tục mục tiêu đầy đủ U3D/P0, không thu nhỏ thành
primitive đã đạt. Không full matrix/CI/commit/push/board/tunnel/host block writes
mới; docs cuối chỉ content/link/diff, giữ unrelated user edits.

## U3D4B RAUC Mark và owner crash recovery đạt (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-rauc-effect-plan.md), refactor common
LAB writer, strict journal v2/wire v3 cancellation pidfd và actual Root broker
theo operation UID/SID/pidfd; RAUC custom client không nhận global grant/flock.
Expired original window và foreign SID bị chặn, duplicate không write lại. Hai
actual owner-crash cases giữ lease tới quiesce và reconcile postimage sau expiry
không dispatch lại. Main updater install=false, không thay production admission.

[Technical](docs/development/ota-rauc-effect.md)/[checkpoint](docs/development/ota-rauc-effect-checkpoint.md)
và build/evidence/ota-u3d4b-rauc-effect/r4/verification.json khóa632 inputs
SHA65e21d5ba724d4adbee5a0ebf9c62e23c1faf4fe152d3d89784d75717d1761b4.
Native incremental11,670s/ARM16,630s, 26 C++ và19 Python đạt. Reuse unchanged RAUC/
U-Boot/sysroot, hook v3 rebuild. QEMU73,541s/256MiB/hai NIC actual B→A→A đạt bảy
denial/hai crashcases/actual Mark/readback/receipt/cold-restart persistence. Đây
là controlled order transition, không trial-exhaustion evidence mới.

Independent read-only debugfs/raw NOR audit xác nhận ba protected record pairs,
one-effect/matching markers/CRC/tail và readonly disks; journal16MiB SHA
77ff841757f48965997fb3448984b4f725cae635662c6863ae46564a9c126a28. Source/eight
binaries unchanged, jobs terminal/reaped. R1 Werror parser, R2 umask dirs/NSS modes
có regression, R3 D-Bus connection policy riêng send/own, R4 actual pass. Upstream
global runtime warning giữ rõ, không mở quyền để chữa; production isolation còn mở.

Tiếp theo signed inactive image install/trial/full-app health/fallback/config-data
pair. Chưa mid-erase powercut/redundant env, actual reply-loss fault/full corruption
matrix/production grants/peak RAM; C4C2 reliability còn mở. Không full matrix/CI/
commit/push/board/tunnel/host block writes mới; docs cuối chỉ content/link/diff.
Giữ unrelated user edits và mục tiêu đầy đủ U3D/P0 active.

## U3D5A signed inactive install đạt test, audit pending môi trường (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-signed-install-plan.md), thêm pinned
verity/RTC module closure, native trusted Root installer/coordinator/fixed roles,
strict LAB policy và isolated signed-install runner. Actual RAUC ghi B disabled;
A/boot/payload readonly. Không main install authority/activation hoặc giả signed
product admission từ LAB policy. Private signer ngoài source/guest/evidence.

[Technical](docs/development/ota-signed-install.md)/[checkpoint](docs/development/ota-signed-install-checkpoint.md)
và build/evidence/ota-u3d5a-signed-install/r3/verification.json khóa639 inputs
SHAf72bc3c3793b5ec86e62f435d006dd8d07c7a43285221f00bb4817a6a3412cce.
Native10,597s/ARM14,656s,18 C++ và20 Python đạt, QEMU41,514s/256MiB/twoNIC đạt
wrong-CA/payload-tamper denials/valid signed install/full B readback/readonly A và
NOR unchanged. O_DIRECT sửa R2 buffered active-slot hash mismatch và giảm pagecache
scan. Bare installer max sampled PSS7908/min MemAvailable159156KiB không peak/RAM
reservation. Firmware/RAUC/sysroot reuse; không full matrix mỗi sửa.

Driver sau source check/report export bị EIO khi chạy git; ổ C chỉ14MB, WSL sau đó
không start/E_FAIL. Windows kiểm639 source changed0/HEAD7be9156, logs/reports đã
xuất D. Verification_complete=false: independent debugfs receipt/postrun native
artifact hash sau lỗi VHD chưa chạy. Đã đề nghị giải phóng5–10GB C hoặc cho vùng
tạm được phép dọn, không tự xóa distro/file cá nhân/host block writes. Toàn bộ
build/QEMU đã terminal; driver terminal1 là finalization failure, không test failure.

Sau phục hồi WSL chạy read-only resume_audit.py r3, reuse tests nếu hash/integrity
đúng; chưa rebuild/test thêm. [Plan B/C](docs/development/ota-installed-boot-trial-plan.md)
đã chuẩn bị activation/actual trial/full-app health/fallback/config-data pair,
chưa sửa source nhóm đó; U3D/P0 active. Chưa CI/commit/push/board/tunnel hoặc
powercut-safe NOR, C4C2 reliability còn mở. Docs cuối kiểm content/link/diff.

### Blocked audit sau ba lượt liên tiếp

Ổ C vẫn chỉ10,5MiB trống ở lần kiểm thứ ba; lần thử WSL trước đã terminal1 với
`Wsl/Service/E_UNEXPECTED`, không có build/QEMU cần poll lại. VmmemWSL còn là VM
process không chứng minh distro Ubuntu hoặc job audit đã chạy. Không tiếp tục
restart khi dung lượng chưa phục hồi, không shutdown VM/dọn file cá nhân/distro
hoặc sửa source chưa thể kiểm thử. Goal chuyển blocked vì cần người dùng giải
phóng ít nhất5–10GB C hoặc cung cấp vùng file tạm được phép dọn. Khôi phục môi
trường rồi resume goal, chạy read-only audit r3 trước source/build mới. Source
và test results không thay đổi trong hai lượt tái kiểm; toàn P0 vẫn chưa hoàn tất.

## Maintenance: dọn build cũ và chốt audit U3D5A (02/12/2026)

Người dùng yêu cầu dọn artifact không cần thiết. WSL đã mở được sau khi C có lại
khoảng8GiB trống. Resume audit U3D5A r3 trước/sau dọn đạt source639/ELF closure/
modules/readonly disks/B image và protected receipt, journal SHA
c72e3598f939dce32c4323559dc6a41b495dd7737a3f9c143411b8e17f4ff11c.
Verification_complete=true;18 C++/20 Python/QEMU trước giữ nguyên, driver EIO cũ
vẫn lưu. [Technical/checkpoint](docs/development/ota-signed-install.md) đã cập nhật,
không rebuild/CTest/QEMU lại chỉ để chốt metadata. Full OTA/P0 chưa hoàn tất.

Theo [maintenance plan/report](docs/operations/build-artifact-cleanup-2026-12-02.md),
xóa30 obsolete WSL roots, giải phóng12,788GiB; xóa6 standalone build trees và76
entries linux-debug cũ trên D, tăng ròng11,385GiB. Archive metadata/logs/public
binaries/env sector, không private key. Giữ native Debug/ASan/Clang19 TSan/ARM64,
SDK/RAUC/U-Boot/guard v3/current QEMU r3 và evidence/Git worktrees/user files.
ARM vẫn tham chiếu host protoc trên D: giữ exact ELF/hash, `libprotoc36.2` chạy;
native/ARM ninja dry-run đều no work. Source639 và staged hashes sau dọn không đổi.

Fstrim WSL đạt, C cuối khoảng8,2GiB/D67,1GiB trống. Logical free bên trong VHD
không đồng nghĩa physical C tăng tương ứng; chưa shutdown/compact/move distro.
Cleanup ledger/evidence tại build/evidence/build-cleanup-2026-12-02. PowerShell
file-enumeration guard đã chặn/resume an toàn; tất cả jobs cuối terminal0.
Không sửa application source/AGENTS/user UI, không commit/push/CI/board/tunnel mới.
Điểm tắc dung lượng/WSL đã gỡ; bước phát triển kế tiếp vẫn theo plan U3D5B/C.

## U3D5B installed-image boot/LAB confirm/natural fallback đạt (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-installed-boot-trial-plan.md), dùng
chung private RAUC Instance/install support, strict install-receipt reader và
journal v3 dành B actions; v2/default A giữ nguyên. Trusted installer actual FD8
lease kiểm sau exec, Mark-only UID/SID/cap0/NNP và fresh original window. Không
main production admission hoặc giả full-app health từ LAB probation.

[Technical](docs/development/ota-installed-boot-trial.md)/[checkpoint](docs/development/ota-installed-boot-trial-checkpoint.md)
và build/evidence/ota-u3d5b-installed-trial/r1/verification.json khóa643 inputs
SHAe9e1a0147391d9a9da3aef3288981588f2af6c0fa3952c409a858882440bf7d1.
Một nhóm native43,776s/ARM51,692s đạt,21 C++/20 Python cases/5 CTest và syntax đạt.
QEMU256MiB/hai NIC: confirm109,072s actual A→installed B→cold B, fallback106,814s
actual A→installed B không confirm→natural A→cold A. Image B full hash bằng signed
candidate, A/boot/payload readonly hashes không đổi, mọi boot UUID mới/counters
khớp UART/native/NOR. Source/ELF/module/three v3 pairs và install receipt được
debugfs độc lập kiểm, journal hashes giữ nguyên.

Legacy75,586s dùng source mới đạt default Mark-A/journal v2,7 denial/2 owner crashes
và B→A→A. Chưa actual v3 crash/reply-loss mới; codec giữ version intent không thay
fault injection đó. Tất cả jobs terminal0/reaped, không full matrix mỗi file.

Nhóm C tiếp theo: full four-service package/actual protected catalog+admission,
per-slot kernel/rootfs pairing/layout, fresh healthy confirmation mỗi boot cả
fallback A và config-data pair. Cold no-write chỉ historical gate; LAB fallback
kết thúc A0, không chứng minh nhiều reboot ổn định. C4C2 SIGCONT/powercut/production
isolation/full-gateway peak RAM vẫn mở. Chưa full matrix/CI/commit/push/board/tunnel
hoặc host block writes mới. Không user UI/AGENTS edits, U3D/P0 active.

## U3D5C1 paired kernel và actual service files đạt (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-kernel-gateway-image-plan.md),
paired gateway mode chuyển kernel vào đúng slot256MiB, protected LAB policy/
receipt v2 và closed image manifest. Build/install/strip bốn actual ARM ELFs cùng
pinned runtime closure, không chép source/SDK/private key hoặc clone sysroot.
File proof vẫn running_services=false/production_admission=false.

[Technical/checkpoint](docs/development/ota-kernel-gateway-image.md) và
build/evidence/ota-u3d5c1-kernel-gateway/r2/verification.json khóa647 inputs SHA
29b11ce5269b23386ace4fec65e6c3f3e4aff99b62514b06d42a7edaf97d772a.
25 C++/22 Python cases đạt; native11,699s/ARM18,021s incremental. Actual four apps
đã build một nhóm ở R1 ARM200,269s; R2 chỉ rebuild helper đổi. Original83.526.040B
→installed24.532.912B là giảm storage/hash I/O, chưa chứng minh RAM của app giảm.

QEMU256MiB/hai NIC confirm181,819s actual A→installed B→cold B và fallback198,315s
A→installed B không confirm→natural A→cold A đều đạt. Independent read-only
debugfs audit kernel/bốn ELF trong A/B, boot disk không shared Image, receiptv2/
three journalv3 pairs, artifact/source/readonly hashes đạt. Cả hai kernel cùng
6.8.0-151, chưa khác-version upgrade/secure measured boot. R1 hết block payload
trước VM, R2 tính fixture size148MiB theo actual bundles; không đổi RAM/deadline.

Full service startup/IPC/health/main target/admission/config-data pair/fresh health
mỗi boot cả fallback A/RAUC first-write gate/v3 crash-reply-loss/C4C2 SIGCONT còn
mở. Không đóng toàn C/P0 hoặc suy file pass thành full-gateway RAM reservation.
Jobs terminal/reaped, không full matrix/CI/commit/push/board/tunnel mới.

## Maintenance bổ sung: dọn artifact build cũ (02/12/2026)

Theo yêu cầu dọn build, giữ active native Debug/ASan/Clang19 TSan/ARM64 cùng SDK,
RAUC/U-Boot/sysroot/latest QEMU/package R2 và toàn bộ evidence/user worktree.
Dọn C1 R1 resolved outputs thu hồi2.024.599.552B; dọn ba C4D5 preflight fixture
copies r3/r3a/r3b thêm1.528.143.872B sau archive public metadata, không private key.
647 inputs và21 active artifact/graph pins trước/sau không đổi; protoc36.2 chạy.

[Maintenance report](docs/operations/build-artifact-cleanup-2026-12-02.md) và
build/evidence/build-cleanup-2026-12-02/supplement/ ghi manifest/ledger/result.
Tổng các đợt dọn khoảng27,48GiB trong D/WSL filesystems; VHD chưa offline compact,
không coi WSL free blocks là physical C reclaim. Không application source changes
trong phần maintenance, không rebuild/CTest/QEMU để kiểm Markdown/output cleanup.
Bước phát triển tiếp theo giữ C2/C3 theo plan, không tự commit/push hoặc đụng board.

## U3D5C2A gateway startup đạt instruction-clock checkpoint (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-gateway-startup-plan.md), tách shared
launch/cleanup, thêm opt-in package v2 Python ARM64/runtime/installed Supervisor và
declared LAB simulators/fixtures. Full images chạy actual Manager/Runtime/Connector/
updater với UID riêng, data/journal64MiB giữ config-store floor16MiB; rootfs mỗi
slot256MiB, RAM256MiB/hai NIC. Không main install authority hay production grant.

[Technical/checkpoint](docs/development/ota-gateway-startup-checkpoint.md)
và build/evidence/ota-u3d5c2a-gateway-startup/r8 khóa650 inputs SHA
f757041b4ce53a4d403eb2fb4f34a89690e332e85b080e33f310887aac0ff4e5.
Grouped native8,687s/ARM11,395s R1 đạt, reuse builds không đổi. R8 direct20 Python
cases/3 CTest, shell/package đạt; actual four-service native mới10,343s đạt,
baseline shared-launch từ R6 được reuse theo source. Chưa full matrix/CI/push.

QEMU r8 confirm426,171s A→B→cold B và no-confirm/fallback479,862s A→B→A→cold A
đạt actual four-service/UID/cap0/NNP/telemetry/live catalog/persistent owner pair.
Independent read-only kernel/ELF/receipt/three journalv3 pairs/store UID+IDs/identity/
SQLite user_version1/quick_check/branch và259/274 records đạt. Source/runtime/
module/original simulators unchanged; checkpoint-complete.json khóa evidence.
185 RAM samples min MemAvailable126808KiB/max all-process PSS78999KiB, không peak
hoặc riêng swap/OOM gate. Mọi jobs đã terminal/reaped, session63830 đóng.

Wall r5/r6 vẫn chưa Runtime IPC ready; r7 source single capture unavailable được
R8 xử lý bounded fresh retry3s, giữ RPC/TTL500ms. Instruction pass không chứng minh
wall-clock root cause/timing đã sửa. Full-app RAUC grant/main authority vẫn false,
negative B là chủ động no-confirm dù services khỏe. Fallback A kết thúc counter0,
chưa healthy repeated boots. C2B/C3 còn protected boot/layout/ISA/rootfs→main target/
admission, fresh actual health grant cả A/B, reciprocal updates/data rollback pair,
first-write cancel/lease/v3 crash/reply-loss/C4C2 SIGCONT và full CP2 matrix.

Dọn8 intermediate C2A roots rồi3 resolved r7 roots sau archive public evidence,
tổng7.544.127.488 allocated bytes;
giữ current/failing/latest pass/cache và650 source inputs unchanged. Không private
key export/host block writes/board/tunnel/commit/push. Goal P0 tiếp tục active.

## Maintenance: dọn output lịch sử, giữ checkpoint C2A hiện hành (02/12/2026)

Theo yêu cầu dọn build của người dùng, archive public metadata/logs/hash/NOR
sector rồi xóa14 WSL roots C1/B/A/U3D4 đã được thay thế, thu hồi9.427.705.856B
(8,780GiB). Giữ latest C2A r8 confirm/fallback/package và r6 đang điều tra, bốn
active build caches, SDK/sysroot/RAUC/U-Boot/guard/dependency/protoc/evidence.
650 source inputs và31 graph/artifact pins không đổi; protoc36.2 vẫn chạy.

Trên D dọn11 output spike/header/native staging cũ và riêng cloud image VP01 x86;
D_free tăng821.190.656B. Giữ host debs của launcher ARM/OTA và worktrees.
Tổng khoảng9,545GiB trong D/WSL filesystems, không là physical C reclaim do chưa
compact VHD. [Report](docs/operations/build-artifact-cleanup-2026-12-02.md) và
build/evidence/build-cleanup-2026-12-02/current-checkpoint/ lưu manifest/ledger.
Không sửa application source, không build/test/CI/commit/push/board/tunnel.
Bước phát triển kế tiếp vẫn C2B fresh health→actual boot confirmation theo roadmap.

## U3D5C2B1 main updater qua Root confirmation channel (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-boot-confirmation-channel-plan.md),
thêm closed wire1/4KiB và Linux UpdateBackend trên inherited seqpacket, pin Root
creator/kernel credentials/pidfd, client boot/namespaces/window, fence lỗi/FD/
timeout/cancel. Actual updater mode mới dùng Core ConfirmationOwner/TrialJournal/
ServiceHealthAdapter; không file effect hoặc install/catalog authority.

[Technical/checkpoint](docs/development/ota-boot-confirmation-channel-checkpoint.md)
và build/evidence/ota-u3d5c2b1-confirmation-channel/r2/ khóa656 inputs SHA
7dd48005f67392f385f25a55d5aab39375888de1cf2632d2d6edc52230c629c7.
Native incremental18,065s,68 unit +14 process cases đạt. ASan/UBSan affected
targets140,228s,10 unit +5 process đạt; ARM main compile33,894s đạt. Source trước/
sau không đổi, jobs terminal/reaped; không full matrix/TSan/QEMU/CI/push mới.

Synthetic Root source kiểm gate/journal/ACK-lost-reply boundary, chưa actual RAUC/
NOR admission/readback hoặc boot A/B. C2A r8 giữ nguyên; healthy confirmation
mỗi A/B boot, native Root admission/full binding/versioned receipt, một effect
owner/lease, original-window first-write checks và repeated QEMU vẫn C2B2/3.
Main InstalledCatalog/reciprocal update/data rollback/C3/board/tunnel vẫn mở;
không biến channel native pass thành production proof. Goal P0 active.

## U3D5C2B2A scoped RAUC writer và record v4 (02/12/2026)

Theo quyền tự động/[plan](docs/development/ota-scoped-rauc-confirmation-plan.md),
thêm private mark_scoped healthy A/B giữ original main issued/deadline, clamp
health và giữ counter slot kia/BOOT_ORDER. Original updater pidfd/birth/UID/GID/
cap0/NNP1/namespaces được kiểm; callback native bắt buộc và kiểm lại sau journal
I/O trước grant. Cấm đường begin/mark legacy cho scoped effect, guard wire3 giữ.
Record4 chứa full canonical request/admission/native digest/requester/health;
readback receipt/reconcile giữ exact context, version2/3 không đổi.

[Technical/checkpoint](docs/development/ota-scoped-rauc-confirmation-checkpoint.md)
và build/evidence/ota-u3d5c2b2a-scoped-rauc/r5/ khóa658 inputs SHA
c271300a565465b79f7691cab923ae21fe1a544acbc83551350c7849a9684855.
Native33 unit +4 process cases/2 CTest groups, ASan/UBSan8 scope và ARM helpers
đạt. R5 writer-only guard edit build native13,304s/ARM20,170s, contract0,521s;
reuse33/8 theo actual object dependency lists + unchanged tested binaries R4.
Không full matrix hoặc lặp sanitizer không liên quan; jobs terminal/reaped.

actual scoped dispatch/main RAUC health grant vẫn false: chưa Root native engine,
relay/handoff trong composition hoặc new QEMU/repeated boots/v4 crash proof.
Không nhận unit counter model là boot pass, chưa persistent format migration;
reader4/current-fallback compatibility và pending/retention còn phải nối.
Next Root engine/relay kiểm actual source/executable/protected health, giữ một
owner lease, rồi QEMU256MiB/hai NIC. Cancel sau grant/first image write/reciprocal
data rollback/C3 vẫn mở; không CI/commit/push/board/tunnel. Goal P0 active.

## Dọn bổ sung artifact build theo yêu cầu (02/12/2026)

Theo yêu cầu dọn build, thực hiện [kế hoạch và báo cáo](docs/operations/build-artifact-cleanup-2026-12-02.md)
chỉ với output đã hết dùng: cache G0.3.4, ram256-release-deps, hai scratch
libsodium CP0 và staging của ba output QEMU C2A đã kết thúc. Tổng 19 thư mục,
thu hồi 4.809.949.184 bytes (4,480 GiB) bên trong WSL; không compact VHD.

Evidence `build/evidence/build-cleanup-2026-12-02/staging-cache/` lưu allowlist,
manifest/checksum và ledger. Trước/sau giữ nguyên 978 workspace inputs và 6.563
entry được bảo vệ; graph/dependency của bốn build không tham chiếu target đã xóa.
Giữ incremental Debug/ASan/TSan/ARM64, SDK/deb cache/protoc, disk/log QEMU, keys
và toàn bộ output native-health-confirm-r1 đang điều tra lỗi. Không sửa mã nguồn,
không build/test lại, không CI/commit/push. Bước tiếp theo vẫn là điều tra và hoàn
thiện native health owner/RAUC theo kế hoạch OTA; chưa có QEMU pass mới cho nó.

## C2B2B điều tra bootstrap native health owner (02/12/2026)

Tiếp tục tự động theo [plan](docs/development/ota-native-health-owner-plan.md).
QEMU r2/r3 signed install + activation đã chạy nhưng main chưa ready. R3 chứng
minh first inspect được xác thực và trả lời; main thoát 2 với update_lab_root.
Nguyên nhân là ancestor Root 0711, trong khi DurableFiles cần mở O_RDONLY từng
ancestor. Sửa đúng hai parent runtime thành 0755; journal 0700/file 0600 và auth,
wire, original deadline giữ nguyên. Thêm diagnostic bootstrap và regression UID
không đặc quyền tái hiện lỗi rồi kiểm layout sửa; direct test 1/1 đạt 0,202s.

[Technical](docs/development/ota-native-health-owner.md) cập nhật cùng source.
Evidence `build/evidence/ota-u3d5c2b2b-native-owner/r4/`: source663 SHA
bf843b81f07a08d91a9300e8bacded86bd9713c3b010213325cab201a89fd9ad.
Native incremental 21,516s/ARM 28,081s; 22 source/storage cases và 5 CTest groups
đạt (gồm confirmation channel với regression mới). Package/strip đạt. QEMU r4
confirm A→B→cold B đạt 558,451s, mỗi boot fresh job/op và actual main→Root→RAUC
v4 receipt trong original500ms. Independent read-only raw audit confirm đạt;
kernel/4ELF/Root helper trong A/B, NOR/records/config/identity/SQLite khớp. 121 RAM
samples: min MemAvailable127896KiB/max all PSS79132KiB, không peak/reservation.
Fallback A→B lỗi→A→cold A đạt 699,415s; SIGSTOP Runtime trên B không có physical
confirmation/intent. Raw audit fallback đạt: v4/NOR/kernel/4ELF/Root helper và
config/identity/archive khớp; SQLite quick_check đạt. Tổng276 RAM samples/7 boot,
min MemAvailable127668KiB/max all PSS81001KiB; sáu physical healthy confirmations.
`r4/checkpoint.json` khóa hashes và all jobs terminal/reaped; không còn QEMU/build
chạy ngầm. Đây là checkpoint actual health grant, chưa production admission.
R2 đã reuse các test unaffected qua manifest/binary hash; không full matrix,
sanitizer/CI/commit/push/board/tunnel. Tiếp tục QEMU confirm/fallback/cold và raw
audit; retention/v4 crash/cancel-after-grant vẫn mở, goal P0 active. Xem
[checkpoint](docs/development/ota-native-health-owner-checkpoint.md) và kế hoạch
[C2B3 recovery/retention](docs/development/ota-native-health-recovery-plan.md).

## C2B3 retention và actual owner recovery đạt QEMU checkpoint (02/12/2026)

Theo quyền tự triển khai và [plan](docs/development/ota-native-health-recovery-plan.md),
thêm Root journal GC có manifest durable/quota/pins, cut points unit; fault opt-in
sau readback/mất reply và same-boot Core resume. Default version1 giữ nguyên;
fault settings2 chỉ có marker LAB. Wire1/guard3/v4 records không đổi. Đồng bộ
[technical](docs/development/ota-native-health-recovery.md) và
[checkpoint](docs/development/ota-native-health-recovery-checkpoint.md).

Evidence build/evidence/ota-u3d5c2b3-native-recovery/r1/, source667 SHA
254033eeefc12d060573230f653810248d3e076d13466c5cf9e7f4d02ba9013b.
Native44,660s/ARM65,899s, 9 retention cases +5 CTest groups đạt. ASan/UBSan riêng
retention build24,946s/test38,848s, 9/9 đạt. Actual QEMU đã qua A owner crash/B lost
reply: fresh main cùng boot confirmed từ readback/receipt, confirm_calls0, job/op
giữ nguyên và NOR SHA không đổi; không regrant. Hai cold B boots đầu đạt; còn hai
cold boots và final raw audit chưa hoàn tất. R1 terminal1 ở cold3 trước Root owner:
history đầy quota512, connector.archive_ready=false. Replay journal trên private
copy xác nhận DB512/quick_check ok/đúng boot, original image SHA không đổi. Sửa
budget riêng recovery fixture1024, default512/page/cache/health gate giữ nguyên;
thêm bounded timeout diagnostic. R2 reuse9+9 qua source/binary pins và chạy lại
packaging/composition/QEMU. R2 source667 SHA
6696fa3f31994412b86c09c625e6aed96f49e0f05bdbd4e98d0a7d7b0bf066cb:
native/ARM no-work0,871/0,820s, runtime/composition2 groups10,246s đạt, reuse9+9
qua delta/binary pins. QEMU995,015s đạt6 boot/8 owner instances/4 cold boots;
hai same-boot resume không regrant, six physical health operations. GC retire12
files, sau GC tối đa7 entries; final giữ2 v4 pairs. Independent raw audit đạt:
NOR/records/kernel/4apps/Root helper/config/identity/SQLite/671 samples khớp.
222 RAM samples: min MemAvailable127932KiB/max all PSS79209KiB, không peak/gate.
`r2/checkpoint.json` chốt source/binary/audit, all jobs terminal/reaped. C2B3 đạt
đúng actual QEMU scope; production install/boot policy khi archive pressure,
cross-version GC/data readers, unresolved sector qua reboot, cancel-after-grant/
first erase và C3 còn mở. Giữ goal P0 active,
không full matrix/TSan/board/tunnel/CI/commit/push; no powercut/production claim.

Trước QEMU checkpoint tiếp theo, retire các image/package/key fixture thử lỗi đã
bị thay thế (native-health r1–r3 và recovery r1/private replay copy) sau archive
public evidence/hash; giữ native-health r4, recovery r2, baseline C2A/đang điều tra,
bốn incremental builds và SDK/cache. C free đo cuối checkpoint khoảng4GB; không
tự shutdown/compact WSL hoặc suy free trong WSL là physical C đã co VHD.

## Retire artifact OTA đã được thay thế (02/12/2026)

Theo yêu cầu dọn build và scope đã ghi checkpoint trước, retire13 exact roots:
native-health r1–r3 image/keys/package, recovery r1 image/keys/package/private
replay copy. Thu hồi10.307.371.008 allocated bytes (9,599GiB) trong WSL. Lưu22
public JSON/log và hash/NOR selected markers; không export keys hoặc raw disk.
986 workspace inputs,547 artifact pins và4 active build graphs không đổi.

[Báo cáo](docs/operations/build-artifact-cleanup-2026-12-02.md), evidence
build/evidence/build-cleanup-2026-12-02/verified-ota-retire/. Giữ actual-health r4,
recovery r2, baseline C2A r8/r6, SDK/protoc/RAUC/U-Boot/guard và4 incremental
builds. Trim free WSL ext4 return0, không tính972,2GiB virtual discard là C free;
physical C đo khoảng3,91GB, không shutdown/compact distro. Source không đổi nên
không build/test/CI/commit/push. Tiếp tục gate commit/cancel trước erase và OTA/P0;
goal active, board/tunnel để sau.

## C3A writer commit — native/QEMU primitive checkpoint đạt (02/12/2026)

Tiếp tục scope tự triển khai theo [plan](docs/development/ota-writer-commit-plan.md):
thêm private FD7 barrier trước/sau logical commit trong QEMU LAB, sáu primitive
ca deadline/requester/owner death, exact credentials/op/request hash, tool metadata2.
Grant3/confirmation1/records4 giữ nguyên; đường thường không truyền FD7. Đồng bộ
[technical](docs/development/ota-writer-commit.md) và
[checkpoint](docs/development/ota-writer-commit-checkpoint.md).

Evidence build/evidence/ota-c3a-writer-commit/r3/, source666 SHA
ae0be146de3e326c11ec7ef05125f6b0a2f46f7b494486d0f2e2e9d894a6245e.
Native2,718s/ARM2,781s/guard clone21,143s đạt;27 native và27 ASan/UBSan cases,
4 CTest groups đạt. ASan build22,455s/test0,120s, không full matrix/TSan. QEMU
256MiB/two NIC đạt54,362s: B→A→cold A; ba precommit giữ sector nguyên, ba postcommit
hoàn tất đúng candidate, owner death vẫn giữ lease tới writer quiesce/reap. Có
clock/fault/op proof cho original5s; đây là dummy requester primitive, không mới
Main500ms admission. Bảy denial và hai owner/recovery primitive cũ vẫn đạt.
Audit read-only độc lập8,734s đạt: NOR CRC/marker/tail/counter, A/B guard/coordinator/
profile/init/shared kernel và recovery records khớp, disk/journal/NOR không bị
audit thay đổi. Historical case hashes/lease là observation Root guest, không
host snapshot từng barrier. checkpoint.json khóa source/binary/status/audit và
all jobs terminal/reaped. No-effect durable intent, cross-version/data rollback,
redundant NOR/powercut và production admission còn mở; không commit/push/CI/board/
tunnel, goal P0 active. Kế tiếp thiết kế terminal no-effect của durable intent.

## C3B1 — Core/outcome/retention native và sanitizer đạt (02/12/2026)

Theo quyền tự triển khai và [plan](docs/development/ota-no-effect-recovery-plan.md),
thêm Core not_applied terminal, response2 riêng phase6, request/admission/success1
và TrialJournal1 giữ nguyên. Protected outcome1 bind raw intent4/preimage/same boot,
publication staging/fsync/rename và recovery; retention hiểu cặp outcome, GC2,
vẫn đọcGC1, pending/pins giữ nguyên. Root physical assembler/QEMU C3B chưa nối.
Đồng bộ [technical](docs/development/ota-no-effect-recovery.md), Core/channel docs,
README và [checkpoint](docs/development/ota-no-effect-recovery-checkpoint.md).

Evidence build/evidence/ota-c3b-no-effect/r3/, source667 SHA
01d18f8823d34d3b64b88e2276d0eabbc4ca0fda8da44f5327ad61b911e400c9.
Native incremental9,376s,84 cases và2 CTest groups6,643s đạt; gồm actual nonroot
Main với synthetic authenticated Root, hai lần resume confirm_calls0 giữ intent.
Process regression phát hiện và đã sửa health input trong backoff làm terminal
lùi về waiting_health; latch exact context/op chặn cả backend regression/regrant.
Outcome/GC cut cases là native process/IO model, không actual NOR/powercut. ASan/
UBSan84 cases đạt với leak/halt-on-error, build53,550s; test Core1,279s/channel0,335s/
retention40,925s/records0,119s. checkpoint.json khóa source/binaries/status/contracts,
all jobs terminal/reaped; không build/test lại sau Markdown. Không ARM/QEMU C3B/full matrix/TSan/CI/commit/
push/board/tunnel; tiếp tục nhóm3–4 Root actual/no-effect recovery và QEMU, goal
P0 active.

## C3B2 — actual Root/Main no-effect, fallback/cold audit đạt (02/12/2026)

Theo quyền tự triển khai và [plan](docs/development/ota-no-effect-recovery-plan.md),
nối fresh lease/native/admission recovery, partial staging trước GC, Root no-effect
inspect/response2/confirm rejection, attempted confirm_pending. Thêm fault marker/
config3 trước commit chỉ LAB B, coordinator hai resumes/bad SHA/conflicting receipt,
strict host verifier và measured runtime closure. Đồng bộ
[technical](docs/development/ota-no-effect-recovery.md) và
[checkpoint](docs/development/ota-no-effect-native-checkpoint.md).

Evidence build/evidence/ota-c3b-native-no-effect/r1/, source671 SHA
3aaf698d8236588b6109efc0c2bc01723c591787c5d1cc2abc2eabe85ab85192. Native58,383s/
ARM141,895s/35 direct cases/5 CTest groups6,749s đạt; reuse57 native+57 ASan của
component không đổi qua binary pins (không ASan Root branch). Package2,946s/
strip0,626s đạt. QEMU actual signed gateway256MiB/two NIC đạt696,254s, A→B không
confirm→fallbackA→coldA. Sáu owner launches/tám preflights; B original≤500ms grant
expiry trước commit, writer deny/quiesce, Root exit87 trước outcome. Partial staging
recovery và hai actual Main resumes calls0/intent2/op/NOR giữ nguyên; bad SHA và
conflicting receipt bị chặn trước main launch, không regrant/counter reset. GC2
retire đúng old B pair. Offline replay từ chối5 corruption sets; không chạy VM lại.
Independent raw audit đạt: NOR/2 retained v4 pairs/kernel+4apps+Root helper A/B,
config/identity/archive branch và SQLite516 samples khớp, audit không đổi images.
177 RAM samples min MemAvailable127360KiB/max all PSS81065KiB, không peak/reserve.
Historical no-effect/GC2 snapshots là Root guest observations, không host snapshot
mỗi barrier. Extended fixture1024 rows, page/cache/default policy không đổi.
checkpoint.json khóa source/binary/status/audit/replay, all jobs terminal/reaped.
Tiếp theo cross-version reader admission và cross-boot unresolved sector/recovery;
production pending recovery/storage-pressure policy và redundant NOR/powercut còn
mở. Không full matrix/TSan/CI/commit/push/board/tunnel, goal P0 active.

## Dọn artifact sau C3B2 theo yêu cầu người dùng (02/12/2026)

Theo yêu cầu dọn build không cần thiết, retire18 root QEMU/package/signer/guard
cũ đã bị thay thế và7 staging folders; giữ bốn incremental builds, SDK/cache,
protoc, latest C3B2 images/package/keys, primitive C3A và legacy helper trong
evidence. [Kế hoạch và báo cáo](docs/operations/build-artifact-cleanup-2026-12-02.md),
evidence build/evidence/build-cleanup-2026-12-02/after-c3b2/.

Đã complete, thu hồi13.847.019.520 bytes =12,896GiB trong WSL. Kiểm trước/sau:
1.001 workspace inputs và143.868 protected entries giữ nguyên, bốn build graphs/
dependency records không tham chiếu thư mục đã xóa, protoc SHA giữ nguyên/chạy
libprotoc36.2. Archive361 public metadata/log/guard binaries, không export private
key. Không có build/QEMU còn chạy. Ổ C đo khoảng3,36GB trống; VHD chưa compact,
không suy block WSL đã free thành dung lượng physical C tăng tương ứng.

Chỉ dọn output và cập nhật hai tài liệu, không sửa source/config/dependency,
không build/CTest/QEMU/CI/commit/push hoặc shutdown/compact/trim WSL. Giữ nguyên
source C3C đang triển khai; bước tiếp theo tiếp tục reader compatibility gate
theo plan đã ghi. Goal P0 còn active, board/tunnel để sau.

## C3C1 — reader contract, native/ARM ELF measurement đạt (02/12/2026)

Theo quyền tự triển khai và [plan C3C](docs/development/ota-root-reader-gate-plan.md),
thêm closed declaration sáu formats, C++/Python ELF readers, three-side assessment
kiểm stored data và prospective writers dù inventory absent; Root exact query
không đặc quyền, streaming same-fd file measurement không execute candidate.
Đồng bộ [technical](docs/development/ota-root-reader-gate.md) và
[checkpoint](docs/development/ota-root-reader-gate-checkpoint.md).

Evidence build/evidence/ota-c3c-root-readers/r2/, source676 SHA
e1046f90600980c6039b99b1424664a11d255ec86e02d468ccd599685b814f73.
Native22,652s/24 cases/2 CTest groups1,897s đạt; CTest gồm10 Python file cases và
3 actual process cases, UID/GID65534 query/readelf/strip proof. ASan subset build
17,533s/24 cases0,266s đạt. ARM41,096s/strip Linux0,036s đạt, helper6.048.392 bytes,
native/ARM raw note SHA46237bbd4b8eac222be7cab5cee8ece15f313dbec092612f8310c6dee42b7e66.
R1 compile warning đã sửa; lần đo ARM trên DrvFS bị permission gate từ chối,
đổi runner đo trên Linux rồi pin exported bytes, không nới gate hoặc rebuild lại.
checkpoint.json khóa source/binary/status và all jobs terminal/reaped.

Không đổi wire/schema/persistent data; chưa nối actual Root/install compatibility
gate, chưa ARM execution/full-system QEMU hoặc mới full matrix/TSan/CI/commit/push/
board/tunnel. Tiếp tục C3C2 actual slot/candidate source binding, inventory dưới
lease, gate trước GC/admission/recovery/grant và inactive write; C3C3 actual legacy/
rollback/reciprocal update còn mở. Không nhận metadata-only pass là admission,
goal OTA/P0 tiếp tục active.

## C3C2A — actual readonly slot readers/health journal gate đạt (02/12/2026)

Theo scope tự triển khai và [plan](docs/development/ota-root-slot-reader-plan.md),
thêm streaming ELF frontend, protected file/metadata binding, detached readonly
ext4 A/B views, immutable fd snapshots, lease inventory và Root gates trước health
recovery/GC/admission/intent/grant. Packaging đo actual helper trước tạo image/ký;
không đổi wire/record schema. Đồng bộ [technical](docs/development/ota-root-slot-readers.md),
[checkpoint](docs/development/ota-root-slot-readers-checkpoint.md), README và C3C docs.

Evidence build/evidence/ota-c3c-slot-readers/r3/, source681 SHA
71ec42ce1db1a41b66a646b2fcf878b5c5979292f543c4b3f5ca04c5237f4cac.
Native16,910s/39 cases/4 CTest groups2,724s đạt; CTest gồm21 Python/process cases.
ASan subset51,245s/39 cases đạt; ARM49,233s/strip0,625s đạt. R1 strict JSON/string
comparison và R2 duplicate GTest labels đã sửa; không giảm compiler/check policy.
Reuse unchanged four-app C3B2 package; Root helper/full images mới được tạo lại.

Actual QEMU256MiB/hai Ethernet WAN/LAN743,287s đạt A→B(no-effect)→fallbackA→coldA,
8 reader gates/6 Main launches,2 no-regrant resumes,2 negative outcome metadata
probes. Raw audit đạt NOR/2 retained v4 pairs/kernel+4apps/actual helper+metadata/
ELF note cả hai slots/config/identity/archive/SQLite518 samples; audit không đổi
images. Offline replay từ chối9 corruption sets. Historical gate/no-effect/GC2
snapshots là Root guest observations, không host snapshot từng barrier.181 RAM
samples min MemAvailable125692KiB/max all PSS81154KiB, không peak/reservation.
Source/binary/status pins và terminal/reaped jobs chốt trong checkpoint.json.

Chưa gate signed candidate/install/activation trước inactive write, chưa actual
legacy/unsupported reader hoặc reciprocal/repeated OTA proof. [C3C2B plan](docs/development/ota-root-candidate-reader-plan.md)
ghi rõ one-shot receipt/same-boot admission identity cần xử lý ở roadmap; không
coi health gate sau install là install admission. GC partial origin, cross-boot
unresolved sector, redundant NOR/powercut và production policies còn mở. Không
full matrix/TSan/CI/commit/push/board/tunnel; goal OTA/P0 tiếp tục active.

## Dọn output sau C3C2A theo yêu cầu người dùng (02/12/2026)

Đã dọn tám exact directories: C3B2 no-effect image/signer cũ, guard prototype
u3d4b r1 và năm staging folders C3C2A; thu hồi thêm 2.871.951.360 bytes
(2,675 GiB) trong WSL. [Báo cáo dọn artifact](docs/operations/build-artifact-cleanup-2026-12-02.md)
ghi kế hoạch, retention và kết quả. Evidence
`build/evidence/build-cleanup-2026-12-02/after-c3c2a/` lưu manifest, archive,
retired disk hashes, ledger và verification complete; cleanup job terminal exit 0.

Đối chiếu 1.019 workspace files và 893 protected artifact/build-graph pins không
đổi; 15 protected roots và protoc36.2 còn đủ. Giữ bốn incremental builds,
SDK/toolchain/cache, current C3C2A images/signer, package C3B2 dùng lại, C3A primitive
và genuine legacy helper/evidence. Không build/test, source ứng dụng/config edit,
trim/compact/shutdown WSL, commit/push/CI hoặc board/tunnel. C3C2B đang triển khai
và chưa kiểm thử; tiếp tục signed candidate/activation gate theo plan hiện hành,
không suy checkpoint mới đạt từ thao tác dọn. Goal OTA/P0 còn active.

## C3C2B — candidate/activation gate đạt CP2 QEMU R9 (02/12/2026)

Theo quyền tự triển khai và [plan](docs/development/ota-root-candidate-reader-plan.md),
đã thêm private candidate reader role với sealed/bounded memfd, original deadline,
signed verity mount/readonly rootfs, actual reader/writer floor và fresh activation
gate. Policy LAB3 bind full bundle/image hashes; persisted install receipt vẫn2.
Thêm limited GC1 và genuine historical helper fixtures, host verifier cùng batch
negative-state checks. [Technical](docs/development/ota-root-candidate-readers.md)
phân biệt code đã triển khai và phạm vi chưa kiểm chứng.

Native incremental81,574s/56 C++ cases đạt; ASan subset39,455s/56 cases đạt.
Sáu contract/verifier CTest groups đạt. ARM bốn helpers82,765s/strip đạt; normal
note SHA giữ nguyên, limited note khác đúng GC ceiling; bốn app files không đổi.
Evidence `build/evidence/ota-c3c-candidate-readers/r1/`, `r2/` lưu inputs/status.
R2/r3 dừng trước boot do generic payload cap và thiếu ext4 headroom; đã sửa chỉ
payload≤512MiB, validate trước thay file, thêm cap/symlink regressions. Actual
mke2fs với bảy signed bundles385.921.094 bytes vào image512MiB đạt1,600s, inputs
không đổi. Python verifier/volume8 cases đạt; dùng lại C++/ARM khi chỉ Python đổi.

R4/R5/R6 đã terminal fail trước inactive write: diagnostic thiếu, mount leaf sai,
sysfs teardown read. Đã bổ sung bounded logs, exact `bundle` leaf và stable mapping
snapshots; r7 chạy lại9 candidate cases native/ASan đạt,50 case không đổi được
reuse, sáu CTest groups đạt, ARM installer đạt. [Checkpoint C3C2B](docs/development/ota-root-candidate-readers-checkpoint.md)
ghi revisions/lỗi/source pins. R7 full QEMU1198,883s và raw audit đạt,23 corruption
cases bị reject: sáu denials/valid install/fresh activation/A→B(no-effect)→fallbackA→
coldA,8 Root gates/2 no-regrant resumes/SQLite908 rows.328 RAM samples min126768KiB/
max all PSS80730KiB, không peak/reservation/board guarantee. Sau đó targeted red
regression chứng minh deadline edge; sửa cả stable snapshot và cùng global
baseline budget. R8 chủ động dừng để gom refinement. R9 đã kiểm đủ source cuối,
687 SHAa1d5607f41f795f6b82cad28368d78a73777c89eab2e4faa7ffbe28de40f2fe1.
R9 native/ASan11 candidate cases đạt,50 case không đổi reuse (61 mỗi variant),
ARM installer/sáu CTest groups đạt. QEMU R9 đạt 1.214,696 giây với mẫu 256 MiB,
hai NIC WAN/LAN, sáu denial, một install, fresh activation, A→B→A→A, hai resume
không cấp lại quyền ghi và tám Root gate. Raw audit và 23 ca verifier đạt.
SQLite 909 mẫu, 328 mẫu RAM với MemAvailable tối thiểu 124.856 KiB, PSS cộng tối
đa 81.109 KiB. Evidence `build/evidence/ota-c3c-candidate-readers/r9/checkpoint.json`.

Chỉ đạo mới của người dùng: tự commit code lên Git, kiểm/sửa CI rồi tiếp tục tự
động; thay yêu cầu dừng sau checkpoint trước đó. [Publication plan](docs/development/p0-ota-publication-plan-2026-12-02.md)
đã ghi phạm vi/điều kiện chốt. GitHub repo private/default main/push permission
đã kiểm, draft source review không private-key/token pattern hoặc binary; chưa
stage tại lúc chốt test. Publication tiếp theo là commit/push rồi kiểm CI theo SHA.
OTA lặp lại và các gate roadmap còn mở.

Kiểm kê WSL theo yêu cầu người dùng. Ba VHDX trên C chiếm 56,76 GiB, trong đó
Ubuntu chính 51,82 GiB. Đã dọn 15,56 GiB output đã dừng bên trong filesystem WSL
và lưu log. Phương án compact hoặc chuyển distro ghi tại
[báo cáo dung lượng](docs/operations/build-artifact-cleanup-2026-12-02.md).

P0/OTA đã push commit `5a8a3f46dd93996710f4b15372bed0511c4cad59` lên main.
[GitHub Actions run 46907407122](https://github.com/test2012vnz/sbk_linux/actions/runs/46907407122)
đã nhận sáu job cho SHA này. Sau audit R9 đã dọn thêm 4,31 GiB artifact cũ
bên trong Ubuntu và chạy TRIM. Compact VHDX cần PowerShell quản trị Windows.

Người dùng đã chạy compact. VHDX giảm từ 51,82 xuống 33,82 GiB, thu hồi 18,00
GiB. C báo 27,51 GiB trống ngay sau thao tác. Ubuntu khởi động lại, bốn cache
build đọc được và SHA-256 journal/NOR R9 vẫn đúng. Ước lượng tiến độ P0 toàn
roadmap khoảng 55% theo khối lượng triển khai và các gate đã kiểm. MQTT/outbox,
Web/API, OTA lặp, tunnel production và HIL/board còn mở.

Đã rà backlog và gạch 12 ID đã đạt phạm vi ghi trong bảng. RL09 còn mở.
[Kế hoạch OTA lặp lại](docs/development/ota-reciprocal-install-plan.md) ghi các
giả định one-shot hiện có, transaction theo generation và phép thử A→B→A.
Mã RL09 bắt đầu sau khi chốt CI của commit P0.

### P0 CI — đang xác minh bản sửa (02/12/2026)

Run `46907407122` của `5a8a3f4` đã đạt native Debug và IPsec LAB. Gateway dừng
ở bước kiểm UID, Release dừng ở lỗi compiler trong fixture RAUC và ASan báo
hai lỗi đo ELF host vượt `MAX_ELF`. Bản sửa trong phạm vi test. WSL đạt hai
ca tái hiện với đầu vào mode `0700`, 8/8 ca CTest gateway và 8/8 ca RAUC
confirmation. Translation unit RAUC biên dịch với tối ưu Release và Fortify.
Hai ca ELF đạt 2/2 trên Debug và 2/2 trên ASan/UBSan, thêm kiểm tra artifact
quá trần bằng sparse tail. Main đã xác minh ở `ba3ac5b6b0f323569c53ec10c34b29cda6cef2dc`.
[Run 46915434373](https://github.com/test2012vnz/sbk_linux/actions/runs/46915434373)
đã nhận cả sáu job cho SHA mới. Run gốc `46907407122` đã kết thúc
với 3/6 job thành công, gồm Debug (0 lỗi trên 1.570 ca liệt kê), IPsec LAB
(11 ca) và TSan (318 ca concurrency và 13 manager polling). Các lỗi còn lại
là ba nhóm đã sửa. Log và SHA-256 của cả sáu job gốc nằm trong
`build/evidence/p0-ota-publication/verification-5a8a3f46dd93996710f4b15372bed0511c4cad59.json`.
[Run `46915434373`](https://github.com/test2012vnz/sbk_linux/actions/runs/46915434373)
kết thúc 5/6 job đạt. Ba lỗi trước đã qua: Gateway có 17/17 polling, 4/4 nhóm
UID và 2/2 time/update. ASan 0 lỗi trên 1.570 ca liệt kê. Release hoàn tất
build, trượt duy nhất `IpcQuery.ThirtyTwoPendingContextsAndPrincipalAdmission`
với 29/32 pending do fixture chờ cố định như lỗi PL06 đã ghi. Thay fixture
bằng áp lực bounded và xác nhận mức pending từ metrics. WSL 30/30 lượt
Debug, 30/30 fixture tối ưu link lib Debug, 26/26 suite Query. Kết quả hosted
`ba3ac5b` tại `build/evidence/p0-ota-publication/verification-ba3ac5b6b0f323569c53ec10c34b29cda6cef2dc.json`.
Bản sửa fixture đã push và xác minh remote `main` tại
`f3f402c5f8a584bb51671a10890039d17b21ad18`.
[Run 46923314816](https://github.com/test2012vnz/sbk_linux/actions/runs/46923314816)
đã nhận đủ sáu job cho SHA này và đang chạy.
[Technical và evidence](docs/development/ota-p0-ci-gateway-permissions.md).

### Baseline P0 CI đạt 6/6 (03/12/2026)

Đã xác minh [run 46923314816](https://github.com/test2012vnz/sbk_linux/actions/runs/46923314816)
trên `f3f402c5f8a584bb51671a10890039d17b21ad18`. Debug, Release và ASan/UBSan đều
có 0 lỗi trên 1.570 mục CTest mỗi job. TSan đạt 318 concurrency và 13 manager
polling. Gateway đạt 17 polling, 4 UID và 2 time/OTA. IPsec LAB đạt 11.
Ca áp lực IPC từng trượt đạt trên Release (0,08 s). SHA-256 từng log đã lưu tại
`build/evidence/p0-ota-publication/verification-f3f402c5f8a584bb51671a10890039d17b21ad18.json`.
Tiếp tục RL09 dưới scope đã ủy quyền. [Kế hoạch](docs/development/ota-reciprocal-install-plan.md).

### RL09 C3C3.1 — record và journal đã qua kiểm thử component (03/12/2026)

Thêm intent/receipt v1 theo generation và journal ghi bền dưới lease. Codec
so exact bytes, theo dõi A→B lẫn B→A, phân biệt ảnh cũ/candidate/partial, và
xác minh thay đổi bộ đếm nguồn khi đọc lại sau reboot. Journal bounded giữ chỗ
cho receipt, xử lý staging bằng readback và chỉ trả `already_recorded` khi
gặp lại intent đã publish. Technical ở [journal RL09](docs/development/ota-install-generation-journal.md).

Target `sbk-edge-root-reader-source-tests` đạt **38/38 Debug + 38/38 ASan/UBSan**
dưới UID thường, gồm 23 ca mới và 15 ca Root reader đã có. Kiểm qua 5 điểm
publish của từng record và tiến trình thoát đột ngột sau intent durable. Log
và source hashes ở `build/evidence/ota-c3c3.1/`, base `f3f402c`. Thay đổi RL09
ở worktree. Bước kế tiếp C3C3.1 reader-floor extension và inventory, rồi tích
hợp cài/activate/confirm/rollback hai slot trên QEMU.

### RL09 C3C3.1 reader-floor và C3C3.2 vai trò slot (03/12/2026)

Đã thêm note generation và inventory opt-in với cùng kiểm tra cặp record
của journal. Gate kiểm cả hai reader, writer v1, version đang lưu và pending.
ELF hai note hiện ở fixture host. Parser của `f3f402c` đọc lại đúng metadata
v1 của fixture sau strip. Native installer đã lấy lock trước khi đo trạng
thái và dùng chung mapping native A/B cho device, serial, readonly, config
RAUC và backend. Luồng v1–v3 tiếp tục A→B.

WSL đạt **71/71 Debug + 71/71 ASan/UBSan** với UID thường, Python **11/11**,
owner legacy **6/6**, contract process installer/trial **1/1**. Log gồm
`reader-bridge-final.json` và `reader-floor-sources.json` trong
`build/evidence/ota-c3c3.1/`. Mã RL09 vẫn ở worktree. Gate chưa được dùng ở
writer thực. Kế tiếp là proof candidate có role/generation, hạ quyền boot
đích qua NOR guard và writer/activation theo journal. Sau đó chạy CP2 QEMU.
[Technical](docs/development/ota-install-generation-journal.md#khai-báo-reader-của-format-generation).

### RL09 C3C3.2 — candidate preflight v2 (03/12/2026)

Policy v4 pin job/release/bundle. Chế độ `--candidate-only` chọn nguồn thật
A hoặc B, xác minh signed candidate, manifest digest, inventory theo
generation và reader floor của hai ảnh rồi đo lại slot/NOR/inventory sau
quiescence. Request/proof riêng v2. Verifier Python đối chiếu với pins của
runner. Đường ghi và receipt one-shot giữ v1–v3.

WSL candidate **15/15 Debug + 15/15 ASan/UBSan**, policy Debug **11/11**,
verifier Python **11/11** và contract process **1/1**. Cross-build incremental
thành công, ELF64 AArch64. Log và input hash ở `build/evidence/ota-c3c3.1/`.
Mã ở worktree, QEMU v4 chưa chạy. Tiếp theo nối effect hạ quyền boot qua
NOR guard và dùng proof/journal làm điều kiện thực sự trước dispatch.
[Technical](docs/development/ota-install-generation-journal.md#candidate-preflight-theo-generation).

### RL09 C3C3.2 — journal hạ quyền boot đích (03/12/2026)

Thêm disarm intent/receipt v1 dành riêng cho generation, ghi bền dưới owner
lease. Preflight v4 kiểm CRC NOR, boot order và lượt boot của nguồn. Proposal
chỉ cho đưa counter đích về `0`. Journal guarded yêu cầu biên nhận đọc lại
đích disabled trong cùng boot và khớp bytes install intent. Receipt sau
reboot dùng để đối chiếu, giữ trạng thái chờ phục hồi.

WSL UID 65534 **50/50 Debug + 50/50 ASan/UBSan**, gồm bảy ca mới.
Process contract legacy **1/1**. Incremental cross-build installer xuất
ELF64 AArch64. Log và SHA-256 tại `build/evidence/ota-c3c3.2-disarm/`,
base `f3f402c`, thay đổi cục bộ. V4 vẫn chỉ thực hiện preflight. Kế tiếp
mở catalog/reader floors cho hai record mới, xác minh last-good và nối
`fw-env-guarded` dưới cùng lease. Sau đó kiểm writer và boot hai chiều trên
QEMU ARM64 256 MiB, 2 Ethernet WAN/LAN.
[Technical](docs/development/ota-install-generation-journal.md#journal-hạ-quyền-boot-của-slot-đích).

### RL09 C3C3.2 — kiểm tương thích journal hạ quyền boot (03/12/2026)

Note generation v2 khai báo bốn format. Preflight v4 dùng inventory guarded
và bắt buộc note v2 từ cả nguồn lẫn candidate. Proof mang hash của hai note
để verifier so với ELF đã đo. Record thiếu cặp hoặc staging giữ gate đóng.
Parser `f3f402c` và parser mới đo cùng metadata legacy v1 từ ELF đã strip.

Targeted **94/94 Debug + 94/94 ASan/UBSan**, Python **28/28**, legacy process
**1/1**. Installer cross-build đạt ELF64 AArch64. Log và SHA-256 tại
`build/evidence/ota-c3c3.2-guarded-reader/`. Thay đổi cục bộ trên `f3f402c`.
Note mới hiện ở fixture. Bước tới là xác minh nguồn last-good và nối effect
NOR thật dưới lease. QEMU ARM64 256 MiB, hai Ethernet WAN/LAN sẽ kiểm cùng
activation và health sau khi đóng gói reader thực.
[Technical](docs/development/ota-install-generation-journal.md#reader-floor-của-journal-hạ-quyền-boot).

### RL09 C3C3.2 — nối writer cho nguồn provision ban đầu (03/12/2026)

Mode `--install-generation` nối preflight v4, proof lại nguồn A, NOR guard,
journal và RAUC trong một lease. Ghi intent trước grant và trước dispatch.
Đích đã disabled chỉ cần đọc lại. Kiểm source/target/NOR sau khi RAUC đóng.
Hash qua reboot chuẩn hóa thứ tự biến do `saveenv` sắp key khác `fw_setenv`.
Hash dùng trong cùng boot vẫn đo nguyên sector.

Targeted **53/53 Debug + 53/53 ASan/UBSan**, process contract **1/1**. Cross-build
installer ELF64 AArch64 đạt. Log, danh sách source và hash tại
`build/evidence/ota-c3c3.2-writer/`. Thay đổi cục bộ trên `f3f402c`. Chưa chạy
writer v4 trên guest. Tiếp theo nối activation/health và đọc last-good theo
generation, đóng gói runner QEMU ARM64 256 MiB với hai Ethernet WAN/LAN, rồi
kiểm cài hai chiều và các điểm ngắt. Migration dữ liệu vẫn là tiêu chí RL09.
[Technical](docs/development/ota-install-generation-journal.md#đường-cài-theo-generation-trong-guest-lab).

### RL09 C3C3.2 — activation và kiểm tra boot theo generation (03/12/2026)

Thêm activation intent/receipt v1 pin install readback và exact bytes.
`--activate-generation` đo image, native boot và reader floors, giữ counter
nguồn, cấp một lượt candidate qua helper NOR dùng chung. `--inspect-generation`
đọc lại trial/fallback và phục hồi receipt khi thiếu. Generation có activation
giữ pending để chờ health. Reader note v3 khai báo sáu format trong fixture.

Targeted **111/111 Debug + 111/111 ASan/UBSan**, Python **24/24**, process contract
**1/1**. Cross-build installer/trial ELF64 AArch64 đạt. Parser baseline đọc
cùng metadata legacy từ ELF v3 đã strip. Log và hash tại
`build/evidence/ota-c3c3.2-activation/`. Code cục bộ trên `f3f402c`.
Chưa chạy activation/inspection v4 trong QEMU. Bước tiếp theo nối health và
last-good vào generation, đóng gói reader của owner thực, rồi kiểm cài hai
chiều/rollback và các điểm ngắt trên QEMU 256 MiB, hai Ethernet WAN/LAN.
[Technical](docs/development/ota-install-generation-journal.md#kích-hoạt-slot-theo-generation).

### RL09 C3C3.2 — nguồn health gắn với generation (03/12/2026)

Owner config v4 lấy job và image từ journal install/activation. Native digest
pin generation, các record và context thực. Đọc đúng candidate A hoặc B,
kiểm kernel/app/process và marker trước scoped health confirmation. Hỗ trợ
khởi động lại process khi writer đã đổi NOR và còn intent chưa có receipt.
Full owner phát note generation v3. History generation được bảo toàn dưới
giới hạn 124 entry trước startup, chờ nối retention và cold-boot last-good.

**118/118 Debug + 118/118 ASan/UBSan**, hai owner contract Debug **8/8** và
full owner contract ASan **4/4**. Source/reader/retention chạy UID 65534.
Health owner cross-build ELF64 AArch64, đo note v3 trên binary thực. Sau
vector fallback cuối chạy lại source 71 và contract, dùng lại reader 28 và
retention 19 có đầu vào không đổi. Log và hash ở
`build/evidence/ota-c3c3.2-generation-health/`. Code cục bộ trên `f3f402c`.
Chưa kiểm owner config v4 trong QEMU. Tiếp theo lưu bằng chứng last-good
qua cold boot, nối retention và quyền cài generation sau, rồi đóng gói
QEMU 256 MiB, hai Ethernet WAN/LAN để kiểm cài hai chiều và rollback.
[Technical](docs/development/ota-install-generation-journal.md#health-owner-với-journal-generation).

## Đánh dấu ID đã hoàn tất trong kế hoạch (03/12/2026)

Theo yêu cầu người dùng, mục 11 của kế hoạch tổng dùng gạch ngang riêng cột
ID cho 13 hạng mục đã đạt phạm vi được ghi nhận. Gồm PL05–PL09, DV02, DV03,
DV06, CT01, CT02, NT02, NT03 và VP02. Các mục còn thiếu tiêu chí nghiệm thu
giữ nguyên, bao gồm RL09 đang triển khai. Con số 13/49 là số hạng mục được
đánh dấu, không phải tỷ lệ hoàn thành P0 theo khối lượng.

Checkpoint chỉ Markdown, kiểm cấu trúc bảng, số ID và diff. Không sửa mã
nguồn hoặc chạy lại build/test cho thay đổi tài liệu này.

## RL09 C3C3.2 — last-good và quyền cài tiếp qua cold boot (03/12/2026)

Thêm last-good v1 theo generation/revision, pin exact install/activation và
cặp scoped health intent/receipt, slot, hai image và NOR. Owner lưu proof
trước công bố confirmed; cùng boot có thể tiếp tục publish dở. Installer từ
generation 2 dùng last-good đã commit và pin vào disarm. Mỗi lần health ở boot
mới append revision, giữ chuỗi hash. Note generation v4 có bảy format.
Preflight chừa đủ entry cho install, activation, health và proof trong trần
native 128, trước khi nối collector history.

**123/123 Debug + 123/123 ASan/UBSan**, Python reader/verifier **24/24**.
Hai process contract đạt **2/2** ở cả hai build. Source/reader chạy UID 65534,
ASan có leak detection và cả sanitizer dừng ngay khi có lỗi. Ba executable
cross-build ELF64 AArch64; đo note v4/bảy format và baseline parser trên ELF
strip cho cùng metadata legacy. Đã đối chiếu 34 hash source; ba cache không
còn việc build pending. Log/hash/artifact ở
`build/evidence/ota-c3c3.2-last-good/`, code cục bộ trên `f3f402c`, chưa push.

Cold boot sau proof commit đã kiểm ở component, chưa chạy guest v4. Reboot
giữa NOR health effect và proof commit hiện fail closed. Bước tiếp theo lưu
proof chuẩn bị trước effect để khôi phục ca này, sau đó retention generation,
fallback sau confirm và QEMU ARM64 256 MiB/hai Ethernet WAN/LAN. COW migration
còn mở; tunnel và board/HIL để sau.
[Technical và giới hạn](docs/development/ota-install-generation-journal.md#last-good-bền-vững-và-quyền-cài-generation-kế-tiếp).

## RL09 C3C3.2 — prepared health-proof component (03/12/2026)

Triển khai plan v1 pin NOR trước effect và last-good dự kiến, exact health
intent và cặp image. Phân loại confirmed/no-effect/unresolved qua cùng boot
hoặc reboot; chỉ confirmed được resolve receipt/proof của scope cũ. PlanStore
giữ owner lease, dùng `.next`/fsync/no-replace, chặn quota, predecessor thiếu,
staging xung đột và tạo plan sau health đã commit. Không cấp effect từ plan.

**96/96 Debug + 96/96 ASan/UBSan**, UID 65534, gồm 16 ca mới và hồi quy
NOR/install/activation/last-good. Chỉ build incremental một target component.
Log/hash tại `build/evidence/ota-c3c3.2-health-plan/`. Code cục bộ trên `f3f402c`,
chưa commit/push. Native writer/Owner chưa gọi component; reader note vẫn v4
và inventory tiếp tục reject plan. Không có cross-build/QEMU mới ở checkpoint
này; khe hở reboot của luồng native chưa đóng.

Tiếp theo nối callback trước grant, atomic receipt/recovery, terminal no-effect
qua reboot và reader floors; điều chỉnh quota generation riêng. Sau đó retention
và OTA hai chiều trên QEMU ARM64 256 MiB, hai Ethernet WAN/LAN. Migration COW,
board/HIL và tunnel vẫn giữ gate riêng.
[Technical](docs/development/ota-install-generation-journal.md#prepared-health-proof--component-lưu-trước-effect).

## RL09 C3C3.2 — nối planned health vào native Owner (03/12/2026)

Owner generation nối scoped intent/receipt v5, atomic publish và durable plan
trước grant. Startup phục hồi receipt/proof từ actual NOR dưới lease mới,
giữ scope boot cũ; outcome v2 lưu actual boot/slot/NOR và phân biệt chưa grant
với no-effect. Reader note v5/tám format và base ranges cập nhật trước write.
Quota generation 123/117 giữ trần 128; legacy giữ 124. Sửa collection recovery
để không vừa duyệt vừa thêm file và đếm lặp gần quota.

**221/221 Debug + 221/221 ASan/UBSan**, Python **24/24** và hai process contract
**2/2** ở cả hai build. Source/reader/retention UID 65534, scope root/pidfd/UID
21005. Preflight/activation yêu cầu candidate writer đủ tám format, thêm
regression cho từng writer bị thiếu. Cross-build ba executable ELF64 AArch64
đạt; đo note v5/tám format trên
binary full owner, đối chiếu parser baseline trên ELF strip. Sau collection
fix, rebuild owner trên ba cache và kiểm lại contract. Sau writer-floor fix,
kiểm lại source/reader/candidate/contract ở cả Debug/ASan và dùng lại 57 ca
effect/scope/retention không đổi. Evidence/48 source hash ở
`build/evidence/ota-c3c3.2-native-health-plan/`. Code cục bộ trên `f3f402c`, chưa
commit/push hoặc có CI mới.

Native path đã nối, positive flow v5 chưa kiểm trong QEMU. Admission startup
còn direct write, cần chuyển publication nguyên tử trước các ca mất nguồn.
Tiếp theo làm phần đó, đóng gói reader/config/runner v5 và kiểm boot/health/
cold recovery/OTA hai chiều trên
QEMU ARM64 256 MiB với hai Ethernet WAN/LAN. Retention generation, fallback
sau confirm và COW migration giữ mở; tunnel và board/HIL để sau.
[Technical](docs/development/ota-install-generation-journal.md#native-planned-health-v5-và-phục-hồi-publication).

## RL09 C3C3.2 — admission publication nguyên tử (03/12/2026)

Thay direct write của admission và runtime identity bằng inode vô danh,
fsync file → no-replace link → fsync directory. Giữ format v1 và reader
note v5. Startup kiểm exact file đã có và đồng bộ lại trước dùng để phục hồi
interruption sau link. Filesystem thiếu O_TMPFILE/linkat bị chặn, không dùng
direct-write fallback. Không sửa hoặc loại bỏ admission hỏng từ writer cũ.

**136/136 Debug + 136/136 ASan/UBSan**, UID 65534, gồm 16 ca mới với exception
và process `_exit` tại sáu phase. Owner contract **1/1** ở cả hai build.
Cross-build Owner ELF64 AArch64 đạt và đo note v5/tám format trên binary
thực. Ba cache không còn build pending; 49 input hash và log ở
`build/evidence/ota-c3c3.2-atomic-admission/`. Code cục bộ trên `f3f402c`, chưa
commit/push. Chỉ chạy kiểm thử trực tiếp; không lặp full matrix.

Kế tiếp đóng gói runner/config generation v5 và kiểm boot/health, cold recovery,
OTA hai chiều trên QEMU ARM64 256 MiB, hai Ethernet WAN/LAN. Hỗ trợ primitive
filesystem trong guest, retention generation, fallback sau confirm, reader-first
rollout và COW migration vẫn cần evidence; RL09 còn mở, board/tunnel để sau.
[Technical](docs/development/ota-install-generation-journal.md#publication-nguyên-tử-của-admission-và-runtime-identity).

## RL09 C3C3.2 — runner reciprocal và lỗi boot scratch (03/12/2026)

Thêm mode QEMU generation v5 với ba image A0/B1/A2, hai bundle signed verity,
policy v4 trên payload readonly và năm cold-process boots dự kiến. Harness
thực thi native health trước install tiếp, kiểm dữ liệu owner và identity,
giữ progress riêng ngoài NOR authority. Regression observer/step/script **6/6**,
legacy candidate policy **12/12**, gateway startup native **1/1** đạt. CTest
đăng ký `ota-generation-lab-policy`; không compile lại C++ hoặc full matrix
cho thay đổi Python/script này.

R1 boot đúng 256 MiB/two NIC nhưng phát hiện Python closure cache cũ; packager
đã overlay toàn bộ nhóm integration cùng worktree và ghi hash. R2 cài/đọc lại
B1, activation một attempt và boot B thực. PSS RAUC sampled 5516 KiB, minimum
MemAvailable sampled 126592 KiB khi install; đây không là đo peak hoặc board.
Native health B bị chặn lineage, không ghi nhận OTA pass. Audit quiescent
chứng minh ba biến scratch U-Boot đổi theo slot gây lệch stable hash. Sửa
builder generation dùng local Hush, giữ legacy mặc định và mọi guard NOR.

R3 đã vượt lineage, ghi/readback health v5 và persist last-good B. Main fence
channel do phản hồi vượt original 500 ms; run terminal fail, chưa đủ chuỗi.
Audit trên bản sao ext4 đã replay thu được đầy đủ record committed và NOR
khớp receipt; không sửa original image. Nối tối đa một restart Owner/Main
chỉ khi protected receipt/plan/last-good/Main journal cùng boot/operation
đã commit, lease cũ đã nhả. Main resume với confirm_calls=0, không regrant;
deadline giữ nguyên. Sửa resume event lấy version receipt thực. Generation
fixture dùng quota archive 1024, giữ nguyên page/cache budget.

Regression hiện **9/9**, ba group Debug owner/observer/gateway **3/3**,
Owner contract ASan/UBSan **1/1**; cross-build Owner AArch64 đạt. Dùng lại
source/journal tests không đổi. R4 đã đạt A→B/native confirmed B. Cold B ghi intent/plan nhưng
original 500 ms hết trước effect; quiescent NOR vẫn khớp exact preimage,
không có receipt/proof mới. Giữ fail closed, không cấp lại operation đó.

Thêm option LAB `--operation-budget-ms=N` trong 10..1000, default 500 giữ
nguyên. Root generation truyền 1000 ms trước tạo request mới; không đổi
wire/Core options/schema và không gia hạn deadline cũ. Regression delay
600 ms hợp lệ trong window 1000 ms, reject 9/1001 trước dispatch; Debug
channel/Owner/observer **3/3**, ASan/UBSan channel/Owner **2/2** đạt. Hai
executable cross-build AArch64 đạt; tạo gateway package mới pin updater ELF.
R5 terminal fail sau bốn boot thực: A0 cài/activate B1, B1 confirm, cold B1
confirm rồi cài/activate A2, A2 confirm. Host observer dự đoán sai source
counter B=2, trong khi cold health đã đặt lại B=3 trước activation sang A.
Sửa observer suy counter từ actual activation receipt/last-good; Python
regression **10/10** đạt. Giữ source/hash observer cũ, status fail gốc và
revalidate cả prefix bốn boot trước continuation trên đúng image đã quiesce.
Cold A cuối vẫn fail trước receipt, không nhận đủ A→B→A/cold health pass.
Command/status/log ở `build/evidence/ota-generation-v5/r5/`.
Đã đối chiếu 72 input hash, các harness thực sự đã đóng gói, Owner note v5/
tám format và hai ELF AArch64. Ba cache updater/Owner không còn build pending.
Hai debug boot trên bản sao file riêng giữ nguyên slot/helper ELF và image
gốc. Log guard rỗng; interpose exception chỉ trong môi trường debug xác định
`main channel revoked before grant`. Chưa kết luận nguyên nhân timing cho đến
khi đối chiếu original window với poll events. Debug không tính vào positive
OTA evidence. Tiếp theo đo điểm thu hồi, sửa đúng phần nghẽn và kiểm lại.
Retention, fallback sau confirm, storage fault, reader-first và COW vẫn mở.
Source cục bộ trên `f3f402c`, chưa commit/push. Tunnel/board/HIL để sau.
[Technical](docs/development/ota-install-generation-journal.md#runner-reciprocal-generation-trên-qemu).

## RL09 — giảm quét journal lặp trước health grant (03/12/2026)

Audit original R5 sau replay trên bản sao ext4: cold A pending có NOR khớp
exact preimage, marker vẫn của boot A trước, không có receipt mới. Debug
clone ghi request issued 24189/deadline 25189 ms và native denial đúng 25189;
không quy lỗi input/config thành bằng chứng file đã thay khi window hết hạn.

Thêm `Journal::snapshot()` theo giá trị, gộp các accessor liên tiếp dưới cùng
lease trong native plan prepare/recovery, generation capture và activation.
Giảm ba scan thừa trong prepare; giữ full validation, các gate trước ghi,
request cap/fencing và payload/reader version. Không thêm cache persistent.
Regression mới kiểm lifetime độc lập, publication mới và historical binding
bị đổi sau snapshot.

**138/138 Debug + 138/138 strict ASan/UBSan**, UID 65534; Owner contract **1/1**
mỗi build. Ba helper cross-build AArch64, actual Owner note v5/tám format.
72 source input SHA `3956fdea41abd096eb38c87eb3a1f9da2a1956c9f3198f051e6776d44571852a`;
ba cache selected không còn pending. Log/artifact ở
`build/evidence/ota-generation-v5/snapshot-scan/`. Không chạy full matrix.

R6 trên `/var/tmp/sbk-edge-generation-v5-r6` terminal fail sau 895,466 giây:
ba boot đầu được host xác minh, hai signed install/activation đạt. Health A
thiếu receipt mới. Audit quiescent khớp exact preimage A0/B3, marker health
vẫn của cold B; không suy ra đã có effect. Snapshot grouping chưa đủ giải
quyết sequence. Evidence đã freeze, không nhận pass từ component tests.
Đã dọn 4,59 GiB logical của các bản giải nén/staging tạo lại được ở R1–R4,
giữ hash image/NOR/journal/log; không compact Windows VHDX. RL09 còn các gate
retention, post-confirm fallback, storage fault, reader-first và COW migration.
Chưa commit/push/CI mới; tunnel, board và HIL để sau.
[Technical](docs/development/ota-install-generation-journal.md#snapshot-journal-cho-các-lượt-đọc-liên-tiếp).

## RL09 — giảm validation record lặp trong request (03/12/2026)

Memoize positive codec validation theo exact `(bytes, Kind)`, thread-local
128 FIFO key × tối đa 4096 byte. Hit tạo JSON mới, không giữ DOM mutable hoặc
cache file/native authority; file/reader/hash/deadline vẫn kiểm tại boundary.
Kind lạ và byte mới bị validate đầy đủ; invalid không chiếm cache. Prepare
dùng một fresh snapshot cho binding và revision, không nhận State của caller.

**181/181 coverage Debug + 181/181 ASan/UBSan**: 33 parser, 139 source/journal,
tám scope UID 65534 và một requester cần root chạy riêng. Owner contract 1/1
mỗi build; strict sanitizer/leak detection. Năm helper AArch64, actual Owner
v5/tám format; ba selected cache không pending. 72 source SHA
`9d0fca002977619dba22cfd546ed73c3706078d8680c8a1d7348bfe373cfd836`.
Log/hash/commands tại `build/evidence/ota-generation-v5/byte-validation/`.

Benchmark corpus R6 mười biến thể/300 lượt: hit 63301 µs so với 758283 µs,
giữ 26961 byte key. Đây là O2 harness/channel Debug trên host, không là timing
QEMU/board. R7 trên `/var/tmp/sbk-edge-generation-v5-r7` terminal **0** sau
954,803 giây, đủ năm process boots A0→B1→cold B1→A2→cold A2, RAM 256 MiB và hai
WAN-LAN NIC. Hai signed install/activation, bốn native/Main confirmations và
last-good chain qua hai cold boot đạt; original window 1000 ms giữ nguyên.
Không dùng transport resume trong lượt này.

Audit quiescent kiểm exact raw record/plan/proof, final image A2/B1, NOR A3/B3,
order `A B` và marker/sector hash khớp last-good; không staging. Reference và
identity digest đọc từ disk khớp report, original image không đổi. Minimum
MemAvailable sampled 127648 KiB, maximum tổng PSS sampled 81840 KiB; không là
peak hoặc board bound. Source overlay ZIP SHA
`83204719b8179d5e8ffe5e2c90bf6396c35b0634b03c6dab3375cec66bc72ec0`
giữ đủ 72 input theo baseline và đã kiểm round-trip. Evidence R7 chứa actual
commands/status, từng boot, frozen records và hai audit. Không chạy lại build/
CTest cho cập nhật Markdown hậu kiểm.

Checkpoint positive đã đạt, chưa chốt RL09. Đã lập
[kế hoạch post-confirm fallback](docs/development/ota-post-confirm-fallback-plan.md)
trước GC/compaction, tách health của slot phục hồi với kết quả job candidate.
[COW Manager config](docs/development/ota-config-cow-plan.md), storage reservation,
reader-first, high-water/fault cuts và deliberate lost-reply giữ gate riêng.
Chưa commit/push/CI mới, tunnel và board/HIL để sau.
[Báo cáo checkpoint QEMU](docs/development/ota-reciprocal-qemu-checkpoint.md).
[Technical](docs/development/ota-install-generation-journal.md#memoization-của-codec-lab-theo-exact-bytes).

## RL09 — mô hình và journal observation cho post-confirm fallback (03/12/2026)

Triển khai `rauc_fallback_record.hpp`, đối chiếu raw NOR/restore counter trong
`rauc_install_nor.hpp`, opt-in history/last-good trong install journal và
`rauc_fallback_journal.hpp` component publisher. Record pin full previous
health/proof, install/activation, boot/slot/image và preimage; không cấp effect
hoặc báo candidate thành công. Default policy reject, note v5/tám format và
NativeSource chưa bật writer mới.

Publisher giữ descriptor/lease, no-replace atomic inode và fsync; observation
pending chặn install. Source boot phải giảm counter, chỉ observation thấp
nhất còn pending được consume; không cho renew candidate để bỏ qua recovery.
Source đã khỏe có thể cold boot và bắt đầu install generation tiếp. Các case
đều là component/temp-file, không phải actual native fallback.

Tái hiện thêm lỗi base codec nhận JSON + literal NUL/suffix trên binary R7 cũ.
Đã thêm guard và regression direct/memoized parser; JSON hợp lệ không đổi
wire/version. Model + hardening đạt 185 Debug ở checkpoint đầu; journal tiếp
theo đạt **167/167 source Debug UID 65534**, dùng lại **34/34 codec** có input
không đổi/no pending, tổng coverage hiện **201 Debug**. Kiểm publication cuts,
lease/mode, immutable/reference, namespace, capacity-only fixture, pending,
superseded counter, cold source và next install. Không chạy full matrix.

Source/evidence ZIP/hash và logs ở `build/evidence/ota-post-confirm-fallback/`.
ASan/ARM/native helpers chưa rebuild cho scope mới; R7 chỉ thuộc cohort đã
đóng băng trước đó. Tiếp theo nối reader inventory/ELF floor, prepared plan
và historical recovery khi đã fallback, NativeSource binding ổn định qua
restart, event/job recovery incident rồi QEMU 256 MiB/hai WAN-LAN NIC. Không
nới same-slot rule hoặc xóa staging để né proof thiếu. RL09 giữ mở; chưa
commit/push/CI mới, tunnel và board/HIL để sau.
[Kế hoạch](docs/development/ota-post-confirm-fallback-plan.md) ·
[Technical](docs/development/ota-install-generation-journal.md#mô-hình-quan-sát-fallback-sau-confirm).

## RL09 — prepared health và proof lịch sử khi đã fallback (03/12/2026)

Tiếp tục phạm vi tự động đã ủy quyền, theo
[kế hoạch fallback](docs/development/ota-post-confirm-fallback-plan.md).
Plan owner/inventory dùng chung predecessor binding, full observation và
exact preimage; policy mới opt-in mặc định reject. Pending source boot không
cho candidate hoặc source boot đã supersede nhận plan/grant mới. Inventory
đọc observation nhưng reader floor v5 hiện hành vẫn từ chối writer mới.

Thêm historical NOR readback: marker/boot/operation và stable hash của effect
gốc được kiểm sau khi planned slot hết attempt và bootloader chạy slot kia.
Chỉ restore đúng other counter; giữ CRC/layout/tail/biến khác và image scope.
Recovery lưu receipt/proof cho boot gốc, không effect dispatch mới hoặc
current-boot health. Caller generation/native đã nối phép đo; event nêu
origin slot và hai health flags riêng. Chưa đổi terminal install history.

**192/192 Debug source/journal UID 65534**, gồm 15 cuts quanh prepared plan,
receipt và historical proof; reuse **34/34 codec** có input không đổi/no
pending, tổng coverage Debug 226. Owner build/contract **1/1** đạt. Đo actual
Debug ELF sau strip vẫn note v5/tám format. Không chạy full matrix hoặc lặp
test sau Markdown. 74 source input/archive round-trip; manifest
`7e0bf4729daaf6226ccef25b6bf2580ede7a27f883e092ef20f580dbe72d1920`,
evidence `build/evidence/ota-post-confirm-fallback/prepared/`.

Mọi build/test session của checkpoint đã terminal success. Chưa ASan/ARM
hoặc QEMU cho scope mới, không stage helper stale. Tiếp theo nối native
observation publisher/admission/digest, reader note v6/ninth format và incident
report rồi batch sanitizer/ARM/QEMU 256 MiB/hai WAN-LAN NIC. Reader-first/COW/
GC/storage fault giữ gate riêng; RL09/P0 chưa đóng. Không commit/push/CI mới;
tunnel và board/HIL để sau.
[Technical](docs/development/ota-install-generation-journal.md#prepared-health-và-phục-hồi-proof-lịch-sử-sau-fallback).

## RL09 — native fallback admission và reader floor v6 (03/12/2026)

Tiếp tục scope tự động theo [plan](docs/development/ota-post-confirm-fallback-plan.md).
Đã nối observation writer vào NativeSource/Owner dưới full image/process/
config/data/reader gates. Recovery-only View không được tạo admission; Owner
hoàn tất proof lịch sử, refresh, publish observation rồi freeze digest. View
pin immutable current-boot observation trước latest-good, giữ binding qua
publication/effect/proof/restart; kiểm exact preimage hoặc prepared readback.

Install note v6 thêm format thứ chín; base sáu format/health v5/good-plan v1
giữ nguyên. Parser nhận diện v1..5 nhưng writer mới từ chối peer thiếu range
ngay cả inventory rỗng. Candidate/install/activation/health chọn inventory có
fallback rõ ràng. Incident và recovery-health event giữ original target job/
release riêng với running source image, không ghi lại terminal install history.

**285 C++ coverage Debug +285 ASan/UBSan**: 197 source, 34 codec, 30 floor,
tám scope và 14 candidate UID 65534, hai case cần root bổ sung riêng. Tám
process/Python group coverage mỗi build; ASan batch đầu bảy pass/một lỗi thiếu
hai executable. Đã giữ log lỗi, build đúng hai helper và focused 1/1 đạt;
không lặp full/source matrix. Debug/ARM dry-run thấy hai helper stale, đã làm
mới closure, Debug focused effect contract đạt lại.

Bảy actual AArch64 helpers, actual Owner v6/chín install format, ba selected
cache không pending. Host ASan stripped ELF quá packaging cap được reject
đúng; chỉ kiểm bounded PT_NOTE, không tăng cap. ARM release đo đầy đủ.
74 source input/ZIP round-trip, manifest
`2e1dfaff60863def4158bc24b552cc6035fb2a30465e0d9d6885a28649241564`;
evidence `build/evidence/ota-post-confirm-fallback/native/`. Mọi checkpoint
build/test handle đã terminal; không có QEMU mới đang chạy.

Đã lập [QEMU fallback plan](docs/development/ota-post-confirm-fallback-qemu-plan.md)
11 boot: prefix A0→B1→A2/cold confirmations, ba intentional failed startup A2
để U-Boot tự tiêu thụ attempts, B1 recovery/cold health rồi signed A3 install
và actual boot. Tiếp theo triển khai fixture/observer theo plan này trên RAM
256 MiB/hai WAN-LAN NIC. Chưa QEMU fallback/reader-first/COW/GC/storage-fault
pass; RL09/P0 giữ mở, chưa commit/push/CI mới. Tunnel, board/HIL để sau.
[Technical](docs/development/ota-install-generation-journal.md#native-observation-admission-và-reader-floor-v6).

## RL09 — fixture 11 boot và sửa clock bootstrap (03/12/2026)

Đã triển khai [QEMU fallback plan](docs/development/ota-post-confirm-fallback-qemu-plan.md)
theo ủy quyền tự động: marker v2/schedule readonly, ba startup fault không có
health/NOR effect, signed install A3 và observer raw ext4/NOR. Scenario v1 giữ
nguyên. Python regression **25/25**, shell init kiểm cú pháp đạt. Bảy native
helper giữ hash checkpoint trước; chưa chạy lại full matrix.

R1 dừng trước boot do verifier chưa chấp nhận exact erased NOR. R2 dùng lại
preparation đã chứng minh chưa boot; QEMU vào A0/256 MiB/hai NIC, file updater
đạt probation rồi thoát 4 trong install action. Không có successful A0 hoặc
fallback pass. R2 elapsed 90,067 s; manifest 76 input
`efeb95fe4bfcdcde41c1ea03df204c38ec34a68fbf32bd25e184635a7115c7c6`.
Mọi process R1/R2 đã terminal và không còn VM của chúng trước R3.

Scope bổ sung clock đã lập trong plan trước source: private helper retry tối
đa bốn bracket quá 2 ms; không tăng ngưỡng/suspend/deadline, không dùng sample
cũ; lỗi syscall/timestamp/regression vẫn fail closed. **34/34 C++ mỗi Debug và
ASan/UBSan**, gồm bảy clock regression; **2/2 process mỗi build** đạt. ARM64
updater build và no-pending đạt. Evidence `build/evidence/ota-post-confirm-fallback/clock/`.

R3 dùng package/disk sạch, chỉ đổi application updater; giữ helper hash và
archive riêng. Manifest 78 input
`d935564d477013855d2c3ee9b469df74a67d10883f534ce212c2b58521469536`.
**Hai boot đầu qua raw audit**: A0 signed install/activate B1, B1 native health
và last-good. Cold B1 tiếp theo đã có scoped confirmation, đang install A2;
runner/VM được xác nhận còn sống. Chuỗi 11 boot chưa hoàn tất, chưa QEMU
fallback pass, chưa đóng RL09/P0. Theo dõi `qemu-r3/run.log`/terminal status,
không restart chỉ từ observation timeout. Tiếp theo nghiệm thu toàn chuỗi và
raw audit, sửa lỗi phát hiện nếu có.
Không commit/push/CI mới; reader-first/COW/GC/storage fault còn gate riêng,
tunnel/board/HIL để sau. [Technical](docs/development/ota-install-generation-journal.md#fixture-fallback-11-boot-và-clock-bootstrap).

## RL09 — R3 terminal và monitor source health (03/12/2026)

R3 terminal fail sau 826,284 s, không còn VM/runner R3. Hai boot đầu đã raw
audit; cold B1 native confirm/last-good g1 rev2 xong, install A2 mới có intent/
disarm, chưa receipt/activation. Freeze 79 artifact/13 disk hash và 78 source
archive ở `build/evidence/ota-post-confirm-fallback/qemu-r3/`; source manifest
`d935564d477013855d2c3ee9b469df74a67d10883f534ce212c2b58521469536`.

Private-copy ext4 replay xác nhận ba service ready/restarts=0, Manager/Runtime
healthy, Connector `time_ready=false`; Manager time valid. Chưa kết luận lỗi
RPC/clock sâu hơn. Plan bổ sung trước source theo ủy quyền tự động: bounded
post-confirm monitor, cùng native-confirmed PID/restart, outage tối đa 6 giây,
deadline không trượt, phải phục hồi trước action/boot completion, tối đa 16
incident. Giữ native health/admission/window/reader gates và producer nguyên.

Python **33/33**, tám ca mới cho recovery/deadline/quota/PID/exit; ba Python
syntax và init shell đạt. C++/schema/flags/dependency không đổi; reuse Debug/
ASan/ARM, không full matrix/build lại. Bổ sung bounded health/action diagnostic.
R3 staged duplicates đã dọn sau freeze: 1.689.653.248 byte WSL thu hồi, 71
top-level file giữ hash/size. Actual negative images/NOR/journal/log vẫn còn.

R4 đã khởi chạy prepare fresh disk, dùng package/bảy helper R3 nguyên hash.
Tiếp tục 11 boot trên RAM256 MiB/hai WAN-LAN NIC; chưa fallback pass, RL09/P0
giữ mở. Không commit/push/CI mới; tunnel/board/HIL và các gate reader-first/
COW/GC/storage fault còn riêng.
[Technical](docs/development/ota-install-generation-journal.md#r3-partial-install-và-quan-sát-health-sau-confirmation).

## RL09 — chuẩn bị old-reader artifact trong lúc R4 chạy (03/12/2026)

R4 actual A0/B1/cold B1 đã qua raw audit (**3/11 boot**), signed install và
activate A2 xong; đang chạy A2 trial. Runner/VM được kiểm còn sống.
Cold B1 lần này không có health wait/recovered event, nên chưa dùng nó để
kết luận nguyên nhân time fault R3 đã được khắc phục hoặc recovery path đã
được kiểm trên QEMU; tám deterministic monitor regression vẫn ghi riêng.
Không đổi frozen harness/binary/source cohort. Đã lập
[reader-first rollout plan](docs/development/ota-reader-first-rollout-plan.md)
từ current note parser/floor: cần bridge baseline/extension và actual peer
gate cho writer mới, source fallback vẫn phải confirm được. Chưa code bridge.

Pin readonly R7 image/actual ARM64 Owner v5 tám format, đối chiếu original
inputs helper hash/size; image không đổi. Owner 21.147.232 byte SHA
`cf6d6530e9149e8c54d661ba21a5e809560dce11621cd9c8e41f3c2c074a0901`.
Evidence `build/evidence/ota-post-confirm-fallback/reader-first-old/`.
Measurement lần đầu đúng thiết kế từ chối thiếu execute bit; đã xác minh byte
gốc rồi đặt owner read/execute để đo. Không thực thi old ELF, không coi static
measurement là rollout pass. R4 vẫn chưa đủ 11 boot, RL09/P0 giữ mở; không
commit/push/CI hoặc test C++ mới cho phần chuẩn bị này.

## Maintenance — dọn ổ C theo yêu cầu người dùng (03/12/2026)

Windows C chỉ còn 0,99 GiB. Đã dọn đúng 16 old roots (generation-v5 R1–R6,
signer riêng, ba debug clone, root-slot-reader R3), giữ frozen evidence trên
D, source, bốn incremental build, current R4, positive R7/old-reader và các
dependency/package đang dùng. Thu hồi **14,60 GiB allocated WSL**; archive 397
public JSON/log, checksum disk và protected-input hash trước/sau khớp tại
`build/evidence/wsl-cleanup-2026-12-03/`. Không build/CTest/commit/push.

TRIM ext4 xong nhưng C vẫn khoảng 0,95–0,99 GiB, VHDX 58.684.604.416 byte.
Get-VHD thiếu quyền Administrator. R4 đã tự terminal fail sau 1978,113 s,
không còn VM; trước terminate Ubuntu đã freeze 293 artifact/13 disk hash/79
source tại `qemu-r4/checkpoint.json`. Tám boot đã audit (năm tốt/ba fault);
boot B1 fallback có observation nhưng chưa hoàn tất native health. Live probe
chỉ chẩn đoán: time_ready true, archive_ready false; chưa có quiescent audit
để kết luận nguyên nhân. Log cuối có pending intent thiếu health plan; cần
kiểm tiếp preparation/window và archive, không coi fallback pass.

Ubuntu đã sync và dừng để compact. UAC trả `operation was canceled by the
user`, helper chưa chạy; không nâng quyền lại. **Chờ người dùng chạy script
compact trong PowerShell Administrator; không tự bật WSL trong lúc chờ.**
Script/result ở `build/evidence/wsl-cleanup-2026-12-03/compact-ubuntu.ps1` và
`compact-status.json` khi chạy. Sau complete phải đo C, restart/verify ext4,
caches và journal/NOR hashes, rồi mới tiếp tục OTA. Qua ba lượt liên tiếp,
compact vẫn chưa chạy, C còn 0,97 GiB; không có helper sống để tiếp tục poll.
Đặt goal `blocked` vì cần người dùng chạy bước Administrator đã chuẩn bị;
không tự bật WSL hoặc thử lại UAC sau cancellation. Không commit/push/CI mới;
RL09/P0 vẫn mở, có thể tiếp tục sau khi người dùng hoàn tất compact.
[Chi tiết](docs/operations/wsl-disk-cleanup-2026-12-03.md).

## Maintenance — compact xong và xác minh dữ liệu (03/12/2026)

Người dùng báo đã chạy script Administrator; đã kiểm actual status complete.
VHDX từ 58.684.604.416 xuống 45.396.000.768 byte, thu hồi **12,38 GiB Windows**.
Ổ C còn **13,34 GiB**, D 67,28 GiB. Ubuntu khởi động lại, ext4 rw, **21 hash**
đúng trước compact: bốn CMake cache, inputs/package, 13 image/NOR/journal R4
và old-reader image R7. Evidence
`build/evidence/wsl-cleanup-2026-12-03/post-compact-verification.json`.

Điểm chặn Administrator/dung lượng đã được gỡ; không còn yêu cầu giữ Ubuntu
dừng. Không build/CTest lại cho cleanup. Tiếp tục read-only audit R4: private
copy ext4, raw pending health intent/plan và SQLite archive quota; chưa kết
luận root cause hoặc sửa product source. Lượt đầu inspector dùng sai tên DB
đã fail, bản sao tạm đã cleanup; sửa diagnostic theo path cấu hình thật
`/state/gateway/deployment/archive/evn.db`, giữ kết quả lỗi gốc, chạy lại audit.
RL09/P0 chưa đóng; không commit/push/CI mới.

Audit R4 lần hai đã đạt: private-copy ext4 + actual configured
`deployment/archive/evn.db`/WAL, original journal hash không đổi. Pending
health intent a1a734... chưa plan/receipt; actual NOR đúng before, không đúng
after. Request window còn 527 ms (issued30996/deadline31523); chưa kết luận
nguyên nhân prepare. SQLite quick_check ok, 26/128 page, **1024/1024 sample**,
cursor0/expired0. Archive quota đầy ở cuối lượt; không suy là lỗi DB hoặc
nguyên nhân ban đầu. Bản sao disk/DB riêng đã xóa, chỉ giữ raw journal records
và metadata an toàn. Technical ghi hướng tái hiện component trước sửa source,
không tăng deadline/quota hoặc regrant old operation để ép pass.

## RL09 — host probe và tối ưu same-call history (03/12/2026)

Theo ủy quyền tự động và `ota-r4-health-plan-repro-plan.md`, đã tái hiện
prepare_native từ 35 raw record R4 trên bản sao lease riêng; plan đúng byte,
original NOR/source không đổi. Bỏ lượt scan history trùng trong cùng call,
thêm bounded in-memory timing diagnostic cho native Owner sau return/unwind.
Không đổi wire/reader note, original deadline, health/quota hoặc regrant.

CP0 Debug incremental đạt 197/197 source/journal và Owner process contract
1/1 (bốn Python case). Probe sau sửa vẫn đúng plan, tổng host 107,523 ms so
baseline 108,734 ms; không nhận là benchmark hoặc QEMU timing. ASan/UBSan đạt
cùng 197/197 và contract 1/1, ARM Owner incremental đạt/no-pending; evidence
`build/evidence/ota-post-confirm-fallback/r4-timing/checkpoint.json`.
Technical cập nhật `docs/development/ota-install-generation-journal.md`.
Không commit/push/CI mới, RL09/P0 mở. Sau component checkpoint, kiểm helper
closure thực sự pending rồi chọn fresh QEMU cohort, giữ frozen R4 negative.
R5 đã khởi chạy trên fresh file images/keys riêng, nguyên package R3, RAM
256 MiB/hai NIC; đang chuẩn bị/chạy, chưa có kết quả chuỗi 11 boot. Giữ
frozen 79 source inputs, measured helper closure và negative R4; không đổi
archive workload hoặc nới grant window. Ổ C còn 13,06 GiB trước cohort mới.
R5 đo Owner ARM SHA `63e912960cdaa8ef80643b0f24dc90882e1d33c6712540c31a2b73c2d1ad7855`,
six helper còn lại nguyên hash; source 79 input manifest
`7da65995eb83f1d0bfae3bb427e4c375b019b4eb746cc866994f7e3f0ee2c72b`.
Live diagnostic cuối đang cài slot đầu; chưa có raw-audited boot/report.
Trong lúc chờ chỉ bổ sung thiết kế COW về stale ConfigVersion/lease sau fork
và reset xuyên retained branches. Chưa code converter/barrier hoặc kiểm thử
chúng; cần giữ old-reader gate và single persistent owner.
Lượt tiếp tục đã xác minh handle 1935 và QEMU R5 còn sống: A0/B1 (index0/1)
qua raw audit. Cold B1 đã native health commit và đang install A2, chưa có
boot-complete/audit index2. Timing B1/cold B1 có receipt durable ở 346.179 và
384.475 µs, window 942/1000 ms. Trace chạm cap 16 và `truncated=true`, nên
không dùng mốc receipt làm tổng latency hoặc bằng chứng fallback đã pass.
Lượt này chỉ read-only review source, thiết kế reader-first/COW, diagnostic
observer và session; không sửa product source hoặc rebuild/test lại.
Ngay cuối checkpoint, index2 cold B1 đã install/activate A2 và qua raw audit;
R5 đạt ba boot đầu, còn chạy A2 và phần fault/fallback. Đây không là kết quả
11 boot hoặc bằng chứng đã sửa nguyên nhân R4.

## RL09 — R5 âm tính, sửa boot order fallback (03/12/2026)

R5 đã raw-audit index0–7 (năm boot khỏe, ba startup fault); cold A2 có recovery
đọc receipt, không regrant. Fallback B1 đã tạo observation nhưng prepare_health
unwind trước plan durable. Đã đối chiếu exact launcher/child rồi dừng sớm có
kiểm soát; exit -2/1.738,667 s, không natural-timeout hoặc pass. Freeze 293
artifact/13 disk hash/79source; checkpoint `qemu-r5/checkpoint.json` và
`controlled-stop.json`. Private quiescent audit: chưa plan/receipt, NOR đúng
before, source image giữ nguyên; DB quick_check ok, cuối lượt 1024/1024 sample.

Root cause đã đối chiếu raw after hash của **cả R4/R5**: fw_setenv giữ A B.
Legacy healthy_boot_state giữ order, strict stamp cho running B đòi B A.
Probe trước chỉ kiểm journal với after stamp tự giả định B A; đính chính:
không phải đã kiểm native proposal đúng hoặc chứng minh tối ưu scan sửa R4.
Không điều chỉnh deadline/quota theo giả thuyết timing trước đó.

Theo scope bổ sung trong `ota-r4-health-plan-repro-plan.md`, đã nối policy từ
native current-boot fallback observation qua Owner/guard/native expectation:
chỉ promote current nếu peer đã exhausted=0, giữ default preserve và mọi
counter/variable khác. Unit nối helper→sector bytes→strict stamp cho cả A/B,
chặn peer còn bootable/policy lạ. Timing thêm total/entry time ngoài cap16.
Technical `ota-install-generation-journal.md` cập nhật cùng source.

CP1 Debug incremental đạt **198 source/journal + 11 scope**, ba contract
Owner/limited-reader/effect đạt. ASan/UBSan đạt cùng 209 C++ case và ba contract;
ARM helper group build/no-pending đạt. Checkpoint `order-fix/checkpoint.json`,
chưa nhận QEMU pass. Dọn 20 staging dir tạo lại được của R4/R5, thu hồi 3.379.363.840 byte
trong ext4; 89 file cấp cao mỗi cohort nguyên hash. Không compact hoặc suy
Windows đã tăng chừng đó; C đo ~10,40 GiB. Evidence `order-fix/`.
Chưa commit/push/CI, RL09/P0 mở. Sau CP1 đạt chạy fresh R6 đủ 11 boot, RAM
256 MiB/hai WAN-LAN NIC, nguyên package R3; không resume/regrant old intent.
R6 đã live (unified handle99814, launcher287/child389), package_ready và đúng
256MiB/hai NIC; chưa có terminal report. Source79 manifest
`414e007014069d33da47a3e7f975c5dbc375fb2cae14643abb3deea7bf72223a`,
Owner SHA `91ecb76efeb78098133936e82841860de5bf2f8f5abaa5e64418356cf0ebd1fa`,
sáu helper còn lại nguyên hash. C đo 10,26 GiB sau chuẩn bị. Theo dõi chính
handle đang sống, không restart vì snapshot chậm; freeze/audit ở terminal.

## RL09 — R6 thiếu window và admission full budget (03/12/2026)

R6 natural exit1/1211,511s, tám boot raw-audit. Đã freeze293artifact/13diskhash/
source79 trước sửa source. Private audit: có durable plan, chưa receipt, NOR
đúng before. Proposal hash B A khớp chính xác, nên order fix đã qua native
hook; lỗi mới là Main clip request còn438ms, Root nhận437ms và plan durable
sau457,420ms. DB ok/897sample chưa quota. Không resume old R6 operation.

Theo `ota-full-confirm-window-plan.md` đã thêm C++ option defaultfalse,
native CLI exact flag và Root generation opt-in: thiếu toàn budget thì chờ
proof mới trước dispatch, giữ cùng intent/probation. Không tăng1000ms hoặc
gia hạn original request; pending/receipt không regrant. Public struct ABI
đổi nên đã rebuild/link consumer cùng release; wire/record/schema không đổi.
Technical `ota-confirmation-full-window.md` và generation journal đồng bộ.

Debug+ASan đạt38owner/clock và4contract groups mỗi variant. Reuse gate phát
hiện đúng hai consumer cần link lại, nên kiểm mới198source+11scope: **247case
mỗi variant**. ARM all application/helper group/no-pending đạt. Không full
matrix/TSan. Evidence `full-window/checkpoint.json`. Package mới337387.../updater
78c203... đã validate, các application/closure khác và packageR3 nguyên byte.
Prep đầu sai giả định boot.files chứa updater đã sửa theo schema; chưa có
manifest/signature/job publish ở attempt lỗi, chỉ resume prepublication stage
sau kiểm hash. Dọn10stagingdir R6 thu hồi1.689.690.112byte ext4,89topfile nguyên
hash; không compact hoặc tính thành Windows reclaim.

R7 live unifiedhandle**20963**, launcher293/child394; đúng256MiB/hai WAN-LAN
NIC, fresh images và package mới, chưa terminalreport. Source manifest
`69dbe628f3e8df4d75aeb8affdc623b61a4b7bd2aab7288f2234b6fa7e118a34`,
OwnerSHA `f17cc37a3fc71f2460d435dba8da0eecbeae08565ad2508db55f3c4bc764d61c`.
C đo8,57GiB sauprepare. Không sửa frozen source; pollhandle đang sống, freeze
bằng collect_qemu.py7 ở terminal. Chưa commit/push/CI, RL09/P0 mở; sau gate
fallback còn reader-first/COW/retention/reservation, chưa nghiệm thu board.
Source R7 thực tế82 input. Live verify cuối: index0A0/index1B1 có completed
audit.json; cold B1 đã native receipt và đang install A2, chưa audit index2.
Hai confirmation nhận đủ1000ms budget, Root vào còn999/978ms; total380,410/
445,090ms, không unwind. Đây là partial evidence, chưa phải fallback pass.

## RL09 — budget archive cho fallback 11 boot (03/12/2026)

R7 đã natural exit1/1492,210s. Native fallback/cold source đều commit với
full1000ms, nhưng cold source chạm quota1024record, Connector archive_ready
false quá6s trước install A3 xong. Freeze337artifact/13diskhash/source82;
private quiescent audit DB ok,26/128page,cursor0,không pending health. Không
nhận R7 là11boot pass; không reset health fault hoặc đổi production quota.

Scope tự động `ota-fallback-archive-budget-plan.md`: exact v2 fixture dùng
4096record, native readonly scope và rate200ms/flush100ms/page128/retention
10ngày kiểm trước apply; legacy generation/recovery1024,ordinary512. Test
real SQLite4096record đạt88page/360448byte, record4097 quota cả trước/sauACK
và reopen; retention thu hồi đúng một, sequence/cursor tồn tại qua reopen.
Debug+ASan mỗi18/18, Python35/35; Debug narrowing đầu đã sửa size_t và chạy
lại cả hai variant trên source cuối. Technical generation/full-window đồng bộ;
evidence `archive-budget/checkpoint.json`, không full matrix/TSan.

Production nguồn và dependency không đổi, giữ kết quả247C++/4contracts mỗi
variant theo checksum. ARM application/helper group dry-run no-work; cả bảy
helper giữ hashR7, package vẫn337387.../updater78c203.... Dọn đúng10stagingdir
R7, trả1.689.591.808byte ext4,89topfile nguyên hash; không compact hoặc suy
Windows reclaim. ỔC sau chuẩn bịR8 đo7,04GiB, trước đó21protected hash đều khớp.

Fresh R8 đã live unifiedhandle94393, launcher378/child382; quan sát QEMU1202
RAM256/hai WAN-LAN NIC, chưa có completed raw audit ở thời điểm ghi.
Source83 manifest87315c77b4a610629beeb351a2e43e9508aa78b4e20584236e42ad797cf0baf2.
Không sửa frozen source hoặc restart vì chưa có output; tiếp tục poll exact
handle/actual QEMU. Terminal mới freeze bằng collect_qemu.py8, audit DB cuối.
Chưa commit/push/CI; RL09/P0 còn reader-first/COW/GC/reservation và board gate.

Lượt tiếp tục kiểm handle94393 còn sống, QEMU1202 đã hoàn tất index0/install
B1. Index1/native B1 cũng raw-audit xong, confirmation370,263ms/window1000ms,
Root vào còn977ms, không unwind; actual QEMU1324 đang cold B1/index2. Chưa
audit index2 hoặc kết quả11boot. Đã chuẩn bị `qemu-r8/audit_archive.py`, syntax
đạt; script chỉ chạy sau terminal+frozen pass, dùng disposable journal/DB copy,
kiểm quota/page/lineage và mọi original image hash. Chưa công bố audit DB cuối.

Read-only review frozen source O/v5 chỉ ra strict stamp trước matches_boot
có thể chặn source fallback khi BOOT_ORDER còn candidate-first. Đã bổ sung
gate actual O executable/recovery trước codec bridge trong reader-first plan;
đây là inference chưa là actual O test. Không sửa source83 đang đo ởR8 hoặc
gọi note compatibility là recovery pass.

## RL09 — R8 đạt CP2, đủ chuỗi11boot (03/12/2026)

Unified94393 natural exit0 sau1872,426s, không còn QEMU sống củaR8. Đủ
11raw audit/3signed install/7native confirmation/3startup fault có khai báo;
actual fallback B1/cold source/installA3/confirmg3r1 đều đạt. Cùng packageR7/
bảy helper byte nguyên, source83 manifest87315c77...; ZIPf6ce358f.... Collector
41930 exit0, freeze452publicartifact/13diskhash; không sửa frozen source.

Terminal archive audit trên disposable journalcopy fsck0, DBquick_checkok,
1342/4096record/32/128page/131072byte, cursor0/expired0 và archive branch giữ
nguyên. 13originalimage/NOR/journal nguyên hash; privatecopies đã xóa. Còn
2754record/96page; không test history replay ACK trongcohort này. Sampled
MemAvailable min126912KiB, processPSS max82125KiB, không phải true peak.
Service-health incident0. A3 có **một transport recovery**, cùng completion sau
window: sameoperation05f18502dd73e47f69d77bb5b08c406b, updater208→239,
physical_dispatches_this_process0/physical_regrantfalse; host raw-audit receipt/
plan/lastgoodg3r1. Không tính là deliberate lostreply test. Trace A3 total
1065,532ms, receipt+994,602ms/cap16; originaleffectwindow1000ms không đổi.

Technical checkpoint mới `ota-post-confirm-fallback-qemu-checkpoint.md` cùng
generation/full-window/archive-budget/reader-first plans đã đồng bộ. Kiểm chỉ
Markdown/link/diff sau QEMU, không rerun native matrix. C còn7,02GiB. RL09/P0
vẫn mở: actualoldreader/recovery, reader-first, COW/GC/highwater/reservation,
deliberatefault và board/HIL còn riêng; chưa commit/push/CI scope mới.

`qemu-r8/transport-audit.json` đã chạy đạt bằng raw frozen records, so cả hai
Owner-start/admission và một current-boot intent. Auditor đầu dùng field không
có trong health_resume đã sửa đúng schema; không đổi cohort. Đã đọc source O
main(): --reader-support chỉ in self support, không parse candidate. Bước kế
phải chạy actual O --serve/native paired context; không tính query self note
là đã đọc R/W hoặc đã phục hồi old source. Reader-first plan đã ghi gate này.

## RL09 — legacy recovery bootstrap CP0 (03/12/2026)

Theo ủy quyền tự động, đã trình `ota-legacy-recovery-spike-plan.md` trước code.
Inventory read-only xác nhận old v5/R7 còn A0/B1/A2/payload/journal/boot/kernel;
actual O --reader-support chỉ self text, không parse peer. Root cũ chưa được
execute; không thay old helper/image hoặc Root admission để lấy pass.

Đã thêm host bootstrap newc/gzip với cap/path/mode/atomic no-replace và boot
script overlay riêng,7/7unit đọc độc lập bằng libarchive.so.13. Self-review
chặn console subtree + directory-derived entry cap rồi rerun source cuối.
Generation/health policy35/35 đạt. CMake thêm Python contract; target help
reconfigure và CTest1/1 đạt, không compile C++/ARM hoặc full matrix. Evidence
`build/evidence/ota-legacy-recovery/bootstrap/checkpoint.json` và logs.

Technical bootstrap cùng reader-first/spike plan đã đồng bộ; CP0 chưa là
old recovery hoặc actual candidate parse pass. Bước tiếp theo initrd guest
wrapper + scoped harness + two fresh pre/post-confirm cohorts, giữ RAM256MiB/
hai WAN-LAN NIC. R8/originalv5 evidence giữ nguyên; chưa commit/push/CI.
RL09/P0 vẫn mở, không dừng mục tiêu tự động.

## RL09 — legacy native harness CP1 và hai cohort (03/12/2026)

Đã nối keyword-only callback/opt-in legacy QEMU, readonly initramfs/harness,
actual old Owner CF...0901 không rebuild; original A0/B1/A2/payload/ABI giữ.
Scenario sửa theo activation thực: trước confirm chỉ1trial attempt, sau
native confirm mới3attempt. RTC lab dùng original public certificate validity,
không bỏ signature/expiry check. State/fault metadata ngoài Root journal,
source không fallback sang file health hoặc parser mới thay O.

12unit bootstrap/selector/closure đạt, generation policy35/35; CTest bootstrap
và default gateway-image-startup2/2 đạt, shell syntax đạt. Không compile C++/
ARM hoặc full matrix. Technical/spike plan đã cập nhật cùng source.

Pre-R1 boot kernel/old root nhưng thiếu nb03_iec104_master ởtests/qemu nên
terminal1 trước Owner; frozen8artifact/5owned diskhash, originalinputs đúng
hash. Manifest R1 thiếu common driver, supplement đo postterminal và ghi
rõ giới hạn. Đã sửa AST transitive closureintegration/qemu, giữ directory,
reject ambiguous/outside, bỏ old-test-module fallback; driver pin explicit.
Không resumerun R1. Cleanup10stagingdir R8 sau13diskhash pass, thu hồi
1.689.595.904byte ext4,97topfile nguyên hash; không compact/Windows reclaim.

Fresh pre-R2 **live handle31283**, QEMU446/startticks37211 tại lần quan sát:
rawaudit index0/1 (signedB1/fault); sourceA0 bootUUID
a4b5f5a9-76f2-45a6-bfc5-9a11d47501e0, A1/B0/orderB A. Actual O đã chạy,
native paired reader gate compatible/entries7 và Main214 start. Chưa
confirmation/report, không suy recovery supported/unsupported từ wait.
Observer `pre-r1/observe.py 2`; không sửa source frozen khi cohort sống.

Fresh post-R1 **live handle9262** chạy độc lập trên own disk/NOR/journal,
cùng closure source/actual O, RAM256MiB/haiNIC mỗiVM. Observer
`pre-r1/observe.py 1 post`. Trước prepare C6,29GiB, WSL available6389MiB,
swap0; đủ haiVM nhỏ, không shared writable disks. Poll exact handles,
terminal mới freeze/audit; generic parser/clock failure không tính old recovery
unsupported. Chưa commit/push/CI, RL09/P0 vẫn mở.

Lần poll cuối cùng xác minh cả handle31283/9262 còn sống: pre QEMU446 CPU
643,66s/sourceA0,2completed audit và chưa confirmation/report; post QEMU540
startticks85023/CPU175,28s đang signed install B1, chưa completed audit/report.
Không suy backend phase hoặc root cause từ việc serial chưa đổi. Nguồn của
cả hai cohort frozen; chỉ cập nhật docs/observer, không sửa code khi đang đo.

## Mẫu cập nhật ở checkpoint sau


Ghi ngày, mục tiêu/scope đã duyệt, file/component thay đổi, checkpoint CP0–CP3, source commit/hash, lệnh và kết quả test thực tế, technical docs/evidence, commit/CI, phần còn mở và bước tiếp theo. Giữ bảng lịch sử gọn, đưa chi tiết vào report riêng; không ghi secret/token hoặc raw log chứa thông tin nhạy cảm.
