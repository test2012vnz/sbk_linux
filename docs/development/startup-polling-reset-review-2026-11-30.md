# Rà soát startup theo mạng và reset polling

Ngày 30/11/2026. Người dùng yêu cầu tự động rà soát, tối ưu, sửa lỗi và test lại đúng phạm vi startup/reset polling. Tiếp tục quyền sửa code đã giao. QEMU ARM64 256 MiB, hai Ethernet WAN/LAN, tunnel hoãn.

## Mục tiêu và file/component

- Supervisor `packaging/service/sbk-edge-supervisor.py` và regression Python. Rà soát kiểm tra bị bỏ khi Python `-O`, marker rỗng/sai/không giới hạn, nhiều supervisor cùng ownership, lỗi durable write, readiness/log lỗi và dependency/gate. Thay policy assert bằng validation luôn hoạt động, giới hạn input regular-file, lock một owner, chỉ nhận proof/readiness hợp lệ từ stdout. Cache gate trong một vòng lặp để giảm syscall khi nhiều service dùng chung điều kiện.
- Manager `apps/manager/development_reset.hpp`, `config_ipc_lab.cpp`, `polling_owner.cpp` và public header nếu cần. Bind reset admission và bootstrap result vào operation bằng token, không lấy completed cũ xác nhận maintenance mới. Rà soát finish bất đồng bộ, queue capacity và fence thế hệ mới; completion không được mất credit hoặc mở lại attempt khác. Đồng bộ technical docs/SESSION.
- Regression ở `tests/unit/manager/polling_owner_test.cpp`, test environment development và `tests/integration/supervisor_startup_test.py`, `gateway_boot_test.py`; CMake và QEMU master/scenario nếu cần chứng minh reset lặp sau commissioning/restart.

## Lỗi đã xác minh và sửa

1. Validation bằng Python assert biến mất với `-O`/`PYTHONOPTIMIZE`, gồm từ chối release khi reset pending. Đã thay bằng validation luôn chạy; regression optimized giữ marker quiesced và child pause.
2. Marker JSON falsy bị coi như không có maintenance; file input chưa bounded. Đã reject marker sai, giới hạn regular-file input và dùng lifetime flock để chỉ một supervisor sở hữu deployment. Tách full filename của file tạm, chặn path trùng và pause reset owner.
3. Bootstrap Manager phát completed theo phase cũ mà chưa đối chiếu operation với token marker mới. Admission chưa bind request operation. Đã bind proof/admission/safety/lease và bootstrap result theo token; lease cũ bị thu hồi khi đổi token. Aborted recovery không được release pending journal.
4. Finish cũ clear quiesce mới, tái hiện bằng semaphore chặn worker ở publication của completion cũ. Đã thêm generation guard trước/sau publication và một reserved control slot, không bỏ completion vì queue disk job đầy. Purge/verify yêu cầu quiesce cùng key; save fenced trả maintenance trước enqueue. Không I/O dưới reset state lock.
5. Runtime log thiếu field gây exception làm supervisor dừng mọi service; stderr có thể đổi readiness/reset state. Đã validate đủ uint64 fields và chỉ nhận stdout. Durable marker error trước/sau rename làm supervisor teardown; memory state chỉ đổi sau durable success, không xử lý như command validation error.

6. Fallback confirmed có active revision nhưng applied desired bằng 0 làm Connector không được start lại sau crash. Readiness đã nhận recovery đã cài, vẫn giữ desired/failure khác active/recovery. Dependency start kiểm provider còn process sống và không terminating. Cache network gate trong từng loop, không giữ kết quả qua loop sau.
7. CLI retry reset pending không có authoritative view gọi version() rồi làm Manager thoát. Đã trả pending và giữ token/fence; bootstrap chờ secondary publication trước completed/listening. Native test gây lỗi tạm ở secondary root, retry cùng Manager rồi restart để journal recovery; sau đó reset lần hai thành công với epoch/token mới. QEMU thêm Connector kill trong fallback, reset lần hai sau completed cũ và LAN mất/khôi phục, không hạ gate RAM/quality.

## Evidence CP0/CP1

Log tại `build/evidence/startup-polling-reset-review-native/`. Baseline regression mới có lỗi trước sửa: `supervisor-before.log` (9 failure trong 5 test ban đầu) và `owner-before.log` (hai regression C++ fail). Sau sửa, owner/environment **8/8**, supervisor review **9/9** (có subcase falsy), supervisor cũ **1/1** đạt. Process mở rộng đầu đạt; bản cuối thêm fault secondary và retry/restart đạt **1/1**, 46,50 giây (`recovery-process.log`). Các log trước/sau giữ riêng, không dùng số ca ban đầu làm số ca cuối.

## Cách triển khai và tương thích

