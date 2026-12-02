# U3D5B/C — boot image đã cài và nối full gateway

Ngày02/12/2026, tự duyệt trong quyền P0 active. Nhóm B activation/confirm/fallback
đã đạt [checkpoint](ota-installed-boot-trial-checkpoint.md) sau phục hồi môi trường/
audit [U3D5A](ota-signed-install-checkpoint.md). V3 actual crash/reply-loss và nhóm C
full gateway/admission/config-data còn mở. Không lặp lại matrix A chỉ để chốt
provenance nếu source/artifact/disk integrity không đổi.

## Nhóm B: actual boot của image vừa cài

### Chi tiết triển khai trước source (02/12/2026)

Điều kiện A/audit/dung lượng đã đạt sau maintenance. Gom một nhóm trước build:
extract RAUC Instance/helpers từ rauc_effect_lab.cpp sang private header dùng chung;
typed Effect primary-A/trial-B/confirm-B, giữ default A. Thêm journal v3 chỉ cho hai
action B mới, reader tiếp tục nhận v2 với đúng action cũ; không auto migrate hoặc
nhận version/action lệch. Common writer thêm B counter1 cho trial/B counter3 cho
confirm, không mở generic transaction. Mark-only launcher thêm fixed confirm role.

New trial coordinator đọc protected install receipt qua strict v1 parser và actual
O_DIRECT slot hashes; không nhận caller policy/grant JSON. A activation kiểm thêm
readonly policy hash, B probation kiểm native slot/boot/root2s và receipt lineage.
Đây là LAB probation riêng, chưa full-app health. Fresh operation/window trước
actual RAUC Mark, giữ expired/foreign-SID/duplicate denials và original pidfd gate.
Cold boot chỉ kiểm historical receipts, không dùng chúng cấp grant mới.

Signed runner thêm explicit trial mode confirm/fallback và helpers, candidate B có
init boot riêng trước khi ký; không thay image sau install. First A install/activate,
B chưa confirm phải tự hết counter và fallback A; positive confirm B rồi cold B
không write lại. Host giữ riêng selection/counter/boot IDs/hash/NOR proof. Kiểm
lease FD8 của trusted installer từ actual /proc sau exec trước install. Nhóm file:
tests/lab common Instance/install support/trial coordinator/strict parsers/launcher,
unit/process regressions/CMake, tools/qemu signed runner và init, technical/evidence.
Giữ default A không trial, ARM256MiB/two NIC, bounded run/retention như maintenance.
CP0/CP1 một nhóm native/direct/ARM; QEMU hai scenario/cold boot khi build đạt, chưa
full Debug/ASan/TSan của toàn project. Nhóm C/full admission vẫn theo scope bên dưới.

1. Candidate B có init riêng cho trial, khác init installer A; phải boot từ image
   đã được actual RAUC cài/readback, không tráo host disk sau receipt. Dùng cùng
   kernel ABI/layout/root serial/profile đã pin; bảo toàn A và persistent journal.
2. Sau install, Root dừng/reap trusted installer, kiểm owner lease thật còn được
   service giữ, readback/hash/boot context/receipt. Tạo operation activation mới
   trước actual RAUC Mark, không gia hạn window install hoặc nhận cached bool.
   Mark-only instance lại UID riêng/cap0/NNP như U3D4B, không để SYS_ADMIN trong đường
   health/Mark. Callback/peer phải thuộc đúng operation/SID/pidfd.
3. Mở rộng typed private LAB batch sang primary B/tries budget đúng scope, giữ
   original5s/boot/full-sector preimage+postimage/tail/cancellation gate. Journal
   action mới phải có closed parser/version policy và regression; không silently
   đổi nghĩa record v2/evidence cũ hoặc thêm generic fw_env API.
4. Actual U-Boot phải chọn B và native kernel/root/image identity khớp receipt,
   source boot UUID mới. Hai nhánh file-only QEMU cách ly: probation không đạt thì
   không confirm, counter hết và bootloader tự fallback A; probation đạt thì scoped
   Mark/readback/receipt trước deadline rồi cold restart vẫn B. Không host setenv
   thay fallback/confirm, không reset counter chỉ vì process restart hoặc ACK.
