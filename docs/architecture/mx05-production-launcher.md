# MX05 lưu bền qua launcher production

Profile `--run-production-ports` giữ Runtime production và Manager Web.
Manifest có thể bổ sung `manager-config --mx05-config` để chạy riêng worker
cảnh báo đã lưu bền. Launcher chỉ chấp nhận đúng các binary đã cài. Nó chạy
Manager MX05 bằng UID/GID riêng, không có Linux capability, rồi đợi nguồn
đọc trạng thái cổng và IPC cảnh báo sẵn sàng trước khi mở Web. Web tiếp tục
phục vụ sau khi Manager MX05 thoát, dùng lỗi tạm thời hiện có nếu IPC đang
gián đoạn. Launcher khởi động lại Manager với cùng kho. Đường khởi động
`--run-production-wan`, quyền Root và điều kiện nhánh COW giữ nguyên.

## Cấu hình

- Bật CMake `SBK_EDGE_ENABLE_MX05_PRODUCTION`, `SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION`
  và `SBK_EDGE_ENABLE_MANAGER_WEB` trong build production với
  `BUILD_TESTING=OFF`. ARM64 dùng SDK R1, toolchain `horus-r1.cmake`,
  `SBK_EDGE_ENABLE_QEMU_ARM64` và `SBK_EDGE_HORUS_PL10_STAGE`. Cả hai dùng
  libmodbus 3.1.10 theo ABI đích từ `SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT`.
  Manifest mẫu thuộc component `ProductionService`.
  Profile hai service vẫn dùng schema 1 và không cần chỉnh cấu hình.
- File cấu hình Manager là JSON schema 1, do Root sở hữu, nhóm của
  Manager có quyền đọc (`0640`). Object `mx05` có `store` là đường tuyệt
  đối tới SQLite, `web_actors` ánh xạ tài khoản Web sang ID actor khác 0
  và duy nhất, và `telemetry` là cấu hình CURVE đọc EVN. `telemetry` có
  `endpoint_directory`, `secret_key_file`, `public_key_file` và
  `server_key_file`. Với Runtime polling production, dùng cùng socket
  query Runtime với Web và khóa client riêng có quyền `telemetry.evn.read`.
  Chế độ fixture đã có vẫn dùng socket EVN riêng và HTTPS loopback.
- Object Manager `ipc` có `endpoint_directory`, `secret_key_file` và
  `web_public_key_file`. `mx05` trong cấu hình Web là object client CURVE
  gồm bốn trường giống `telemetry`, trỏ tới endpoint Manager. Peer Web
  chỉ có quyền đọc cảnh báo và ACK. Các thư mục endpoint dùng `0750` với
  group riêng của owner và khóa dùng `0600` trong vault `0700`. Với nguồn
  EVN production, cấu hình Web có thể khai báo `lan.address` và
  `lan.interface`. HTTPS chỉ bind địa chỉ IPv4/interface đã xác minh, chứng
  chỉ phải khớp IP SAN, và POST ACK giữ kiểm Origin và quyền phiên cũ.
- Provisioner tạo thư mục dữ liệu `0700` cho UID/GID Manager trên volume
  ghi bền. Nên dùng `/var/lib/sbk-edge/production/manager-config/mx05`
  và để Manager tự tạo `alarms.db` cùng lock file `0600`. Store riêng với
  thư mục IPC và vault. Schema SQLite 1, lock, dung lượng và giao dịch
  dùng lại [contract MX05](mx05-ram-alarm-lab.md). Khởi động lỗi nếu store
  không mở được. Store đầy khi ghi ACK báo lỗi qua API hiện hành và giữ
  checkpoint cũ nếu giao dịch chưa commit.

## Nguồn EVN production

Thêm bốn trường vào cấu hình IPC Runtime hiện có cùng profile
`low_memory_256_mib`:

- `telemetry_public_key_file` là khóa public của client Manager MX05,
  tách khỏi khóa của Web. Launcher đối chiếu khóa peer và server pin giữa
  các cấu hình.
- `polling_catalog_file` và `polling_config_file` là đường tuyệt đối tới
  catalog profile và polling document v1 đã có. Hai tệp do Root sở hữu,
  group Runtime đọc được (`0640`). `polling_revision` là số nguyên dương
  gắn vào scope snapshot. Profile thiết bị phải nằm ở nơi tin cậy.

Chế độ này dùng adapter Modbus TCP chỉ đọc. Runtime sở hữu transport và
tạo snapshot EVN từ dữ liệu có timestamp và quality theo profile thanh ghi.
Khi mất mẫu hợp lệ API trả `source_state=unavailable` và giá trị null,
giữ cảnh báo đã commit. Thay cấu hình cần restart Runtime. Profile không
khai báo polling vẫn chỉ xuất trạng thái cổng như trước. Cấp địa chỉ thiết
bị ở mạng hiện trường được phép. Tích hợp UART/RS485 vật lý hoặc profile
OTA/WAN của firmware Horus thuộc lượt nghiệm thu thiết bị riêng.

