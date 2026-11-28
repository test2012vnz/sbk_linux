# Manager config IPC native — PL06.5

Manager lưu cấu hình bằng file JSON thông qua `ConfigOwner`. Dịch vụ khác gọi IPC để đọc phần cấu hình được cấp quyền. Runtime observer đọc thông tin công trình. Network participant lab nhận bản cấu hình Ethernet theo ID logic, xử lý trong mô hình thử, rồi gửi kết quả về Manager. [Contract Manager config](../architecture/manager-config-ipc-contract.md) và [scope PL06.5](pl06.5-manager-config-ipc-plan.md) mô tả các yêu cầu của mốc này.

## Target và quyền sở hữu

| Target | Trách nhiệm |
| --- | --- |
| `sbk::edge::manager_config` | DTO/codec typed, family marker và payload riêng, giới hạn parsing, SHA-256 projection của site/network. Protobuf chỉ nằm ở implementation. |
| `sbk::edge::manager_config_transport` | Server/Client RPC và `ConfigConsumer`. Dùng chung context, clock guard và encoded byte ledger với Runtime IPC. |
| `sbk::edge::config_ipc_adapter` | Nối RPC với `ConfigOwner` qua provider `shared_ptr` và mapper quyền của composition. `config_owner` tiếp tục dùng được riêng. |
| `sbk-edge-manager-config-lab` | Chương trình test nhiều tiến trình dùng file store Linux, site participant local, Runtime observer và network model. Target không install. |

Wire là `manager_config/v1`, bootstrap minor 0, marker `sbk.manager.config.v1`, payload tag 32–47. Codec kiểm marker, presence, loại request/reply, trường singular/oneof lặp, enum, semantic và giới hạn trước khi dispatch. Cùng một `OwnerView` cung cấp status, full version token và projection. Canonical digest kiểm nội dung và hardware profile binding. Network consumer phải kiểm đủ inventory Ethernet trước khi dùng. Desired projection không chứa raw manifest, vật liệu credential, actor hoặc context của ConfigOwner.

## Kênh và quyền

Manager dùng `query.sock` trong endpoint directory riêng, với CURVE, ZAP và `User-Id` xác thực. Hello thương lượng feature/limit theo minor 0. Role của principal vẫn được kiểm cho từng request. `status_reader` đọc trạng thái. `site_reader` đọc site projection. `network_owner` đọc network projection và dùng network participant IPC. `ConfigOwner` kiểm quyền thao tác local qua backend authority. Các quyền provision/save/start/confirm/reset vẫn đi qua API local của Manager.

Runtime RPC, Runtime PUB và Manager RPC đăng ký các domain riêng vào một ZAP REP. Domain trùng bị chặn trước lúc bind listener. Listener xác minh `CLOSED` rồi nhả registration. Broker giữ REP khi còn domain. Nếu broker lỗi, server ngừng xử lý, đóng listener và giữ policy đến lúc xác minh closure. Directory và key files kiểm UID/mode theo G0.3. Lab bind socket trong cửa sổ umask `0177` trước khi start store worker, sau đó dùng `0077` để FileConfigStore tạo directory `0700`. Composition này được kiểm dưới cùng UID.

## Đọc, áp dụng và xác nhận

