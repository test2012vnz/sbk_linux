# C4D5 — checkpoint native installed catalog

Ngày02/12/2026. Theo [plan](ota-installed-catalog-plan.md) và
[technical](ota-installed-catalog.md), main updater đã đánh giá signed candidate,
signed current/fallback, exact four current executable files, protected startup
producer và actual storage/startup reader floors. **Native checkpoint đạt**; chưa
có whole target/layout/rootfs/boot/counter/image conformance hoặc install grant.

## Snapshot và phạm vi

Base commit7be91564e60e81596e955ad0841f7b60a1622ade, worktree chưa commit/push.
589 source/schema/fixture/dependency/toolchain inputs được freeze trong
[source manifest](../../build/evidence/ota-c4d5-installed-catalog/r7/source-inputs.json),
SHA256 `24be59453f8185535f5b59a86d20e6f9240a7dbe0bd27b3f1fd61ff509bf8123`.
[Verification](../../build/evidence/ota-c4d5-installed-catalog/r7/verification.json)
và [artifact checksums](../../build/evidence/ota-c4d5-installed-catalog/r7/artifacts.json)
ghi lệnh/kết quả, binary hashes/bytes, compiler/kernel/libc/native target. Source
được so lại sau job, không thay đổi; evidence không phải artifact release ký.

Root installed-trust bootstrap là authority độc lập FIFO/candidate, giữ immutable
configuration pins và kiểm mutation; source.current đọc publisher thật. Main giữ
one serial owner/one Manager client, chỉ heavy query khi idle/confirmed/rolled_back.
Three stages chỉ acquire proof có sẵn; không thêm install/download/cleanup vào
request. Current-file match có cả updater self; ABI/libc/memory checks chỉ basics,
không giả actual ISA/slot/layout từ policy hoặc manifest.

## Sửa lỗi và kiểm đúng contract

- Native staging: umask0177 tạo incoming0600 khiến UID21005 import unsafe2. Repro
  so với umask0077 xác nhận nguyên nhân. Normalize0700 qua owner FD đã kiểm trước
  tạo file, giữ process mask/caps0/NNP và existing index/quota.25 staging cases và
  actual gateway provisioning đã kiểm dưới UID updater.
- Supervisor:100ms vốn chỉ là cache interval; publish dirty-only làm publication
  già563ms/process607ms sau query738ms dù services healthy. Thêm monotonic100ms
  publication khi recorder enabled, giữ measured timestamps/health sequence và
  TTL500ms. Quiet-child và legacy-disabled loop tests kiểm nhịp độc lập; actual
  stopped publisher vẫn bị chặn trong gateway. Production status phải ở /run RAM,
  không đặt periodic file trên eMMC.
- Actual retained config inventory có reset v1 riêng reset-protocol. Model khai
  explicit readers/writers cho ba Manager owners; staged-artifact v1 cũng thuộc
  update.state, installed-trust v1 là startup requirement thứ7. Gate unknown khi
  thiếu declaration được giữ, không bỏ actual fact. Test hidden-format chuyển sang
  owner còn capacity; không nới trần8 formats.
- Fixture Root-private reader/dependency cache được provision bản sao readonly
  Root-owned cho UID21005; CA public0600/EUID updater, signer private root-only.
  Không chmod caches hoặc bỏ verifier checks. Native preflight bắt misplaced
  recovery field trước integration; failed attempts r1–r6 được giữ riêng.

## Kết quả đã chạy và kết quả dùng lại

| Nhóm | Kết quả | Evidence/input reuse |
| --- | --- | --- |
| Runtime system/publication/pinned config |19/19| r1, source/fixture liên quan giữ nguyên |
| Staging/umask |25/25| r2 + nonroot repro, implementation không đổi sau đó |
| Release files/pair |40/40| r7, relink current native library/đọc fixture mới |
| Source/bootstrap parsers |22/22| r7, fixture dependency đổi nên chạy lại |
| Storage readers |36/36| r7, có reset reader regression |
| Supervisor process/startup |2 CTests, không skip| r5, gồm6 Python process cases |
| Legacy updater |1 CTest| r1, no-bootstrap path không bị subsequent changes ảnh hưởng |
| Native signed gateway |1/1,104,653s test| r7,104,868s wall |
| Actual signed pair fault cases |12/12| r7,2,237s wall |

Tổng142 unit liên quan, không skip. Gateway
[report](../../build/evidence/ota-c4d5-installed-catalog/r7/native-gateway-report.json)
kiểm UID21005/groups[21001]/cap0/NNP, one shared Manager client/denials7, lost ACK
exit86 và restart không dispatch confirm lại. Startup file/fake FIFO/writable
publication/stopped publisher faults bị chặn; archive faults0/quota=false.

Actual main installed assessment đạt ready, four running files và startup receipts
khớp,7 startup requirements, shared-compatible/no storage issues, all basics true.
Busy trước confirm, malformed request/wrong candidate, same bytes khác running
inode và identical bootstrap replacement đều bị chặn; fresh assess sau restore đạt.
Target unknown/catalog_complete=false/persisted_startup_verified=false/
install_authority=false được kiểm nguyên. Signed MODEL payload không là rootfs;
signed-pair synthetic requirements không thay actual owner proof của main gateway.

## Tần suất build/test và giới hạn

Một initial grouped incremental Debug75,772s; khi lỗi phát sinh chỉ narrow build
staging10,551s, diagnostic42,737s, reader/main17,472s, reader fixture/relink8,159s.
Python-only corrections không C++ rebuild. Source/fixture thay đổi tới đâu thì
test lại nhóm đó; không dùng lại files/source tests khi golden fixture đổi. Không
clean/full Debug/Release/ASan/TSan/ARM/QEMU cho từng helper hoặc docs update.

Sampled native updater PSS13382KiB, không là board256MiB reservation. Không chạy
ASan/UBSan/TSan/Release/ARM/full Debug/QEMU/HIL/CI trong checkpoint này. Native
boot/file backend vẫn model; real inactive-slot/boot trial/rollback U3D chưa có.
C4C2 SIGCONT archive/IPC reliability vẫn mở, chưa chứng minh cùng nguyên nhân với
Supervisor publication gap nên không đóng bằng pass mới.

Tiếp theo: actual platform/rootfs/layout/boot/counter sources và reader conformance,
maintenance/pins/prepare rồi U3D install/trial/rollback. Gom CP2/CP3 cho sanitizer/
Release/ARM/QEMU256MiB tối đa hai Ethernet WAN/LAN khi flow nối đủ. Tunnel và board
thật để sau. Không tự commit/push source mới hoặc lấy native pass làm target pass.
