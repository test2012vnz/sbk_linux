# Manager quản lý polling và khởi động service

Triển khai ngày 30/11/2026 theo [MRP1–MRP4](manager-runtime-polling-plan.md). Composition dành cho native/QEMU với hardware lab, PTY RTU và TCP simulator. Production build guard vẫn giữ; driver/BSP và provisioning sản phẩm chưa được thay thế bởi bài nghiệm thu này.

## File và ownership

`PollingConfigOwner` chạy trong cùng process Manager, là owner duy nhất của logical polling config. Dùng FileConfigStore hiện có, root/lock riêng, binding `polling-v1`. Snapshot chứa **`devices.json`**, schema ID `sbk.polling`, version `1`. Store giữ immutable generation, current/confirmed, audit và full CAS gồm store, binding, epoch, revision, generation. Không sửa trực tiếp file trong generation.

Root chưa khởi tạo được seed từ factory đã validate. Root hiện có phải open/recover đúng binding/hardware digest; factory không ghi đè config đã lưu. Lỗi store/digest chặn publish. Site/network giữ format và transaction riêng. Chưa có transaction nguyên tử chung giữa polling và site/network.

[Schema JSON](../../schemas/polling-v1.schema.json) mô tả cấu trúc. Business validator C++ kiểm authoritative, bổ sung ràng buộc liên trường và hardware/profile. Trần 16 KiB, depth 16, không duplicate key/unknown field, tối đa 32 device/16 TCP endpoint. Interval 100–1000 ms, age 100–5000 ms, skew không vượt age. Device/endpoint ID, địa chỉ TCP/port và station trên mỗi transport phải duy nhất. IPv4 canonical unicast; loopback dùng trong lab. Role, point công suất và profile revision phải hợp lệ với projector/profile hiện có.

Logical config lưu ID cổng/endpoint, device ID, unit, role, point, profile ID/revision. Không chứa PTY path hoặc Runtime epoch. Canonical JSON sắp device/endpoint theo ID trước lưu/hash. JSON sai cú pháp trả invalid input và giữ authoritative view đang có.

Catalog deployment version 1 chứa danh sách `profiles` với `{id, revision, path}`, tối đa 32 entry. Profile file phải khớp identity/revision. Decoder immutable pin trong process; đổi file không thay âm thầm decoder đang chạy. Đổi catalog cần restart. Catalog Manager/Runtime phải được provision tương thích; test cố tình tạo profile chỉ Manager hỗ trợ để kiểm rollback.

Mỗi lượt đọc RTU có deadline riêng gồm 700 ms dành cho phản hồi và thời
gian trên dây tính theo số thanh ghi ở 9600 baud 8N1. Một lượt polling của
device bị giới hạn bởi số probe và block trong profile. Chu kỳ quét cả bus
phụ thuộc số device và thời gian phản hồi thực tế. Tuổi từng mẫu vẫn được
đối chiếu theo `max_age_ms`. Đọc identity lỗi là `communication_error`.
Identity đọc thành công nhưng sai là `configuration_error` và bỏ qua các block.

Khi phiên PTY bị cách ly, snapshot của các thiết bị cùng bus không còn
được dùng để chiếu telemetry. Worker buông snapshot cũ trước khi thử mở
phiên mới theo [contract DV01](dv01-rs485-transport-plan.md). Bus khác tiếp
tục polling theo lịch riêng.

Physical binding là input riêng `{"schema_version":1,"rs485":[{"port_id":"rs485_1","path":"/dev/pts/0"}, ...]}`. Composition cấp lại PTY mỗi boot. Runtime kiểm đủ mapping inventory, không default cổng thiếu. Materialize thêm binding và config revision vào DevicePolling; persistent config vẫn giữ logical IDs.

## IPC, apply và recovery

Capability opt-in `manager.polling.v1`, role `runtime_owner` giá trị 16. Server phải bật polling và peer có role. Hello/golden RPC cũ giữ nguyên. Protobuf thêm tag 52–55, không đổi tag cũ; descriptor baseline cập nhật cùng schema.

