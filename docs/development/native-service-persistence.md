# Bảo toàn dữ liệu service qua lần mở lại native

Kịch bản `gateway-persistent-services-process` thuộc kiểm tích hợp native của
RL09 trên Ubuntu VMware. Nó dùng các executable Manager, Runtime, Connector
và simulator đã có, cùng provisioning và Supervisor hiện tại. CP1 native đã
đạt ngày 06/12/2026; không thay runtime API, schema hoặc migration.

## Luồng và ownership

Lần chạy đầu tạo cấu hình qua Manager owner thật: primary config và polling
được save thành revision 2; Runtime nhận polling revision 2 và Connector trả
telemetry đúng profile qua IEC104. Connector phải ghi ít nhất bốn bản ghi vào
SQLite. TimeOwner nhận policy khác factory, lưu revision 2 ở `pending_restart`.
Client IEC104 nhận một hàng replay và ACK thật để cursor khác 0; không chỉ
kiểm giá trị mặc định. Supervisor dừng sạch cả ba service trước khi lấy
preimage. Fixture bật wiring maintenance bắt buộc của provisioning qua
tham số `reset=True` hiện có; kịch bản không gửi lệnh factory reset.

Lần chạy thứ hai dùng cùng ext4 nhưng các process owner và simulator mới.
TCP simulator giữ cùng endpoint logic; PTY bindings được tạo lại. Manager
phải mở lại primary/polling revision 2 và áp dụng time policy đã lưu, với
instance mới. Runtime phải nhận lại polling revision 2, Connector phục vụ
đúng telemetry. Toàn bộ file của primary store giữ byte/mode/UID/GID/inode;
SQLite giữ station identity/lineage, cursor/sequence không giảm và bốn hàng
đã ghi còn nguyên. Kiểm SQLite dùng connection chỉ đọc, đóng trước cleanup.

Credential và identity được provision dưới UID/GID riêng theo fixture hiện
có. Inventory giữ toàn bộ tên, byte, quyền và inode trong RAM; tối đa 128 file,
4 KiB mỗi credential, tổng preimage tối đa 8 MiB. Không ghi giá trị hay hash
từng credential vào JSON/log. Guard chạy trước reprovision và sau reopen;
ca âm đổi tên credential hoặc đổi mode phải bị từ chối, rồi khôi phục đúng
inode/quyền trước lần chạy tiếp theo. Chỉ thao tác trong fixture riêng sau
khi mọi owner đã dừng.

## Chạy và giới hạn bằng chứng

Build các target `sbk-edge-manager-config-lab`, `sbk-edge-runtime-service`,
`sbk-edge-ipc-lab`, `sbk-edge-connector`, `sbk-edge-dv01-rtu-lab`,
`sbk-edge-dv02-tcp-lab`. Kịch bản dùng transport LAB được opt-in trong cấu
hình Debug hiện tại. Chạy CTest trong namespace mount/network/PID riêng với
quyền root của môi trường test, ext4 riêng gắn tại `/tmp`, loopback được bật:

```sh
ctest --test-dir build/linux-debug -R '^gateway-persistent-services-process$' --no-tests=error --output-on-failure
```

CTest đặt timeout 120 giây; khi không có quyền provisioning, script trả 77.
Lượt nghiệm thu do agent chạy phải thực sự chạy đủ hai phase, không nhận skip
là pass. Test không đổi account database hay mạng host và cleanup toàn bộ
fixture khi kết thúc; giữ cache build và evidence của checkpoint.

## Checkpoint đã kiểm

### Nhánh crash đã kiểm native

`gateway-persistent-services-crash-process` dùng cùng fixture và thêm một
lượt service. Sau reopen revision 2, Manager lưu polling và time policy
revision 3 qua API thật. Runtime phải đọc polling 3; TimeOwner báo policy 3
đã lưu và chờ restart. Fixture lấy mốc commit/cursor qua IPC của Connector
trước crash; không mở database khi owner còn giữ khóa độc quyền. Sau khi
owner thoát, sao chép database cùng các sidecar SQLite hiện có vào fixture
oracle riêng (mỗi file tối đa 4 MiB, tổng 16 MiB). SQLite được phục hồi hot
journal trên bản sao; bản gốc để Connector tự phục hồi khi mở lại. Oracle
đòi hàng tại đúng sequence đã ACK cùng ba hàng trước đó còn tồn tại, rồi
giữ preimage này qua lần mở lại. Bản sao được dọn ngay sau khi đọc.

Supervisor bị dừng tạm để không respawn; ba owner được pin bằng pidfd rồi
nhận SIGKILL, sau đó Supervisor cũng bị SIGKILL. Kernel phải báo owner đã
thoát hoặc còn zombie không có FD trước khi mở lại; namespace riêng thu hồi
process còn lại khi kết thúc. Lần mở tiếp theo phải có instance/PID mới,
đọc polling 3, áp dụng time policy 3, giữ primary 2, credential và các row/
cursor đã đo trước crash. Credential preimage vẫn chỉ ở RAM. Không nhận
process crash là power-cut hay boot A/B.

