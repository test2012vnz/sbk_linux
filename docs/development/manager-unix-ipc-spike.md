# Thử nghiệm IPC Manager ↔ net-agent qua Unix domain socket

Ngày 26/11/2026. Phạm vi người dùng duyệt là thử IPC giữa các service luôn chạy trên cùng một board Linux trước NT02. PL06 cung cấp bản chuẩn [Manager IPC v1](../architecture/manager-config-ipc-contract.md).

Sau thử nghiệm, người dùng chốt giữ ZeroMQ + CURVE cho [NT02 N1](nt02-net-agent-lab-plan.md). Target Unix socket trực tiếp là fixture đối chiếu ở chế độ opt-in.

## Thiết kế thử nghiệm

Target `sbk-edge-manager-unix-spike` dùng Unix pathname socket `AF_UNIX`/`SOCK_STREAM`. Manager đọc UID của peer bằng `SO_PEERCRED` trước khi đọc frame, rồi chỉ ánh xạ UID net-agent đã cấu hình sang role `network_owner`. Client kiểm UID Manager trước Hello. Role có quyền đọc cấu hình network và gửi receipt, còn site projection bị từ chối. Hai service và peer ngoài danh sách chạy dưới ba UID Linux riêng, với group bổ sung rỗng. Supervisor test cần quyền tạo tiến trình dưới các UID đó.

Mỗi message dùng tiền tố độ dài bốn byte big-endian và payload Protobuf v1, tối đa 4 KiB request và 128 KiB reply. Dùng lại codec, `ClockGuard`, `LinuxHostClock`, adapter và `ConfigOwner` với file store Linux. Hello gắn connection với client/server identity. Mỗi connection có một transport session ngẫu nhiên. Đóng connection gọi revoke adapter, và reconnect mở Hello/participant mới. Cấu hình network tiếp tục lưu dưới dạng file; supervisor yêu cầu Manager bắt đầu mỗi apply qua giao diện điều khiển riêng của lab.

Listener xử lý một connection tuần tự, backlog thử nghiệm 4. Mỗi vòng giữ một request và một reply encoded, gửi xong mới đọc request tiếp theo. Socket trả lời nonblocking và cố gắng gửi trong tối đa 400 ms hoặc đến RPC deadline, tùy mốc nào đến trước. Listener ngắt slow reader hết thời gian gửi. Buffer kernel được quản lý riêng; đây là ràng buộc của fixture và chưa có đo RSS hoặc tải trên board.

Target chỉ build khi yêu cầu rõ ràng và không install. Schema, workflow CI và transport CURVE của PL06 giữ nguyên. Binary lab dùng `OpenSSL::Crypto` cho UUID và xử lý cấu hình trên các target hiện có. Đã kiểm binary Debug không chứa các symbol `zmq_ctx_new`, `zmq_curve_keypair` và `sodium_init`. Graph build vẫn đi qua target dependency của adapter hiện có. Phạm vi đã kiểm là lab WSL với supervisor dọn socket sau crash.

## Chạy thử nghiệm

```sh
cmake --build build/linux-debug --target sbk-edge-manager-unix-spike
sudo python3 tests/integration/manager_unix_ipc_spike.py build/linux-debug/tests/sbk-edge-manager-unix-spike
```

Supervisor chỉ thao tác trong thư mục `/tmp` do test tạo. File store mode `0700` và thư mục socket do UID Manager sở hữu. Inode socket dùng mode `0666` trong fixture để peer ngoài danh sách kết nối được và chứng minh bị từ chối tại `SO_PEERCRED`. Supervisor dọn inode socket đã biết sau khi Manager bị kill và trước khi tạo tiến trình mới. Các UID chỉ được đặt cho tiến trình con của bài thử, không cần tạo user trên host.

Ba kịch bản kiểm UID và role, delivery/receipt đúng version, crash/restart của từng tiến trình và backpressure. Fixture net-agent xác minh projection WAN/LAN và gửi receipt `accepted`/`applied` theo hợp đồng. Thao tác trên NIC, health confirmation, QEMU và board thật nằm ngoài thử nghiệm này.

## Kết quả native WSL

| Lượt kiểm | Kết quả | Thời gian test |
| --- | ---: | ---: |
| Linux Debug | 3/3 | 1,295 s |
| GCC ASan/UBSan | 3/3 | 4,429 s |

- UID ngoài allowlist bị từ chối trước khi dispatch. Client từ chối Manager có UID khác dự kiến. UID net-agent được giao cấu hình WAN/LAN và trả receipt đúng revision. Quyền này không cấp đọc site projection.
- Sau khi kill Manager, net-agent phát hiện socket ngắt. Kết nối mới dùng owner và participant identity mới, từ chối session và receipt cũ. Revision file giữ nguyên, delivery bị bỏ dở không tự phát lại. Sau khi kill riêng net-agent, Manager cấp participant mới và một apply mới hoàn tất.
- Một peer gửi burst tối đa 128 request và không đọc phản hồi. Manager gặp giới hạn thời gian gửi, ngắt peer và nhận được kết nối tiếp theo. Số request đã dispatch thấp hơn mức burst. Trần kích thước buffer được kiểm trong fixture.

Build và test log lưu cục bộ ở `build/evidence/manager-unix-ipc-spike/`. Đây là CP1 cho target thử nghiệm riêng trên WSL. PL06 tiếp tục dùng kết quả từ [checkpoint GitHub](../releases/pl06-github.md); chưa chạy hosted CI cho target mới.