`GetPollingConfig` mang Runtime instance và chọn desired/confirmed. Reply gồm document, hardware digest và DeliveryKey với Manager/Runtime instance, attempt ID, full version, SHA-256 và deadline monotonic tuyệt đối 30 giây. Logical document tối đa 16 KiB, reply giữ trần 32 KiB của profile 256 MiB. Codec kiểm hash/size, identity/correlation. Receipt sequence 1 accepted, sequence 2 applied/failed; ACK khớp nguyên vẹn receipt.

Owner có một disk worker, queue tối đa bốn job. Socket handler đọc immutable view hoặc enqueue/poll future. Save/mark-confirmed không fsync trong socket loop. Receipt phải khớp principal, transport session, instance, attempt, version, digest/deadline. Duplicate receipt mới nhất được ACK lại. Confirmed publish sau khi store xác nhận lưu bền vững. Receipt cũ sau save/restart không xác nhận version mới.

Runtime đọc desired khoảng 500 ms, retry receipt khoảng 100 ms trong deadline. Startup validate config/catalog/hardware, cài transport owner rồi gửi applied. Applied chứng minh config đã cài, chưa chứng minh mọi thiết bị trả mẫu GOOD. Quality/freshness đánh giá riêng trên dữ liệu.

Khi active version đổi, Runtime clear telemetry, đóng owner và thoát **75**. Supervisor tạo process/epoch mới, giữ sequence và one-shot lifecycle. Runtime mới không mở được desired thì đọc confirmed, validate/mở lại last-good và báo failed cho desired. Confirmed cũng lỗi hoặc chưa có thì không tạo telemetry mặc định. Desired lỗi không bị ghi đè bằng confirmed.

Manager restart mất live evidence, vẫn giữ confirmed. Runtime đối chiếu attempt mới, gửi lại accepted/applied cho config đang chạy. Hơn 1,5 giây không Get sau applied làm phase unavailable; Get kế tiếp tạo attempt mới. Desired failed giữ tới version/Runtime/Manager instance mới. Chưa có API retry cùng version. Retry không gia hạn deadline.

Attempt hết hạn khi chưa hoàn tất receipt làm Runtime clear telemetry/đóng owner và yêu cầu process restart để nhận instance/attempt mới. Kiểm deadline cả trước và sau RPC; ACK đến muộn không được mở transport hoặc báo applied. Tránh vòng Get/retry vô hạn trên DeliveryKey đã hết hạn. Restart vẫn chịu budget supervisor.

## Foreground và package

`sbk-edge-runtime-service runtime.json` bootstrap bằng file, nhận SIGTERM/SIGINT và tự nhận config. Chỉ nhận hardware environment lab, giữ provenance lab. IPC telemetry cần lifecycle hợp lệ và epoch snapshot khớp Runtime.

Manager development executable hỗ trợ `run-config manager.json`, không thoát khi stdin EOF. CLI harness dùng `save-polling {"path":"/abs/candidate.json","expected_revision":N}` và `polling-status`. Public C++ save dùng full ConfigVersion CAS. CLI revision-only không phải Web/API production; composition hiện dùng development fixtures/lab authority.

`sbk-edge-supervisor.py services.json` quản lý 1–8 child. Runtime ready cần active revision và ACK applied. Selector đọc stdout/stderr có buffer/line limit; output sink không chặn lifecycle. Restart backoff tối đa 5 giây, tối đa tám lần start/service/60 giây; vượt budget chỉ defer service đó. Exit 75 restart sau 200 ms. SIGTERM dừng child, quá hạn mới kill. Linux parent-death signal giảm nguy cơ child chạy tiếp khi supervisor mất. Status JSON ephemeral atomic replace, không fsync mỗi giây vào eMMC.

Supervisor/control pipe dành cho trusted development composition. Sản phẩm cần init/service manager, tài khoản/capability riêng, hardening/provisioning; chưa coi script này là PID1 production.

Component `RuntimeService` cài Runtime binary, supervisor và [config mẫu](../../packaging/service/). `GatewayDevelopment` cài Manager lab; `Connector` cài Connector. Runner tạo tarball/checksum, kiểm ELF ARM64 và stage binary từ package. Không đóng private key/store vào gói. Board thật cần ABI/sysroot riêng.

```sh
cmake --build BUILD --target sbk-edge-runtime-service sbk-edge-manager-config-lab sbk-edge-connector
cmake --install BUILD --prefix STAGE --component RuntimeService
cmake --install BUILD --prefix STAGE --component GatewayDevelopment
cmake --install BUILD --prefix STAGE --component Connector
```