CP1 source cuối đạt **2/2, không skip**: normal 11,8368 giây và crash
21,5131 giây. Nhánh crash mở ba lượt service; ba owner cùng Supervisor bị
SIGKILL sau các ACK save. Lượt sau đọc polling/time policy 3, primary 2 và
22 file credential/identity giữ nguyên. Mốc Connector báo đã commit trước
crash là sequence 23/cursor 3; oracle và owner mở lại giữ bốn row tương ứng,
cursor sau cùng 4. Preflight xác minh mười source với working tree trước
khi chạy; sáu executable có SHA riêng. Fixture và bản sao oracle đã dọn.
[Evidence](../../build/evidence/native-service-crash-persistence/report.json)
gồm XML/log từng attempt, input/source và artifact manifest.

Lượt đầu nhánh crash thử đọc SQLite trực tiếp khi owner còn giữ exclusive
lock và bị từ chối; đã sửa oracle theo ownership hiện có. Report IPC chỉ
publish state sau `store.append`/commit thành công, nên dùng nó làm mốc
durable trước SIGKILL; phép đọc độc lập sau đó chạy trên bản sao có sidecar.
Không đổi SQLite locking, synchronous policy, runtime API hoặc schema. Bài
normal được kiểm lại cùng source do helper dùng chung. Không sanitizer,
full matrix, ARM hoặc QEMU mới.

### Lượt native trước khi thêm crash

CTest trước đạt **1/1, không skip**, 12,7973 giây. Cả hai lượt mở đủ các owner
thật, primary/polling/time policy đều revision 2; giữ nguyên bốn row SQLite,
cursor từ 2 lên 3 và 22 file credential/identity. Hai guard đổi tên/mode đều
từ chối đúng; toàn bộ fixture đã dọn. SHA của sáu executable và mười source
được lưu, gồm đối chiếu bốn file Windows CRLF với đúng nội dung LF đã chạy;
không thay line ending của workspace để khớp evidence.
[Báo cáo](../../build/evidence/native-service-persistence/report.json),
XML/log, `inputs.json` và `source-verification.json` lưu cùng thư mục.

Recipe build phải mount prefix dependency đã khóa tại `/var/tmp/qemu`,
vì CMake cache dùng `/var/tmp/qemu/native-gateway-deps/root`. Lượt đầu thiếu
mount bị chặn trước compile; đã nối lại prefix chỉ đọc, không đổi dependency
hoặc flags. Noble không có `ip`, nên bật loopback bằng công cụ host trong
network namespace riêng trước khi vào bwrap. Thiếu wiring maintenance ở
fixture bị Supervisor từ chối; đã sửa fixture theo contract hiện có.

Đây là mở lại các process native trên cùng filesystem, không phải reboot
Linux, cài OTA, chọn COW slot, signed boot, health confirmation qua NOR hoặc
rollback A/B. Nó bổ sung bằng chứng các service store thật ngoài regression
Manager branch; chưa đủ để đóng RL09 hoặc thay kết quả QEMU/board/HIL.

## Fixture dữ liệu pre-OTA cho signed QEMU

Runner có opt-in `pre_ota_service_data`. Guest khởi động signed source A, dùng
Manager đang được chọn để lưu polling và time, đợi Runtime báo đã áp dụng
polling, và lấy IEC104 rows/cursor đã được Connector ACK. Dừng các owner trước
khi đọc SQLite và snapshot manifest/dữ liệu. Cấu hình primary dùng version
đã commit của source để khớp điều kiện fork Manager. Host pin witness theo
boot/job/profile từ serial trước bước reserve và đưa pin vào payload chỉ đọc
của target, cold reopen và fallback. Các boot sau đọc đúng store đã mở, so
schema/document và archived rows, và kiểm credential/identity bằng inventory
commitment chỉ trong witness riêng. Report chỉ ghi kết quả và số lượng, không
ghi giá trị hoặc hash từng credential. Fixture hiện dùng IEC104 archive,
chưa có MQTT outbox để nghiệm thu.

CP1 Python đạt 19/19 ca trên Ubuntu VMware trong overlay riêng, sau khi thêm
ghi witness một lần và fsync cả file lẫn directory. Các test chặn witness
thiếu/sai, sai boot/job/slot/profile, cờ report tự khai, row thiếu và cursor
lùi. SQLite ở CP1 dùng dữ liệu fixture. Readback từ service qua signed boot
vẫn chờ lượt tích hợp. Cohort health r16 dùng payload trước thay đổi này.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-data-gate-fsync-20261207/cp1-evidence.tar).

R17 đã boot signed source A và dừng ở lần đọc IEC104 đầu, trước reserve và
trước khi ghi witness. Fixture mới dùng một deadline monotonic 8 giây cho GI,
mỗi kết nối tối đa 2 giây và có backoff giữa các mẫu. Chỉ chấp nhận common
address và IOA của profile EVN 2026 cùng mẫu 2,5 kW, quality 0. Hết deadline
dừng owner và giữ witness chưa tạo. CP1 payload mới đạt 23/23, gồm mẫu đầu
chưa sẵn sàng, sai point/value/quality, mất kết nối và hết hạn. Host fallback
nhận witness từ verified predecessor, bao gồm ca mode off ra report với
gate dữ liệu `false`. Signed readback trên cùng chuỗi A/B vẫn đang kiểm.
[Bằng chứng r17](../../build/evidence/rl09-vmware-r17-20261207/r17-evidence.tar),
[CP1 mới](../../build/evidence/rl09-vmware-fallback-witness-20261207/cp1-evidence.tar).