## Hợp đồng và kiểm thử

Giữ route, JSON và quy tắc [ACK Web](mx05-pl10-web-lab.md). Restart sinh
Manager epoch mới. ID, actor và thời điểm ACK đọc lại từ checkpoint. Token
epoch cũ bị từ chối, ACK lặp với token mới giữ actor đầu. Web không đọc trực
tiếp file SQLite. Không có chuyển đổi dữ liệu cho kho schema 1.

CTest `mx05-production-launcher-process` dùng production prefix đã cài,
fixture EVN riêng và namespace cô lập. Fixture chạy với `P3_LAUNCHER_TEST=1`,
`P3_LAUNCHER_INSTALL` trỏ đến prefix và `P3_OUTSIDE_NETNS` là ID namespace
mạng bên ngoài để xác nhận cách ly. Dùng quyền root trong namespace Linux
để chuyển UID, tạo cặp veth và mount volume thử 2 MiB. Kiểm TLS, quyền ACK,
`SIGTERM`, `SIGKILL`, token cũ, ACK lặp, kho đầy và SQLite readback sau khi
dừng các tiến trình. Ca `tests/pl10/mx05_evn_lan_test.py` kiểm thêm nguồn
Modbus TCP thực của Runtime production, với fixture chỉ đóng vai thiết bị
trả thanh ghi. Chạy ba ELF ARM64 trên SDK/rootfs R1 qua QEMU user-mode và
client HTTPS trên veth ở namespace riêng. Kết quả phần mềm tách với boot
firmware, mất điện và I/O vật lý của Horus.

## Firmware compact Horus

Profile compact r28-derived dùng tiếp `sbk-edge-runtime-service` làm owner
polling. Startup opt-in cho phép peer CURVE MX05 đọc EVN khi khóa public
đã được provision. Unit `sbk-horus-mx05.service` chạy worker cảnh báo dưới
UID 1105, tách khỏi ConfigOwner 1101 và Web 1104. Web tái dùng listener
443, kiểm Origin/quyền/phiên và hai route alarm v1 như launcher production.
Bật MX05 bằng mục `mx05` trong cấu hình HTTPS và tệp startup riêng cho
worker. TLS và OTA ingress tiếp tục dùng cùng cấu hình Horus.

Unit gọi guard bằng Root, rồi dùng hàm `enter_credentials` có sẵn trong
Supervisor để hạ UID/GID, đặt supplementary group Runtime và xóa
capability trước exec Manager. Thư mục IPC là `/run/sbk-horus-mx05/ipc`.
Tài khoản console và shadow dùng tiếp dữ liệu đã có trên userdata.
Provision MX05 là opt-in. Firmware chưa được provision chỉ bỏ qua unit
qua `ConditionPathExists`; khi đã provision, guard storage quyết định
worker có được khởi chạy.

Store schema 1 ở `/data/horus-mx05/store/alarms.db`. Unit kiểm
PARTUUID đã ghim khi provision, loại eMMC, định danh thiết bị, vị trí và
kích thước p8 compact, mount ext4 ghi được và quyền thư mục. Khởi động
worker thất bại khi các điều kiện này sai. Web dùng UID riêng, có group để
đi qua socket CURVE của worker và đọc dữ liệu qua IPC. Kho cảnh báo dùng
chung giữa các slot. Worker schema 1 chạy cùng định dạng SQLite như lượt
launcher production. Ảnh trước MX05 bỏ qua dữ liệu riêng của worker.

`prepare_mx05_cohort.py` dựng overlay từ ảnh factory và stage report r28
đã ghim hash. Đo đủ factory, B1 và A2 trước khi gọi quy trình seal của
cohort compact. `check_mx05_vmware.py` dùng bản sao eMMC, fixture mạng
Modbus và khóa/chứng thư thử tạo riêng. Sau boot đầu, HTTPS kiểm quyền,
ghi ACK và lấy ID. Boot thứ hai chờ readback khi Modbus đã dừng, kiểm
epoch mới, token cũ và ACK lặp. Đọc SQLite trực tiếp từ bản trích p8
khi guest đã dừng để đối chiếu actor và thời điểm ACK. Hai ca dự kiến là
poweroff sạch và SIGKILL QEMU sau HTTP 200. Client thử chờ readiness sau
boot mới và tôn trọng rate limit khi kiểm ACK lặp. Trạng thái kiểm thực
tế được ghi ở [hồ sơ VMware](../../build/evidence/mx05-horus-emmc-vmware/report.md).