Endpoint/key/store được provision private, absolute path. Sockets/status ở `/run`, store ở volume data. Config mẫu phải materialize theo target, không mặc định đã có driver/khóa. Credential lab/sản phẩm tách riêng.

## Polling v2 cho DV01 LAB

`run-config manager.json` và `sbk-edge-runtime-service runtime.json` cùng
chọn `polling_version` bằng `2`. Dùng root riêng có tên `polling-v2` và bộ
endpoint/key riêng. Mode mặc định vẫn là v1. V2 dành cho hardware LAB và
đường startup foreground với kho riêng. Thành phần COW, reset và catalog
bảo vệ tiếp tục dùng contract hiện hành.

[Schema v2](../../schemas/polling-v2.schema.json) giữ cấu trúc trường của
v1 và cho phép tối đa 60 thiết bị, giới hạn tiếp theo inventory và
projector. Config v2 lưu metadata `sbk.polling` version `2`, binding
`polling-v2`. `FileConfigStore` ghi JSON thụt lề theo định dạng hiện có.
File vật lý v2 dùng ngân sách generation 32 KiB. Manager validate và giữ
bản compact immutable trong publish view. Tài liệu logic và payload
document vẫn tối đa 16 KiB, frame IPC của profile 256 MiB tối đa 32 KiB.

Cặp v2 thương lượng `manager.polling.v1` và `manager.polling.v2` trên cùng
schema Protobuf. Endpoint v2 chỉ cấp Get/receipt polling cho session có v2
và role Runtime. Runtime còn kiểm binding theo mode trước apply. V1 dùng
kho, file metadata và luồng IPC v1. Chuyển về binary cũ chọn lại v1 trên
cùng volume data. Hai root lưu riêng nên phép thử này không cần migration
hoặc chép lại generation.

`polling_lab_probe: true` bật báo cáo JSON theo từng inverter từ
snapshot của Runtime, theo trang tối đa 12 dòng và tối đa 48 lượt trên
mỗi process. Báo cáo có Runtime epoch, config generation, logical ID,
Unit ID, sequence, công suất, tuổi mẫu và quality. Probe dành cho
foreground LAB và được dùng trong [DV01 CP2](dv01-rs485-60-cp2-plan.md).

## Kiểm thử và giới hạn

`sbk-edge-polling-owner-tests` kiểm invalid input, CAS, owner lock, reopen, receipt sai phiên/principal/version và confirmed recovery. Manager IPC tests kiểm capability/role, hash/size/correlation. `manager-runtime-polling-process` kiểm Manager/Runtime/Connector trực tiếp. `gateway-managed-boot-process` kiểm supervisor, restart và child cleanup.

QEMU dùng 256 MiB, hai Ethernet WAN/LAN, PTY/TCP simulator. Data image scratch riêng ghi thật để dùng qua hai boot; root image snapshot. Boot đầu lưu revision 4, boot sau mở đúng revision 4 và cấp lại PTY. Master ngoài guest qua TAP LAN kiểm telemetry mỗi pha, WAN deny và WAN lease down/up. Gate MemAvailable tối thiểu 25% MemTotal, không swap/OOM. [Lệnh chạy](../../tools/qemu/README.md).

Checkpoint MRP đạt 2/2 boot, 13 pha với binary từ gói. Min MemAvailable tại các điểm đo 100.596 KiB. Supervisor Python development có sampled PSS 12.220 KiB; khi chuyển init production cần đo lại composition. Connector retry ba lần đầu boot do địa chỉ LAN chưa được net-agent apply, rồi giữ process suốt các pha restart Runtime/Manager. Startup dependency theo zone còn là bước tiếp theo, không coi retry này là readiness mạng đã hoàn thiện.

Kết quả thực tế ở [checkpoint MRP](manager-runtime-polling-plan.md). Mốc [startup/reset](startup-polling-reset.md) bổ sung dependency/gate LAN và participant polling trong factory reset development. Reset toàn sản phẩm, board/HIL, mất nguồn eMMC, tải tối đa, migration OTA, init/hardening và permissions production vẫn chưa nghiệm thu. Tunnel để sau.
