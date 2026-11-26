# Linux backend

PL06.2 thêm durable_files.hpp/.cpp: private root/descriptor/lock, bounded regular-file I/O, file/directory sync, atomic replace/NOREPLACE và cleanup an toàn. Interface OS-agnostic tại platform/durable_files.hpp; không thay file-input/IPC hoặc tự mở field I/O. Xem [technical file store](../../docs/development/file-config-store.md) và [native](../../docs/releases/pl06.2-file-config-native.md).

Adapter termios/RS485 ioctl, GPIO, SocketCAN, RTC/watchdog và các backend Linux được duyệt. NetworkManager/ModemManager/BlueZ, strongSwan VICI và RAUC được bọc ở boundary có quyền phù hợp. Đường dẫn/tài nguyên do hardware/update profile resolve, không hard-code số cổng.

Bước 4 mới triển khai `LinuxRuntimeEpochProvider` trong target `sbk::edge::platform_linux`, dùng getrandom không chờ entropy, kiểm deadline/cancellation và fail nếu không có identity hợp lệ. EntropySource cho test partial/error, không fallback timestamp/PID. Xem [technical registry/epoch](../../docs/development/hardware-registry.md).

Các driver/network/update adapter nêu trên chưa triển khai; không mở UART/GPIO/CAN/RTC/watchdog hoặc cấu hình mạng trong bước 4.

P2 thêm process_support.hpp/.cpp: ProcessSignalBridge block SIGINT/SIGTERM trước khi tạo workers rồi dùng thread sigtimedwait; BoundedStdout xử lý nonblocking write/partial write/SIGPIPE với deadline và restore flags. Chỉ composition root CLI lab khởi tạo chúng, không thêm OS dependency vào core. Xem [technical CLI/process](../../docs/development/runtime-lab-cli.md). Driver thật/network/update vẫn chưa có.

Review R1 thêm file_input.cpp, được chọn trong target platform chung, độc lập target resource backend platform_linux. read_regular_file pin bằng O_PATH, reject nonregular trước readable open và đọc pinned object qua procfs với identity check, byte limit và RAII. Không fallback pathname nếu thiếu capability; không là hard deadline cho storage/kernel I/O. Xem [technical file input](../../docs/development/file-input-and-review-fixes.md).

G0.3.3 bổ sung `ipc_host.hpp/.cpp` trong target Linux: trusted boot/time-namespace/MONOTONIC-BOOTTIME sample, descriptor-walk directory/key, endpoint owner/mode/type và exclusive lock. Adapter không phụ thuộc ZeroMQ/Protobuf, không mở bus hoặc điều khiển network. [Technical query](../../docs/development/ipc-query-transport.md) ghi bootstrap, umask/ACL, lifetime, clock guard và giới hạn native/lab.
