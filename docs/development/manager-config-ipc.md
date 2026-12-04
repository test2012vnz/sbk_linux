# Manager config IPC native — PL06.5

Ngày 30/11/2026 thêm capability polling và owner file trong cùng process Manager. [Technical MRP](manager-runtime-polling.md) mô tả schema, receipt, recovery và foreground composition. Các mục PL06.5 bên dưới giữ kết quả checkpoint trước.

Manager lưu cấu hình bằng file JSON thông qua `ConfigOwner`. Dịch vụ khác gọi IPC để đọc phần cấu hình được cấp quyền. Runtime observer đọc thông tin công trình. Network participant lab nhận bản cấu hình Ethernet theo ID logic, xử lý trong mô hình thử, rồi gửi kết quả về Manager. [Contract Manager config](../architecture/manager-config-ipc-contract.md) và [scope PL06.5](pl06.5-manager-config-ipc-plan.md) mô tả các yêu cầu của mốc này.

## Target và quyền sở hữu

Phần mở rộng RL09 theo [technical branch IPC](config-branch-ipc.md): bounded
prepare/recover/query wire, capability/role riêng và Hello optional cap. Mặc định
disabled; Handler đã ghép ConfigOwner và đạt native CP1 riêng143/143, còn
production composition/actual reader-floor;
các target/lab cũ bên dưới không tự có quyền tạo hoặc chọn nhánh cấu hình.

| Target | Trách nhiệm |
| --- | --- |
| `sbk::edge::manager_config` | DTO/codec typed, family marker và payload riêng, giới hạn parsing, SHA-256 projection của site/network. Protobuf chỉ nằm ở implementation. |
| `sbk::edge::manager_config_transport` | Server/Client RPC và `ConfigConsumer`. Dùng chung context, clock guard và encoded byte ledger với Runtime IPC. |
| `sbk::edge::config_ipc_adapter` | Nối RPC với `ConfigOwner` qua provider `shared_ptr` và mapper quyền của composition. `config_owner` tiếp tục dùng được riêng. |
| `sbk-edge-manager-config-lab` | Chương trình test nhiều tiến trình dùng file store Linux, site participant local, Runtime observer và network model. Target không install. |

Wire là `manager_config/v1`, bootstrap minor 0, marker `sbk.manager.config.v1`, payload tag 32–47; credential extension dùng tag 48–51. Codec kiểm marker, presence, loại request/reply, trường singular/oneof lặp, enum, semantic và giới hạn trước khi dispatch. Cùng một `OwnerView` cung cấp status, full version token và projection. Canonical digest kiểm nội dung và hardware profile binding. Network consumer phải kiểm đủ inventory Ethernet trước khi dùng. Desired projection không chứa raw manifest, vật liệu credential, actor hoặc context của ConfigOwner.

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

Manager request/reply có request cap 4 KiB và legacy/default reply cap 128 KiB. Hard reply cap là 160 KiB, chỉ dùng khi client opt-in feature credential, offer đủ reply limit và phiên có role `credential_consumer`; build và focused test CP0 đã đạt. Peer thường và peer chỉ có `network_owner` vẫn ở 128 KiB. Các giới hạn còn lại là 8 principal, 4 transport session/principal và 4 pending/principal, tối đa 32 pending. ROUTER giữ SND/RCVHWM=4; client credential opt-in đặt SND/RCVHWM=1 trước connect. `ApplyDelivery` được giữ trong participant lease để caller retry; credential slot chỉ giữ binding/session metadata sau khi multipart được gửi đủ, không giữ bản frame bí mật để retry. Nếu lần gửi credential không enqueue được thì pending request bị bỏ và client có thể timeout. `libzmq` giữ queue ngoài ledger. CP0.1 transport-only spike với 8 CURVE/ZAP DEALER HWM=1 và ROUTER HWM=4, các reader dừng đọc, frame 160 KiB: ROUTER accepted 7 reply mỗi route (56 total, 9,175,040 byte payload) trước backpressure; RSS process tăng mẫu 9,088–9,292 KiB ở 10 lần lặp. Đây là direct ROUTER fixture, không chạy Manager pending/credential-slot logic và không tách bộ nhớ kernel; nó cho thấy phép nhân HWM 8×4×160 KiB=5 MiB không phải upper bound, còn ledger 2 MiB chỉ charge application-owned buffers. Credential slot vẫn giới hạn một secret bundle đang chờ ACK. CP0.3A–E sau đó đo combined same-process, multi-process, RPC và PUB/SUB pressure; chi tiết cùng giới hạn fixture ở cuối tài liệu. Những số liệu này vẫn chưa chốt board queue/RSS reservation. Hạn mức 1 MiB của retained projection ở consumer là charge bảo thủ cho bộ nhớ decoded.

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