- `GetOwnerStatus` báo readiness và version authoritative khi có. Nếu OwnerView chưa tồn tại, trả `Unavailable` mà không tạo identity giả. `GetDesired` kiểm expected version khi client gửi và trả projection từ view vừa lấy.
- `OpenParticipant` đăng ký một network slot qua owner worker. Cùng principal/transport và live slot nhận lại participant epoch cũ. `GetApply` hợp lệ hoặc receipt được xác nhận duy trì lease 3 giây. Khi listener đóng, slot hết hạn, Owner đổi hoặc mapper rút quyền apply/receipt, adapter vô hiệu lease trực tiếp. Owner dùng lease này để chặn tái sử dụng evidence kể cả khi pool completion đã đầy. Cleanup revoke dùng đúng epoch, giãn ít nhất 100 ms giữa các lần retry và giới hạn 1 giây. Nếu mất quyền cleanup, adapter giải phóng slot sau khi đã vô hiệu lease.
- Manager khởi động apply qua API local. Khi `GetApply` có delivery, codec yêu cầu owner stamp cùng version và phase `applying`. `no_pending` dùng được cả khi transaction đã kết thúc. Bridge giữ một `ApplyLease`, nên retry trong cùng session nhận cùng apply ID, version, digest và deadline gốc. `SubmitReceipt` chỉ trả ack sau khi owner hoàn tất. Retry đúng receipt mới nhất trả lại ack. Body thay đổi ở cùng sequence và sequence cũ bị từ chối. `CloseParticipant` thu hồi chính xác session và xác nhận sau revoke.
- Client dùng socket owner riêng. Hàng đợi có tối đa 3 call thường và 1 call liveness, tính cả call đang chạy. Client kiểm boot, clock, server, request, loại reply và các field liên kết của desired/delivery/receipt/close. Khi cần kết nối lại, tạo Hello mới với backoff 250–2000 ms và jitter. Timeout trả về cho caller khi chưa biết owner đã xử lý hay chưa. Retry được quyết định dựa trên deadline và identity của thao tác.
- `ConfigConsumer` poll status khoảng 750 ms với từng call tối đa 500 ms. View phải qua cổng liveness 1,5 s, clock guard, server/owner/version và profile. Sau đổi instance/version, nó lấy lại desired. `view()` lấy lại mẫu clock một lần nếu worker vừa công bố observation mới hơn mẫu cũ. Clock lỗi hoặc view quá tuổi trả `desynced`. Sau `stop()`, consumer luôn công bố `stopped`, kể cả khi worker đã thoát vì clock lỗi. `ConfigViewLease` pin immutable projection ở thời điểm fetch, có tối đa 4 lease ngoài và dùng chung `ConsumerResources` khi tạo lại consumer. Lease đã giữ vẫn đọc được nội dung cũ để chẩn đoán. Muốn xác nhận view hiện hành, lấy lease mới qua `view()`.

`saved` là đã lưu cấu hình. `applied` là các participant bắt buộc đã báo kết quả cho đúng lần áp dụng. `confirmed` vẫn là bước local, phụ thuộc điều kiện sức khỏe của hệ thống. Lab gửi receipt từ site model và network model. Runtime observer chỉ đọc site. Chuyển owner sang maintenance/recovery làm mất current usable. IPC hiện truyền reset fence qua status, còn quiesce/purge của factory reset dùng contract riêng.

## Giới hạn và chạy kiểm thử

### Network v2 của VP02.2

`ClientOptions::offer_network_v2` mặc định tắt. Caller có hỗ trợ có thể offer hai capability v2 và đặt required khi cần. RequestContext lấy capability từ Hello của đúng transport session đã xác thực. Khi v2 active, adapter từ chối network RPC của peer thiếu capability và vô hiệu lifetime của slot cũ ở lần dispatch tiếp theo. Owner tự kiểm lifetime có capability trước khi cấp lượt apply, kể cả khoảng giữa lúc save hoàn tất và adapter nhìn thấy revision mới. Server kiểm lại capability trước encode, client kiểm khi nhận.

`NetworkV2` mang toàn bộ Ethernet, firewall, VPN ACL và cấu hình tunnel có kiểu. Tham chiếu credential/trust chỉ là ID. Xác minh digest tái dùng semantics của validator v2. Cả v1 và v2 giữ full ConfigVersion, session, apply ID, hash và deadline monotonic gốc trong receipt. Trần giữ cache projection v2 tính thêm charge bảo thủ cho policy cùng các trần frame 4/128 KiB hiện có. Net-agent applier hiện hành vẫn dùng v1. Fake participant của checkpoint dùng v2 để kiểm delivery và receipt, phần tác động kernel thuộc VP02.3. [Kế hoạch VP02](vp02-ipsec-integration-plan.md).