5. Lost reply/owner crash giữa effect và receipt phải quiesce/reconcile readback,
   không write lại hoặc confirm boot mới bằng operation cũ. Thử late callback,
   changed boot/slot và canceled caller bằng gate hiện có; chưa gọi đây là
   mid-erase powercut-safe NOR hoặc full-app health khi chỉ chạy fixture.

## Nhóm C: cùng pipeline với full gateway

Gom full gateway packaging, signed installed-file catalog/actual four service ELFs,
Root bootstrap/real native boot publication, Manager primary+polling/time-policy,
Connector archive lineage, Supervisor health và updater admission. Trước source
ghi kế hoạch composition chi tiết từ packaging/current catalog API thật; không
bỏ required source/service hoặc cấp admission bằng LAB policy để làm pass.

Rootfs/data image size và ABI/ELF closure lấy từ package thực, không giả mọi stage
đều vừa64MiB; layout version/hash thay cùng protected mapping/manifest nếu cần.
Giữ RAM256MiB/max2 Ethernet WAN/LAN, tunnel/board để sau. Config vẫn file có owner;
fallback phải giữ software/hardware-profile/shared schema pair hợp lệ. Không copy
signing private key hoặc dùng metadata placeholder làm release thực đã cài.

Khi health và authority đã nối đầy đủ mới chạy nhóm CP2: một full Debug, Release
package/smoke, sanitizer boundary/lifetime subset theo thay đổi và QEMU256MiB hai
NIC install/trial/confirm/fallback/reboot. Đo updater/install+full-gateway RAM cùng
load, phân biệt sampled values/peak/reservation. C4C2 SIGCONT reliability phải xử
lý trong health composition, không bỏ scenario. Powercut/redundant NOR và board
HIL vẫn nghiệm thu riêng; không tự commit/push scope mới hoặc sửa user UI/AGENTS.

## Phạm vi dự kiến và đầu ra

tests/lab install/Mark coordinator/fixed-role launcher/private journal và direct
regressions; tools/qemu signed runner/staging/boot scripts; packaging/ota LAB
profiles khi layout đổi; native platform/update catalog composition đúng owner;
technical/checkpoint/SESSION/evidence. Không host block/mount/flash writes.

Đầu ra B là installed-image boot/controlled LAB confirmation và natural fallback;
đầu ra C mới là actual full gateway signed install/health/config-data composition.
Không lấy checkpoint riêng của B làm lý do đóng toàn bộ OTA/P0 hoặc ngừng mục tiêu.

## Gate nhóm C cần giải quyết trước integration source

Current LAB boot disk vẫn chứa shared Image, rootfs64MiB không đủ kernel+full app
package. Nhóm C phải chốt per-slot kernel/rootfs/module pairing và protected layout
version/actual device geometry; không cho signed candidate đổi kernel ABI trong
khi vẫn boot shared kernel cũ. Dùng package thực để chọn slot size, vẫn RAM256MiB.

Cold no-write ở B chỉ kiểm historical receipt, không là production stable-boot
policy. Nhóm C mỗi boot phải lấy fresh health/startup/config-data/installed proof
rồi cấp operation/window mới nếu xác nhận healthy; fallback A cũng cần như vậy.
Test nhiều reboot hơn trial counter để bắt việc healthy slot bị hết lượt vô cớ.
Không reuse grant/receipt của boot cũ hoặc reset chỉ vì process vừa start.

Nối actual native boot/layout facts vào protected Root catalog/typed updater
admission và four-service package, giữ unknown/install=false khi thiếu nguồn.
Kiểm grant tại boundary ghi image của RAUC và lifetime/lease/quiescence/recovery,
không suy kiểm trước D-Bus call là đủ cho first write. Gom actual v3 crash/reply-loss
và C4C2 SIGCONT regression trong luồng này, rồi CP2 native/ARM/QEMU/sanitizer theo
scope. Trước source C tiếp tục khảo sát API/packaging hiện tại và ghi kế hoạch file/
composition cụ thể; không thay bằng thêm readonly spike hoặc bỏ required source.