### Profile 256 MiB

Khai báo `options.resource_profile = ipc::ResourceProfile::low_memory_256_mib` khi composition tạo Manager server. Server thu gọn hàng đợi xử lý và reply thường theo [contract](../architecture/manager-config-ipc-contract.md#profile-256-mib). Profile là lựa chọn lúc khởi động. File cấu hình công trình vẫn do Manager quản lý và schema IPC giữ nguyên.

Cấu hình Manager có credential provider giữ transport 160 KiB cho client đã thương lượng credential và tiếp tục dùng slot chờ ACK toàn server. Giới hạn message trong Hello là một trường chung. Server áp trần 32 KiB tại đường encode reply thường kể cả với client credential. [Giới hạn và ca Network v2 ở CP0.3G](vp03-cp0.3g-256mib-encoding-and-pressure.md).

## VP03.4 credential IPC — trạng thái CP0

Manager config IPC thông thường vẫn dùng một frame Protobuf. Credential operation dùng `CredentialBundleRequest(generation, credential_ref, trust_ref)`, sau đó trả Protobuf `CredentialBundleReply` chứa cùng binding và descriptor version/length/SHA-256, rồi một frame nhị phân riêng chứa bundle. Codec chỉ chấp nhận descriptor version 1 và bundle 29–128 KiB. Private key, certificate, trust và CRL bytes không được serialize vào Protobuf, vì parser/serializer hiện tại tạo object và buffer string riêng.

`ServerOptions::credential_source` là data-source contract. Server gọi nó sau khi xác thực principal/role/feature, truyền request binding và yêu cầu source trả đúng generation/ref cùng pin giữ nguyên bytes. Server tự kiểm tra format/digest/layout trước khi gửi; source pin phải zeroize khi nhả cuối cùng. C++ Client trả `CredentialBundleDelivery` move-only, giữ frame trong lease có wipe và cho caller đọc parser view mượn frame. Caller gọi `acknowledge_credential_bundle()` sau khi hoàn tất dùng bundle; API hủy lease trước khi gửi ACK. ACK gắn delivery request UUID và generation, có retry idempotent theo principal trong cache giới hạn.

Credential delivery có một slot toàn cục cho mỗi Manager server: slot chỉ được mở sau khi gửi đủ multipart và chỉ được giải phóng sau ACK khớp. Slot giữ principal, route/session, client, delivery UUID và generation; nó không cache frame bí mật. Các peer khác nhận `busy`; pending credential request cũng chỉ được giữ một. Manager giới hạn một transport session cho mỗi principal, tối đa 8 route đang hoạt động. Client credential opt-in đặt SND/RCVHWM=1. ROUTER giữ giá trị 4: khi đặt ROUTER HWM=1, regression role/response và multipart bị timeout; với 4, các ca này đạt. Không xem phép nhân 8 route × 4 HWM × 160 KiB = 5 MiB là upper bound: direct transport spike CP0.1 ghi 7 reply chưa đọc mỗi route (9,175,040 byte payload tổng) với client HWM=1, RSS process delta 9,088–9,292 KiB qua 10 lần lặp. Spike không thực thi credential slot, nên không có nghĩa 56 secret bundle được phép outstanding; test Manager riêng vẫn xác nhận đúng một bundle toàn cục và các peer khác nhận `busy`. Số RSS là của test process, không tách libzmq/kernel. Application ledger và transport queue là hai khoản khác nhau. Nếu lần gửi credential ban đầu không enqueue được thì server bỏ pending request và client có thể timeout; nếu multipart đã gửi nhưng ACK không đến, slot giữ fail-closed đến khi Manager được khởi động lại. Recovery tự động theo disconnect/epoch chưa có.

Interface source đã có test provider ở IPC transport. Chưa có adapter production từ `CredentialStore`: store hiện tại chỉ trả staged local key/leaf/intermediates, chưa persist remote CA/CRL hoặc bundle DER hoàn chỉnh. Vì vậy đây là API/transport integration, chưa phải luồng đọc credential production hoặc activation.

Request cap vẫn là 4 KiB. `Limits.reply` mặc định và peer legacy giữ 128 KiB; hard cap 160 KiB chỉ được thương lượng khi client bật `manager.credentials.delivery.v1`, offer ít nhất 160 KiB, server có credential source và principal có role `credential_consumer`. Client opt-in cấu hình max message size và HWM trước connect. `credential_secret_frame` tạo ZeroMQ message từ frame bí mật và giữ lease của `ByteBudget` tới callback giải phóng tham chiếu cuối. `credential_multipart` nhận frame nhị phân dưới lease đã cấp, xác minh size/digest/layout rồi trả move-only guard; khi lỗi hoặc hủy, guard wipe trước khi đóng frame và nhả credit. Drain sai multipart giới hạn 8 frame, 5 ms và phần byte còn lại trong cap; mỗi frame đã nhận đều được wipe. Lease chỉ tính vùng đệm do ứng dụng sở hữu, chưa đo các bản sao/queue nội bộ libzmq. Các nhóm negotiation, codec descriptor, `CredentialFrame` và parser trước đợt nối API đạt **23/23**; schema-contract đạt **1/1**.

Regression trong `tests/unit/ipc/manager_config_test.cpp` kiểm request/reply/ACK binding và 8 peer đồng thời: một bundle toàn cục, các peer còn lại nhận `busy`, source chỉ đọc một lần, ACK nhả slot và retry ACK idempotent. D4 pressure fixture giải mã hard-cap frame với reply limit 160 KiB tường minh. Ubuntu 24.04 WSL build target manager-config tests/lab; focused CTest `-L manager_config` đạt **45/45** trước khi tăng scenario credential 8 peer thành đồng thời; phiên bản đó sau đó đạt **10/10**. CP0.1 thêm transport-only pressure test: target Debug build đạt; 8 route nhận 56 unread 160 KiB replies (9,175,040 byte payload), 10/10 lần lặp; RSS mẫu tăng 9,088–9,292 KiB. Regression gồm tất cả `ManagerConfigPressure.*` và test global credential slot đạt **4/4**. Đây không phải full Manager/Runtime process hoặc phép đo kernel socket buffers. Descriptor được sinh bằng protoc 36.2 đã khóa; SHA-256 fixture hiện tại là `6da2c22df2694b0ad96db57c449f40bb336da737ac794e8dcfc3a20cdfd44ca8`. Đây là CP0 native evidence, chưa phải HIL. [Kế hoạch và điều kiện CP0](vp03-credential-activation-plan.md#5-thứ-tự-và-điều-kiện-hoàn-thành).

### CP0.2 — tuổi thọ backing và ranh giới ngân sách

Runtime `Buffer` và Manager `Frame` chuyển vùng đệm encoded cùng `Credit` vào callback-backed `zmq::message_t`; send path không tạo thêm bản sao do ứng dụng. Runtime status publication cần bản sao riêng của cache vào frame gửi và charge bản sao đó. Credit được nhả khi libzmq gọi callback giải phóng backing cuối cùng, không nhất thiết khi peer đã đọc: với IPC/TCP, libzmq có thể đã chuyển/copy bytes sang hàng đợi transport hoặc kernel. Vì vậy 2 MiB là giới hạn vùng app sở hữu, không phải tổng byte đang chờ peer.

`IpcByteBudget.SentMessageKeepsByteCreditUntilLastLibzmqReferenceCloses` đạt **1/1** trên inproc PUSH/PULL. `ManagerConfigPressure.EightSlowPeersCanQueueMoreThanApplicationLedgerCovers` lặp **10/10**: 8 peer, ROUTER HWM4, DEALER HWM1, frame160KiB; mỗi lượt 35–36 reply chưa đọc (5,734,400–5,898,240 byte), app ledger 1,966,080 byte, RSS delta mẫu 6,056–6,088 KiB. Mọi peer đã gặp app-budget rejection trong lúc HWM blocked routes bằng0; fixture chủ ý dừng khi mỗi peer gặp một trong hai điều kiện, nên đây không phải phép đo HWM tối đa. `BothFamiliesAtFrameCapWithSlowReadersAndSharedBudget` tiếp tục kiểm tra HWM/backpressure và liveness hai family. Không quy đổi payload queue thành RSS hay xem app ledger như hard process cap.

Build Debug `sbk-edge-manager-config-tests` và `sbk-edge-ipc-query-tests` đạt. Query suite **25/25**, Manager transport suite **6/6**, pressure + global credential-slot filter **4/4**, và regression message lease **1/1** đạt trên WSL Ubuntu 24.04. Chưa chạy full matrix, QEMU hoặc board/HIL. Trước production cần chốt memory envelope của libzmq theo active route tối đa, effective SND/RCVHWM hai đầu và reply cap, rồi đo combined Manager/Runtime RSS/FD; CP0.2 chưa chứng minh giới hạn tổng hàng đợi.

### CP0.3A — Manager + Runtime pressure dùng chung ledger

`ManagerConfigPressure.CombinedBudgetedRepliesKeepFastPeersResponsiveUnderPressure` là fixture transport-only: hai ROUTER listener cùng `shared_context()` và `process_budget()`, mỗi family có 7 slow principal + 1 fast principal (tổng 8, theo giới hạn ZAP), reply Manager 160 KiB và Runtime 256 KiB; ROUTER SND/RCVHWM=4, tất cả DEALER SND/RCVHWM=1. Fixture dùng callback-backed `make_budgeted_message_copy()`, không đọc reply chậm sau warm-up và luân phiên thứ tự pump hai family. Nó không chạy `Manager::Server`, `QueryServer` handlers, Hello/session admission hoặc pending gate.

Build Debug incremental `sbk-edge-manager-config-tests` đạt trên WSL Ubuntu 24.04. Focused pressure và global credential-slot filter đạt **5/5**; combined case lặp **10/10**. Trong 10 lượt, tổng payload reply được ROUTER chấp nhận nhưng chưa được slow peer đọc nằm trong khoảng **4,390,912–5,832,704 byte**; app-ledger peak đo ngay sau khi tạo tracked message là **1,966,080–2,064,384 byte** trên trần **2,097,152 byte**. Mỗi slow principal bị từ chối bởi app budget hoặc HWM; HWM refusal quan sát từ 0 đến 2 principal/family/lượt. Cả hai fast peer đều trả lời trong cả 10 lượt. RSS delta lấy mẫu mỗi 10 ms trong pha pressure là **0–7,484 KiB**; process FD baseline **5**, peak **71**, cuối lượt **5**. FD là descriptor của test process, không phải số ZMQ socket. Số RSS/FD là host fixture, không đo kernel socket memory/cgroup hay production board.

Lượng reply Manager và Runtime thay đổi theo lịch chạy (10 lượt: Manager 6–21 frame, Runtime 7–16 frame). Shared `ByteBudget` giới hạn app-owned encoded bytes nhưng không cấp fair-share giữa family; một family có thể dùng phần lớn credit trước. Nếu sản phẩm cần bảo đảm tiến triển tối thiểu cho từng family thì cần thiết kế policy/reservation riêng. Không dùng các con số fixture làm hard RSS/queue cap. CP0.3B–E bổ sung evidence multi-process, topology tối đa và PUB/SUB; QEMU, board/HIL và reservation theo RAM target vẫn chưa được kiểm chứng.

### CP0.3B–E — multi-process và topology tối đa

Các fixture dưới đây dùng Linux/WSL, Unix IPC và CURVE/ZAP. Chúng kiểm transport/budget/queue; không thay service-level test, không chứng minh hard RSS cap và không xác nhận board.

- **CP0.3B, service process tách riêng:** 7 slow + 1 fast principal cho từng Manager/Runtime process, lặp 10/10. Manager chấp nhận 32 reply/5,242,880 byte unread; Runtime chấp nhận 23–27 reply/6,029,312–7,077,888 byte. Ledger peak lần lượt 1,966,080/1,835,008 byte. Fast peer hai bên đều đáp ứng; child FD 24→24. `ss -x -m` transmit 2,102,272–2,797,312 byte; cgroup `/init.scope` chỉ là WSL-wide. Chi tiết ở [CP0.3B plan/evidence](vp03-cp0.3b-multiprocess-pressure-plan.md).
- **CP0.3C, RPC 8/32 route:** Manager 8 route, 32 reply/5 MiB; Runtime 32 route, 80–90 reply/20–22.5 MiB unread trong 10/10. Ledger 1,966,080/1,835,008 byte; mọi slow route bị budget refusal, HWM refusal 0; fast peer hai bên đáp ứng. RSS Runtime sample delta 8,576–10,216 KiB; FD child ổn định 24/48. Đây là raw route fixture, không thực thi admission 4 session/principal.
- **CP0.3D, status PUB/SUB:** 32 SUB (8 principal × 4), 31 slow và 1 fast, 16 publication 256 KiB mỗi lượt, 10/10. Fast nhận 16/16, publisher drop 0; slow queue giữ 62–63 frame (16,252,928–16,515,072 byte), HWM có thể có một message đang truyền. App-ledger peak 1,310,720 byte; RSS delta 30,844–32,652 KiB; FD 20→116→20. **32 là profile tải tham chiếu, chưa phải cap cưỡng chế**: PUB endpoint không đếm số SUB đang kết nối; xem [CP0.3D](vp03-cp0.3d-pub-subscriber-pressure-plan.md).
- **CP0.3E, Runtime RPC + PUB cùng budget/process:** 32 RPC + 32 SUB route trong cùng Runtime child, lặp 10/10. Trong khi 31 slow SUB giữ 62 frame (15,872 KiB), status có 8 publication pressure/0 drop và fast SUB nhận warm-up + 8 event. RPC vẫn chấp nhận 34–48 reply lớn (8.5–12 MiB unread); cuối cùng 28 slow RPC route bị app-budget refusal, HWM refusal 0; fast RPC đáp ứng. Ledger peak 1,835,008 byte; RSS delta 10,736–11,892 KiB; child FD 84→84. Đây là transport-only, không chạy QueryServer handler/session admission; không chứng minh fair-share hay subscriber cap. Xem [CP0.3E](vp03-cp0.3e-runtime-rpc-pub-combined-plan.md).

Trong các topology này, queue payload, app-ledger, RSS và kernel socket snapshot là các đại lượng khác nhau. Không cộng các RSS/`ss`/cgroup từ test khác nhau thành board reservation. Cấu hình production cần RAM target và IPC headroom riêng; cần chốt liệu deployment có bảo đảm profile tối đa 32 status client bằng provisioning/OS ownership hay cần admission redesign. Query RPC có session cap 4/principal; raw PUB/SUB không tự thừa hưởng cap đó.