CMake áp dụng cache `ax_cv_check_cflags___mavx512f=no` và thêm `-UHAVE_AVX512FINTRIN_H` vào CFLAGS riêng của libsodium với GCC ASan/UBSan trên Linux x86-64. Flag `-U` đứng sau `DEFS` và vô hiệu nhánh Salsa20 AVX-512 bị SIGSEGV khi ZeroMQ tạo CURVE HELLO. Libsodium vẫn được instrument, AVX2 vẫn khả dụng theo CPU, và CURVE tiếp tục dùng cùng thuật toán và định dạng wire. [Kế hoạch và kiểm chứng](pl06-asan-ci-plan.md).

Manager request/reply có hard cap 4/128 KiB, 8 principal, 4 transport session/principal và 4 pending/principal, tối đa 32 pending. Socket SND/RCVHWM là 4. Buffer ứng dụng mượn chung ledger encoded 2 MiB có reserve điều khiển 16 KiB. Encoded reply chưa gửi được sẽ bị bỏ sau attempt nonblocking, còn delivery typed được giữ trong slot để retry. `libzmq` giữ queue và bản sao của nó ngoài ledger. Hạn mức 1 MiB của retained projection ở consumer là charge bảo thủ cho bộ nhớ decoded. Giới hạn RSS và tải target cần đo trên cấu hình triển khai thực.

Client và server validate và dựng wire envelope một lần cho mỗi attempt encode. Khi đã biết kích thước chính xác, transport giữ credit trước khi cấp buffer serialized. Các trần frame, reserve control, mã lỗi codec và golden wire v1 vẫn được áp dụng trên cùng đường encode.

```sh
cmake --build build/linux-debug --target sbk-edge-manager-config-tests sbk-edge-manager-config-lab
ctest --test-dir build/linux-debug -L manager_config --output-on-failure
ctest --test-dir build/linux-debug -L 'ipc_transport|ipc_status' --output-on-failure
```

Mô hình native sử dụng đúng FileConfigStore và key lab trong thư mục tạm. Áp dụng NIC/route/firewall/IPsec thật, health probation, quyền production đa UID, OTA và board/HIL cần các mốc tích hợp riêng.

### Kiểm chốt D4

- `ManagerConfigLifetime` dùng adapter, ConfigOwner và file store thật. Thay owner giữ nguyên listener. Khởi động lại listener giữ nguyên owner. Factory reset gọi qua API local và giữ pha purge bằng participant lab để consumer quan sát được maintenance trước khi mở lại cấu hình epoch mới. Mỗi kịch bản gửi receipt cũ khi phiên mới đã mở và kiểm tiếp một receipt hợp lệ.
- `ManagerConfigPressure` kiểm hàng đợi server thật bằng projection 64 cổng. Principal giữ bốn request, request thứ năm nhận `busy`, còn status của Manager và Runtime vẫn trả về qua principal độc lập. Fixture transport riêng dùng envelope hợp lệ với metadata tùy chọn để đưa hai khung tới trần wire 128/256 KiB. Cùng process, hai kênh được đo với client đọc chậm, credit bộ đệm dùng chung và đóng socket theo thứ tự thông thường.

```sh
ctest --test-dir build/linux-debug -R 'ManagerConfig(Lifetime|Pressure)\.' --no-tests=error --output-on-failure
```

Số liệu FD và RSS là số đo của fixture trên host. Bộ đệm ứng dụng được hạch toán riêng với hàng đợi do libzmq và kernel quản lý. [Báo cáo D4](../releases/pl06.5-manager-config-native.md) ghi kết quả và phạm vi tái sử dụng evidence.

### VP02 receipt, ACK và confirmed revision

Ca mất ACK dùng Manager thật và cho phép Manager xử lý receipt `applied`, sau đó giữ mọi ACK của receipt đó ở phía lab agent cho tới khi agent fence và hoàn tác. Fixture đọc revision confirmed sau khi dừng và mở lại Manager từ file store. Điều kiện `confirm` hiện hành và định dạng file giữ nguyên. `confirmed` trong phạm vi lab ghi quyết định lưu của Manager. Bằng chứng VPN đang chạy cần đối chiếu với trạng thái của net-agent. Điều kiện confirm production sau ACK cần quyết định API và tương thích riêng. [Kịch bản VP02](vp02-ipsec-integration-plan.md).