Tái hiện trước, sửa theo từng nhóm. Giữ hardware/polling schema, IPC/protobuf/golden, FileConfigStore v3 và reset namespace/data policy. Không tăng quota/cap để né lỗi. Các JSON hợp lệ vẫn tương thích; reject sớm input malformed, marker không hợp lệ hoặc controller trùng. Deployment có symlink leaf phải được materialize thành regular file nếu áp dụng O_NOFOLLOW. Token giữ vai trò định danh transaction, không là credential sản phẩm.

Completion/fence dùng cùng worker serial, reserved control slot có giới hạn và generation guard. Không disk I/O dưới state lock, không trả applied khi queue hoặc write chưa hoàn tất. Không claim production init/safety từ lab pass.

## Kiểm thử

CP0 dùng incremental build và regression trực tiếp từng lỗi. CP1 kiểm owner/reset environment và supervisor với cả Python thường/`-O`, malformed input, duplicate owner, log lỗi và worker interleaving. CP2 full Debug một lần khi source ổn định; ASan/UBSan và TSan subset boundary liên quan, ARM64 Release/package rồi QEMU hai boot. QEMU kiểm startup LAN, WAN down/up/deny, reset mới sau completed cũ, giữ epoch/revision sau reboot và memory gate. Không sửa source hoặc runner đang được build/chạy; thay Markdown không tự chạy lại CTest.

Kết quả chỉ cập nhật sau khi thực chạy; baseline trước review ở các tài liệu startup/polling reset không thay bằng pass cho source mới.

## Kết quả CP2 native

Source local trên HEAD `e0008b24c57d`, không đổi schema/protobuf/dependency trong review này. Full Debug trên source cuối đạt **919 ca, 1 skip trên 920**, không failure, 184,65 giây (`cp2-debug.log`). Ca skip là `vpn-credential-store-process` của composition credential lab ngoài phạm vi đang nghiệm thu; không suy ra tunnel đã được test.

Subset boundary/reset đạt **12/12 ASan/UBSan** (84,40 giây) và **12/12 Clang 19 TSan** (86,35 giây), strict halt-on-error; gồm owner/environment, PollingApply, hai supervisor process và hai Manager/Runtime process. Log `cp2-asan.log`, `cp2-tsan.log` và build log cùng tên. ARM64 Release đã build Manager và polling owner tests thành công (`arm-release-build.log`). Kết quả host không thay QEMU/board.

## Kết quả CP2 QEMU

Runner `--direct-virtio --startup-polling-reset` đạt **2/2 boot, 19 pha** (12 boot đầu, 7 boot sau), ARM64 Cortex-A53/QEMU TCG, RAM **256 MiB**, đúng hai virtio Ethernet WAN/LAN. Evidence `build/evidence/qemu-arm64-startup-reset-review-256mib-r1/`; `result.txt`, `serial.log`, master JSON và thư mục `reboot/` giữ riêng từng boot. Verification tổng hợp tại `build/evidence/startup-polling-reset-review-native/qemu-verification.json`.

- Tất cả pha qua master LAN đọc **2,5 kW, quality=0**. WAN deny và WAN down/up đạt mỗi boot. LAN mất thì Connector dừng; LAN apply lại thì Connector ready, Runtime giữ PID. Không coi stop/start chủ đích vì gate là crash.
- Fault kill Connector trong confirmed fallback phục hồi thành công: restart do injection **1** ở boot đầu, **0** boot sau. Các lần kill Manager/Runtime và restart cần cấp lại attempt có accounting riêng trong report; không khẳng định toàn bộ process không restart.
- Reset hai lần với token/epoch khác nhau, có commissioning revision 2 giữa hai lần. Kill Manager sau reset và trước reset mới không làm completed cũ xác nhận token mới. Site/polling cùng epoch cuối/revision **1**; boot ID đổi và epoch cuối/revision giữ qua reboot trên data image. Keys/hardware/catalog/binding/archive giữ scope đã chốt; không chứng minh reset toàn sản phẩm.
- Không swap/OOM, memory gate giữ nguyên. Min **MemAvailable 107.432 KiB** tại 19 điểm đo; sampled max PSS Manager/Runtime/Connector/supervisor lần lượt **7.662/7.207/5.793/13.501 KiB**. Đây là số đo scenario, không là hard bound/reservation hoặc bằng chứng đủ RAM cho mọi app tương lai.
- Đã kiểm **223 source/package input** còn tồn tại sau scratch cleanup khớp SHA-256, cùng checksum hai tarball Connector/GatewayDevelopment. Manifest source local đầy đủ được lưu ở `build/evidence/startup-polling-reset-review-native/source-inputs.sha256`; evidence QEMU ghi hash từng input thực sự đóng gói.

Review này đã hoàn tất trong phạm vi development native/QEMU. Không commit/push/CI trong lượt này. Board/HIL, GPIO giữ 10 giây, mất nguồn eMMC thật, init/cgroup/permission production và đầy đủ reset namespace vẫn cần milestone riêng. Tunnel tiếp tục hoãn; không suy pass native/QEMU thành nghiệm thu board hoặc tunnel.
