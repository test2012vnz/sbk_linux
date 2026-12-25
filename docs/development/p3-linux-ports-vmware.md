# P3 · Quan sát cổng Linux trong Ubuntu VMware

Trong bản development, bật `-DSBK_EDGE_ENABLE_LINUX_PORTS_LAB=ON` để build
`sbk-edge-linux-ports-lab`. Runtime đọc `hardware.json` v1, quan sát kernel
rồi xuất snapshot bất biến qua Unix IPC. Manager áp dụng quyền đọc PL10 và
HTTPS loopback. Trong Web mở **Cổng kết nối → Linux · lab VMware** hoặc
`/web.html#gw-ports-linux`. Runtime trực tuyến v1 và nhập JSONL vẫn dùng dữ
liệu mô phỏng.

## Runtime và vòng đời

- Executable development dùng `HardwareConfigLoader` và
  `LinuxRuntimeEpochProvider`. Registry quan sát nằm riêng trong Runtime
  lab, theo điều kiện đọc metadata. `RuntimeCore` và registry mô phỏng
  giữ contract điều khiển hiện có. Snapshot có generation 1 cho mỗi epoch
  và ID logic từ profile. `status_revision` tăng khi trạng thái đổi.
- Launcher truyền danh tính network namespace và devpts dưới dạng
  `st_dev:st_ino`. Fixture kiểm cả hai khác bên ngoài, tạo veth và PTY,
  rồi hạ quyền trước khi chạy observer. Observer xác minh UID thường,
  token và filesystem devpts. Ethernet dùng RTM_GETLINK và subscription
  link, khớp veth theo tên hoặc MAC. `IFF_UP` và carrier là hai quan sát
  riêng. Mỗi dump có deadline 100 ms, buffer 64 KiB, tối đa 4.096 message
  và 512 link. Poll interval 150 ms.
- Serial dùng descriptor `O_PATH` để kiểm loại, quyền và danh tính. Node
  phải là thiết bị ký tự trong devpts, thuộc UID đang chạy và có quyền
  đọc/ghi theo metadata. Descriptor giữ inode để phát hiện xóa rồi tạo lại
  dưới cùng tên. ENOENT cho phép báo thiếu node, còn lỗi quyền hoặc
  danh tính được ghi là chưa xác minh. Direction trong profile là khai báo.
- Thiếu required hoặc trùng binding lúc khởi động chặn mở listener.
  Optional thiếu được giữ theo ID. Xóa, thay danh tính, lỗi dump hoặc mất
  sự kiện vô hiệu binding liên quan cho đến restart. Cùng binding có thể
  cập nhật carrier. CLI nhận
  `IPC_DIR KEYS_DIR HARDWARE_JSON NETNS DEVPTS standard|low_memory_256_mib`.
  Tạo khóa lab bằng `sbk-edge-ipc-lab keys KEYS_DIR` với endpoint
  directory mode 0700. Đóng stdin để dừng.

## IPC, HTTPS và độ mới

IPC yêu cầu `snapshot.full` và `linux.ports.read` ở minor 2, với ACL
CURVE/ZAP. Đây là nguồn query-only, có tag mới cho provenance và quan sát
theo loại cổng. Minor 0/1 tiếp tục dùng contract cũ.

Đặt `runtime.capabilities_source` thành `"linux_observer"` trong config
Manager để phục vụ GET `/api/v2/hardware/capabilities`. Mặc định là nguồn
IPC cũ của v1. Sai nguồn nhận `503 source_unavailable` sau khi kiểm quyền.
Thiếu phiên và thiếu quyền trả `401` và `403`. Cả hai route dùng TLS
loopback, `Cache-Control: no-store`, deadline và trần 32/128 KiB. API chỉ
trả ID logic cùng trạng thái; MAC, ifindex, path PTY và tham số khóa nằm
trong phạm vi owner.

Tuổi dữ liệu dùng mốc bắt đầu lấy mẫu kernel cùng biên sai số IPC. Cache giữ
mốc ban đầu. Quá 600 ms, projection ẩn admin up, carrier và node presence.
Quá 1 giây, trả `503 snapshot_stale`. Web dùng thêm thời gian monotonic
phía trình duyệt để ẩn quan sát hết hạn giữa hai lần poll.
`ready_for_control=false` và `last_progress_age_ns=null` trong dữ liệu
quan sát hợp lệ. Xem [schema capabilities v2](../../schemas/api/hardware-capabilities-v2.schema.json).

## Kiểm thử

Build ở `tests/pl10` với variant development, testing, Manager Web và P3
được bật. Build các target `sbk-edge-linux-ports-lab`,
`sbk-edge-manager-web`, `sbk-edge-ipc-lab` và
`sbk-edge-hardware-capabilities-tests`. Trong môi trường Linux có namespace
và devpts riêng, chạy CTest với filter `^p3-`. Fixture cần
`P3_OUTSIDE_NETNS` và `P3_OUTSIDE_DEVPTS` đo từ bên ngoài để xác minh
cách ly. `P3_IP` chỉ định đường dẫn iproute2 nếu launcher cần wrapper.
Bài Firefox dùng CA sinh theo lượt, xác minh chứng chỉ, chạy Manager trên
loopback. Runtime chạy trong namespace riêng trên cùng Unix IPC filesystem.

| Kiểm | Kết quả Ubuntu VMware |
| --- | --- |
| Native Debug, HTTPS P3 | Đạt 1/1, 2/2, 3/4 và 2/2 low-memory bằng cùng binary. |
| Trạng thái và lỗi | Đạt thiếu cổng bắt buộc/tùy chọn, selector ngoài devpts, thiếu quyền PTY, trùng đích Ethernet, thay veth/PTY, stale và recovery theo epoch mới. Carrier xuống đến API sau 0,446 giây, recovery sau 6,116 giây. |
| Firefox 130 | Xác minh CA, từ chối quyền, đọc carrier/PTY, tuổi ở trang cổng và xóa dữ liệu khi IPC ngừng. Carrier đổi sau 0,995 giây. |
| Hồi quy | 4/4 nhóm PL10, 41/41 IPC unit và 2/2 kiểm descriptor/protoc. |
| IPC và cách ly | Peer cũ, khóa bị từ chối, khóa lạ và sai pin đều không nhận snapshot Linux. Hash interface/route/rule ngoài namespace khớp trước và sau fixture. |
| Release tập trung | 18/18 unit và cả bốn topology. Biên dịch lại 11 đơn vị mã P3 với `-O3 -DNDEBUG`, dùng lại thư viện nền native Debug. |
| Clang 19 TSan | 2/2 nhóm gồm unit và pipeline HTTPS/IPC qua bốn topology. |
| GCC 13 ASan/UBSan | 2/2 nhóm với Protobuf/Abseil build đồng bộ theo cấu hình repo. |

Bằng chứng native và SHA-256 lưu tại
[checkpoint VMware](../../build/evidence/p3-linux-ports-vmware-20261210-r1/report.md).

Đợt board thật cần mapping, driver, carrier vật lý, DE/RE và half-duplex
RS485, boot cold, ABI, bootstrap production và truy cập Web qua LAN.
