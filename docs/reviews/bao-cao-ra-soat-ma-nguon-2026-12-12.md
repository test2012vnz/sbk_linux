# Báo cáo rà soát mã nguồn sbk\_linux

Dec 12, 2026 · @Nam

## Tóm tắt

Cây mã có nền tốt ở những chỗ khó: ghi file bền vững đúng trình tự, IPC có xác thực và giới hạn kích thước, OTA kiểm chữ ký trước khi ghi, cấu hình có generation. Điểm yếu lặp lại ở nhiều nơi là **phục hồi**: nhiều lỗi tạm thời bị chốt thành trạng thái hỏng vĩnh viễn, trong khi process vẫn sống nên systemd không khởi động lại, và watchdog đang bị tắt. Với thiết bị đặt ở trạm xa, đây là rủi ro lớn nhất.

| Mức | Số lượng | Mã |
| --- | --- | --- |
| Cao | 10 | B1–B10 |
| Trung bình | 27 | R1–R4, R11–R13, R15–R17, R23–R24, R28–R36, R41–R46 |
| Thấp | 24 | Các mã R còn lại |
| Tối ưu | 12 | O1–O12 |

Không có lỗi nào được xếp mức nghiêm trọng. Lý do: phần điều khiển chưa nối actuator (`ready_for_control=false`), đường RTU và net-agent mới có adapter lab, OTA chưa bật cho production. Nhiều lỗi mức cao và trung bình sẽ thành nghiêm trọng ngay khi các phần này được bật.

Năm việc nên làm trước:

1. **Bật lại watchdog (B1).** `sbk.conf` đặt `RuntimeWatchdogSec=0` và đứng sau `50-horus-watchdog.conf` theo thứ tự tên, nên đè mất giá trị 45 s. Sửa một dòng.
2. **Không để board treo hoặc mất mạng vì lỗi OS (B9, R41, R42).** Pre-init treo PID 1 mãi trên slot stable; cắm thẻ SD có nhãn `userdata` là chặn boot; NetworkManager phụ thuộc cứng vào unit lab.
3. **OTA phải tự rollback và tự dọn (B2, B3).** Trial bị từ chối hiện không dẫn tới reboot; một gói upload sai chặn mọi lần OTA sau.
4. **Runtime và Connector tự phục hồi (B4, B5, B6).** Một timeout RTU làm cả bus INVALID vĩnh viễn, và ngân sách 700 ms dễ tự gây ra timeout đó; Connector mất IPC mà không thoát.
5. **Store cấu hình không đầy dần (B7, B8, R11).** Generation, job và file tạm không được dọn, tới giới hạn thì mọi lần lưu trả `capacity`.

Trong 10 lỗi mức cao, 6 lỗi (B1–B4, B6, B7) đã được đọc lại trực tiếp trong mã để xác nhận. B5, B8, B9 dựa trên báo cáo rà soát, chưa đọc lại; B10 cần kiểm trên board. Kế hoạch ở cuối báo cáo đề xuất 14 work item, tổng 63 SP, chia 6 đợt.

## Phạm vi và phương pháp

Rà soát được làm trên cây mã `E:\NamNN\sbk_linux` ở trạng thái hiện tại trên đĩa: HEAD là `15190ae`, nhánh đang có 398 file sửa dở chưa commit. Một số lỗi trong báo cáo có thể nằm ở phần đang sửa dở chứ không phải ở bản đã commit.

| Nhóm | Thư mục | Trọng tâm |
| --- | --- | --- |
| Manager, cấu hình, lưu trữ | `apps/manager`, `libs/config`, `libs/storage` | Generation cấu hình, ghi file an toàn khi mất điện, IPC, Web |
| Runtime, điều khiển | `apps/runtime`, `libs/control`, `libs/domain`, `libs/profiles`, `libs/protocols`, `libs/time`, `libs/transport` | Giải mã thanh ghi, chất lượng dữ liệu, an toàn lệnh, vòng control |
| IPC, kết nối | `libs/ipc`, `apps/connector`, `apps/net-agent`, `libs/vpn`, `libs/observability`, `libs/security` | ZeroMQ/Protobuf, MQTT/outbox, mạng, VPN, bảo mật |
| OTA | `apps/update-agent`, `libs/update`, `tools/ota`, `packaging/ota` | Ký số, A/B, rollback, mất điện giữa chừng |
| Nền tảng, đóng gói | `platform`, `packaging/*`, `tools/boards`, CMake | systemd, script khởi động, phần cứng, build; đối chiếu với log khởi động `log.txt.txt` |

Cách làm:

- Đọc mã nguồn, đối chiếu với quy tắc trong `AGENTS.md` (quyền sở hữu dữ liệu, concurrency, lưu trữ bền vững).
- Chỉ ghi nhận lỗi đã thấy trong mã, kèm vị trí `file:dòng`, kịch bản gây lỗi và cách sửa. Lỗi chưa chắc chắn được đánh dấu **cần xác minh**.
- Không build, không chạy test, không chạy trên board. Các kết luận về hành vi lúc chạy cần được xác nhận bằng test hoặc HIL.
- Không đọc `tests/`, `web_ui/` và mã bên thứ ba, trừ khi cần để hiểu một lỗi.

Mức độ: **Nghiêm trọng** (mất dữ liệu, mất an toàn điều khiển, brick thiết bị, lỗ hổng khai thác được); **Cao** (lỗi chức năng chắc chắn xảy ra trong vận hành); **Trung bình** (lỗi trong điều kiện hiếm hoặc bị che bởi lớp khác); **Thấp** (chất lượng mã, khả năng bảo trì).

## Bug mức cao

Các lỗi dưới đây làm thiết bị kẹt ở trạng thái hỏng mà không tự thoát ra được, hoặc làm hỏng đường phục hồi từ xa. Mỗi lỗi có mã để tra cứu trong kế hoạch. Cột "Đã kiểm" cho biết lỗi đã được đọc lại trực tiếp trong mã (không chỉ theo báo cáo của agent).

| Mã | Lỗi | Vị trí chính | Đã kiểm |
| --- | --- | --- | --- |
| B1 | Watchdog của systemd bị tắt trên image A/B | `packaging/buildroot/.../system.conf.d/sbk.conf:6` | Có |
| B2 | Trial OTA bị health từ chối nhưng không bao giờ rollback | `libs/update/src/confirmation_channel.cpp:80` | Có |
| B3 | Gói OTA đã `ready` không bao giờ bị xoá, mọi lần upload sau trả `busy` | `platform/linux/src/ota_staging.cpp:36``6` | Có |
| B4 | Một lần timeout RTU làm cả bus INVALID vĩnh viễn | `libs/protocols/modbus/src/pty_rtu_pool.cpp:166` | Có |
| B5 | Ngân sách 700 ms mỗi thiết bị tự gây ra B4 ở 9600 baud | `apps/runtime/device_polling.cpp:201` | Không |
| B6 | Connector mất IPC Runtime vĩnh viễn mà process vẫn sống | `libs/ipc/transport/query_client.cpp:247` | Có |
| B7 | `TimePolicyStore` không dọn generation, lần lưu thứ 4 trở đi trả `capacity` | `apps/manager/time_policy_store.cpp:51` | Có |
| B8 | Job hỏng của branch registry không được thu hồi, đủ 4 job là không tạo được branch | `libs/storage/src/config_branch_registry.cpp:465` | Không |
| B9 | Pre-init lỗi trên slot stable làm board treo vĩnh viễn | `overlay/usr/libexec/sbk-edge/pre-init.sh:4-11` | Không |
| B10 | Log có shell root `#` trên console mà không qua login | `log.txt.txt` dòng 5455-5475 | Cần xác minh |

### B1. Watchdog runtime của systemd bị tắt

- **Vị trí:** `packaging/buildroot/board/horus-r1-compact-ab/50-horus-watchdog.conf:2` đặt `RuntimeWatchdogSec=45s`; `packaging/buildroot/board/sbk-edge-horus/overlay/etc/systemd/system.conf.d/sbk.conf:6` đặt `RuntimeWatchdogSec=0`. Cả hai được cài vào `/etc/systemd/system.conf.d/` (`tools/boards/sbk-edge-horus/build_linux61_ab.py:100`).
- **Kịch bản:** systemd đọc drop-in theo thứ tự tên; `sbk.conf` đứng sau `50-…` nên giá trị `0` thắng. Log khởi động không có dòng `Using hardware watchdog`. Userspace treo ở hiện trường thì board không tự reset.
- **Sửa:** đổi tên thành `zz-horus-watchdog.conf` hoặc bỏ dòng `RuntimeWatchdogSec=0` khỏi image A/B. Kiểm trên board bằng `systemctl show -p RuntimeWatchdogUSec`.

### B2. Trial OTA bị từ chối nhưng không rollback

- **Vị trí:** `libs/update/src/confirmation_channel.cpp:80` bắt buộc `rollback_permitted == false`; `libs/update/src/confirmation_owner.cpp:206` khi đó trả `needs_reconcile`.
- **Kịch bản:** bản mới boot được nhưng chức năng hỏng. Health hết hạn, gate chuyển `rejected`, gọi `rollback()` nhưng dừng ở `needs_reconcile`. Không thành phần nào reboot hay đổi slot, bộ đếm bootloader chỉ có tác dụng khi có reboot. Thiết bị chạy bản hỏng vô thời hạn. Tài liệu `ota-boot-confirmation-channel.md:44` có ghi đây là giới hạn đang mở.
- **Sửa:** định nghĩa đường fail-safe: Root ghi intent rollback rồi reboot có kiểm soát (hoặc để watchdog phần cứng làm, sau khi sửa B1). Chặn đưa OTA vào production cho đến khi có.

### B3. Gói OTA `ready` không bao giờ bị xoá

- **Vị trí:** `platform/linux/src/ota_staging.cpp:366` trả `busy` nếu đã có `ready`; `ArtifactStaging::discard()` (dòng 413) không được gọi từ app nào; `apps/update-agent/ota_transfer_main.cpp:90`.
- **Kịch bản:** upload một gói đúng hash nhưng sai chữ ký, không tương thích hoặc nhầm file. Mọi gói sau đều bị `busy`, gói cũ chiếm tới 512 MiB. Chỉ thoát bằng thao tác tay trên board.
- **Sửa:** thêm lệnh discard/replace có kiểm quyền; tự dọn khi job bị từ chối hoặc đã cài xong.

### B4. Timeout RTU làm cả bus chết im lặng

- **Vị trí:** `libs/protocols/modbus/src/pty_rtu_pool.cpp:166` đặt `bus.quarantined = true`, dòng 146 trả `quarantined` từ đó về sau; trong file không có chỗ nào reset. `apps/runtime/device_polling.cpp:216-218` chỉ đổi thành quality `communication_error`; `apps/runtime/managed_main.cpp:111` chỉ restart khi `worker_failed`.
- **Kịch bản:** một slave mất nguồn hoặc một Unit ID cấu hình sai → một timeout → mọi thiết bị trên cùng bus INVALID vĩnh viễn. `polling_running` vẫn `true`, process không thoát nên systemd không restart.
- **Sửa:** báo trạng thái quarantine ra ngoài; `DevicePolling` đóng và mở lại cổng (kèm `tcflush`) với backoff, hoặc ít nhất đặt `failed=true` để process khởi động lại. Thêm health `bus_quarantined`.
- **Ghi chú:** đường RTU hiện mới có adapter lab (`PtyRtuPool`), nhưng lỗi nằm ở contract nên sẽ theo sang adapter thật.

### B5. Ngân sách 700 ms cho mỗi thiết bị

- **Vị trí:** `apps/runtime/device_polling.cpp:201` dùng chung một deadline `now + 700ms` cho identity probe và tối đa 16 block; `pty_rtu_pool.cpp:151-156` đặt response timeout bằng thời gian còn lại.
- **Kịch bản:** ở 9600 baud, đọc 125 thanh ghi mất khoảng 270 ms trên dây. Profile có identity + 2 block lớn thì block thứ 3 hết giờ giữa frame → quarantine (B4) ngay vòng đầu dù thiết bị khoẻ.
- **Sửa:** deadline riêng cho mỗi transaction tính theo số byte và baud; còn quá ít thời gian thì không gửi (trả timeout, không quarantine). Kiểm cấu hình `poll_interval` so với thời gian quét bus ước tính.

### B6. Connector mất IPC vĩnh viễn

- **Vị trí:** `libs/ipc/transport/query_client.cpp:247-248, 266` gọi `mark_failed()` rồi thoát worker khi gặp `protocol_error` hoặc `clock_failed`; dòng 77 từ đó luôn trả `unavailable`. `apps/connector/main.cpp:107` chỉ tăng bộ đếm. `apps/connector/time_client.hpp:87-99` có cờ `exhausted_` tương tự cho UTC.
- **Kịch bản:** một lỗi đơn lẻ (Runtime vừa update, clock check lỗi tạm thời, exception zmq) → IEC104 phát quality invalid mãi cho tới khi có người restart tay. Supervisor chỉ restart khi process thoát.
- **Sửa:** tạo lại `QueryClient` với backoff khi `failed`; sau N lần không phục hồi hoặc khi `exhausted_` thì thoát với mã khác 0.

### B7. `TimePolicyStore` không dọn rác

- **Vị trí:** `apps/manager/time_policy_store.cpp:51` đặt `retained_generations = 4`; dòng 159 commit mà không gọi `collect_garbage()`. `config_owner.cpp:1009` và `polling_owner.cpp:210` có gọi khi gặp `capacity`.
- **Kịch bản:** provision + 3 lần lưu là đầy 4 slot; lần đổi cấu hình thời gian thứ 4 trả `capacity` mãi mãi.
- **Ghi chú:** hiện chủ yếu được dùng qua đường lab (`config_ipc_lab`), sẽ lộ khi đưa lên production.
- **Sửa:** dọn rác khi gặp `capacity` như hai owner kia; tốt hơn là dọn ngay sau commit trong `FileConfigStore` để mọi caller dùng chung.

### B8. Branch registry không thu hồi job hỏng

- **Vị trí:** `libs/storage/src/config_branch_registry.cpp:465` trả `capacity` khi đủ 4 job; dòng 596 là chỗ duy nhất xoá job, và chỉ xoá job đã `prepared` và còn `eligible`. `apps/manager/config_branch_prepare.cpp:128-134`.
- **Kịch bản:** prepare bị huỷ giữa chừng (hết deadline, hết chỗ, mất điện) hoặc sau factory reset (mọi job cũ thành ineligible). Các job này không hoàn tất được cũng không bị xoá. Sau 4 lần, không tạo được branch cấu hình mới.
- **Sửa:** thêm thao tác `abandon_job` có lease cho job chưa `prepared` hoặc ineligible, xoá thư mục đích rồi bỏ entry; hoặc chỉ đếm job eligible.

Đối chiếu ngày 12/12/2026 xác nhận cả `begin()` và `hold_source()` tính đủ
bốn job. Job thiếu `prepared` hoặc thuộc reset cũ vẫn có thể còn tham chiếu
OTA. Phương án đề nghị giữ cap và chỉ thu hồi khi Root/Manager xác minh
đủ tham chiếu, trạng thái trước effect và quyền thu hồi. B1/A2 đã thu hồi
trong RL09 theo rollover có checkpoint. Xem
[kế hoạch B8 và ca native](../development/b8-ota-branch-abandonment-plan.md).

### B9. Pre-init treo board vĩnh viễn trên slot stable

- **Vị trí:** `packaging/buildroot/board/sbk-edge-horus/overlay/usr/libexec/sbk-edge/pre-init.sh:4-11`: khi lỗi, PID 1 ngủ vòng lặp mãi. Chỉ boot trial mới được patch thành `reboot -f` (`build_linux61_compact.py:116-124`).
- **Kịch bản:** `/data/os` sai mode, thiếu hoặc trùng nhãn `userdata` (xem R4), `passwd` khác template → board treo trước khi systemd chạy, watchdog không bật (B1). Trạm từ xa cần người đến tận nơi.
- **Sửa:** bật watchdog phần cứng trước pre-init (U-Boot hoặc mở `/dev/watchdog` với timeout dài); hoặc ghi marker vào `/data` và reboot giới hạn số lần rồi mới treo, có thông báo rõ trên console.

### B10. Shell root trên console (cần xác minh)

- **Bằng chứng:** `log.txt.txt` dòng 5455-5475 có prompt `#` và lệnh `horus-bootctl status` chạy được, trong khi lệnh này cần quyền đọc `/dev/mmcblk0p3`. Thiết kế khoá root, chỉ có `sbk-maint`, và repo không có drop-in autologin.
- **Xác minh:** chạy `id`, `systemctl cat serial-getty@ttyFIQ0.service`, xem `/proc/cmdline` có `systemd.debug_shell` không; kiểm drop-in của hãng trong rootfs; kiểm log có bị cắt mất phần login không.
- **Sửa nếu đúng:** gỡ autologin hoặc debug shell; thêm kiểm tra vào `runtime_checks.py`.

## Rủi ro tiềm ẩn (mức trung bình và thấp)

Những lỗi này chỉ xảy ra trong điều kiện cụ thể, hoặc đang bị che vì phần đó chưa nối vào production (control chưa nối actuator, net-agent chưa có executable, nhiều đường mới là lab). Mức: **TB** trung bình, **T** thấp. Dòng có "(xác minh)" cần kiểm thêm trên board hoặc trong mã ngoài phạm vi.

### Điều khiển và dữ liệu đo

| Mã | Mức | Vấn đề | Vị trí | Cách sửa |
| --- | --- | --- | --- | --- |
| R1 | TB | Policy export đã stale vẫn phát IOA limit với quality GOOD: dòng 202 xoá `limit_applied_kw`, dòng 210 gọi lại `expired()` trên giá trị rỗng nên luôn qua. Giá trị "applied" thật ra là policy đã commit, chưa phải readback | `libs/protocols/iec104/include/sbk_edge/iec104/evn_listener.hpp:200-211` | Lưu cờ `limit_expired` trước khi reset; tách policy-committed với applied |
| R2 | TB | `AntiExportShadow` giữ vé tăng công suất `pending_` mãi nếu executor mất ticket, PV bị kẹp thấp không nhả | `libs/control/src/anti_export.cpp:22-25, 47-50` | Deadline monotonic cho `PendingIncrease`; xoá khi authority/topology đổi |
| R3 | TB | BESS xác nhận "zero" đòi tolerance 0 W; PCS idle báo ±0,1 kW thì không chuyển được sạc↔xả (xác minh trên EH12) | `libs/control/src/bess_dispatch.cpp:103`, `libs/domain/src/storage_command_trace.cpp:78` | Tolerance cấu hình theo profile hoặc dùng trạng thái vận hành pin |
| R4 | TB | Identity probe timeout bị gắn `configuration_error` cho mọi điểm thay vì `communication_error` | `apps/runtime/device_polling.cpp:207-218` | Chỉ dùng `configuration_error` khi đọc được nhưng mã thiết bị không khớp |
| R5 | T | Map SolarBK ghi điểm không GOOD thành 0 trong khi slot vẫn báo online (giống Aster cũ) | `libs/protocols/modbus/src/solarbk_registers.cpp:170-173, 354-356` | Ghi rõ trong contract hoặc dùng giá trị sentinel nếu master chấp nhận |
| R6 | T | Lệnh HR2 mode=1, pv=0, percent>100 bị hiểu là `fixed_watts 0 W` (tắt PV) thay vì báo lỗi | `libs/protocols/modbus/src/solarbk_control.cpp:52-53, 126-128` | Trả `illegal_value`, chốt với chủ contract SolarBK |
| R7 | T | Công suất MPPT ×10 vào I16 bão hoà ở 3.276,7 W (SG33CX \~11 kW luôn đọc 32767) | `libs/protocols/modbus/src/solarbk_registers.cpp:216` | Xác nhận đơn vị với master; ghi rõ hạn chế |
| R8 | T | Mảng cố định 60 phần tử trong `project()` không có `static_assert` với giới hạn số thiết bị | `apps/runtime/device_polling.cpp:248-249` | `static_assert` hoặc `std::vector` |
| R9 | T | `PollingApply::tick` gọi IPC chặn 500 ms (tới \~1 s) trong vòng chính | `apps/runtime/polling_apply.cpp:71, 98, 116` | Tách IPC cấu hình sang thread riêng trước khi nối control vào vòng này |
| R10 | T | `TransactionScheduler` chờ không timeout, job hết hạn chỉ bị thu hồi khi có notify | `libs/transport/src/transaction_scheduler.cpp:120-126` | `wait_until` tới deadline sớm nhất |

### Lưu trữ cấu hình (Manager)

| Mã | Mức | Vấn đề | Vị trí | Cách sửa |
| --- | --- | --- | --- | --- |
| R11 | TB | File tạm `registry.*.tmp`, `rollover.*.tmp` không bao giờ bị xoá; đủ 8 file thì mọi `save` trả `capacity`, 9 file thì `open()` hỏng | `libs/storage/src/config_branch_registry.cpp:364, 381-404` | Dọn temp cũ khi mở; xoá temp khi lỗi trước `replace_file` |
| R12 | TB | File mồ côi sau mất điện chỉ được dọn khi gặp `capacity`; `inspect_storage` chỉ đọc nhưng có thể hạ store đang chạy xuống `recovery_required` | `libs/storage/src/file_config_store.cpp:433-452, 1368-1371` | Dọn temp/staging ngay sau `open()`; không hạ state trong thao tác chẩn đoán |
| R13 | TB | Huỷ sau `publish_directory` để lại generation mồ côi; mọi lỗi tạm thời trong `gc()` hạ store xuống `recovery_required` | `libs/storage/src/file_config_store.cpp:815-828, 1199` | Xoá generation khi huỷ sau publish; lỗi IO tạm thời trả `io_failed`, giữ `ready` |
| R14 | T | `roll_over` dùng `open()` có ghi recovery chỉ để đo branch sắp xoá | `apps/manager/config_branch_prepare.cpp:212-214` | Dùng đường verify chỉ đọc |

### IPC và kết nối

| Mã | Mức | Vấn đề | Vị trí | Cách sửa |
| --- | --- | --- | --- | --- |
| R15 | TB | Một multipart lỗi từ peer đã xác thực ném exception làm chết thread Manager IPC, mọi principal mất dịch vụ (xác minh Manager có tự dựng lại không) | `libs/ipc/manager_config/server.cpp:192, 195, 378-384` | Bỏ message, tăng bộ đếm `malformed`, dựng lại listener như Runtime |
| R16 | TB | Lỗi đồng hồ tạm thời (EMFILE, preempt >1 ms) bị chốt vĩnh viễn, kéo theo mọi endpoint IPC | `libs/ipc/transport/security.cpp:102-123` | Chỉ chốt lỗi identity/discontinuity; lỗi tạm thời thì retry có backoff |
| R17 | TB | Credential slot không hết hạn; consumer crash trước ACK thì bị `busy` tới khi Manager restart (chưa app nào dùng) | `libs/ipc/manager_config/server.cpp:228-234, 312-316` | TTL cho slot; giải phóng khi principal Hello lại |
| R18 | T | Một peer gửi framing sai làm Runtime reset listener của mọi client | `libs/ipc/transport/query.cpp:256-260, 153-157` | Xử lý theo từng peer: bỏ, đếm, chặn tạm |
| R19 | T | ZAP broker chốt lỗi cho cả process | `libs/ipc/transport/security.cpp:178-182, 207-208` | Thoát process khi `zap.failed()` để supervisor restart |
| R20 | T | Connector chỉ kiểm địa chỉ LAN lúc khởi động; đổi IP thì IEC104 nghe trên địa chỉ cũ mà health vẫn tốt | `apps/connector/main.cpp:270` | Kiểm định kỳ, báo `listener_ready=false` hoặc thoát |
| R21 | T | net-agent (lab) coi lease là mất sau 4 sự kiện renew hợp lệ liên tiếp | `apps/net-agent/linux_network_backend.cpp:841-866` | Hết 4 vòng thì xử lý tiếp ở lượt sau |
| R22 | T | Event journal kẹt `capacity` nếu `db_pages` nhỏ so với `retained_events` (mặc định không xảy ra) | `libs/observability/src/event_journal.cpp:188-196, 284-287` | Kiểm tương thích khi mở; gặp `SQLITE_FULL` thì trim rồi thử lại |

### Web Manager

| Mã | Mức | Vấn đề | Vị trí | Cách sửa |
| --- | --- | --- | --- | --- |
| R23 | TB | `now` lấy trước khi khoá; hai request song song làm `now < s.last` và session bị xoá, người dùng bị đăng xuất ngẫu nhiên | `apps/manager/web/session_authority.cpp:90, 133-137` | Lấy `now` trong lock; không coi `now < last` là hết hạn |
| R24 | TB | Relay upload OTA chỉ cho 50 ms backpressure mỗi chunk; updater fsync chậm là upload hỏng, còn chặn thread Drogon duy nhất (xác minh) | `apps/manager/web/ota_upload.cpp:58-73` | Dùng flow control của stream; deadline theo tổng transfer |
| R25 | T | Exception trong job của `Executor` gây `std::terminate`; `outstanding_` không giảm | `apps/manager/web/bounded_executor.hpp:45-46` | `try/catch` trong `run`, giảm bộ đếm bằng RAII |
| R26 | T | Mật khẩu chỉ bị xoá ở bản copy, còn trong JSON và body request | `apps/manager/web/https_main.cpp:173-179` | Xoá tại chỗ trong JSON và body |
| R27 | T | Giới hạn đăng nhập dùng một bucket chung; PBKDF2 600k vòng chiếm executor 2 thread | `apps/manager/web/session_authority.cpp:96-112` | Bucket theo user/kết nối; chỉ 1 KDF chạy cùng lúc |

### OTA

| Mã | Mức | Vấn đề | Vị trí | Cách sửa |
| --- | --- | --- | --- | --- |
| R28 | TB | Không resume, timeout cứng 5 phút cho gói tới 512 MiB; qua 4G/VPN yếu có thể không bao giờ OTA được | `apps/update-agent/include/sbk_edge/update/ota_ingress.hpp:11-13`, `ota_transfer_main.cpp:265` | HTTP Range + giữ file dở; timeout theo tốc độ tối thiểu |
| R29 | TB | Staging không giữ dung lượng dự phòng (`reserve_free_bytes = 0`), có thể làm đầy `/data` đúng lúc OTA (xác minh layout) | `apps/update-agent/ota_transfer_main.cpp:23` | Lấy reserve từ cấu hình, `fallocate` trước khi tải |
| R30 | TB | Chỉ fsync một lần cuối trong cùng window; 512 MiB dirty page trên RAM 250 MB, fsync lâu làm gói đủ bị huỷ | `platform/linux/src/ota_staging.cpp:384-386` | `sync_file_range` mỗi 8–16 MiB + `fadvise(DONTNEED)`; tách deadline fsync |
| R31 | TB | Chống hạ phiên bản yếu: `assess_release` (có `minimum_version`, migration) chỉ dùng trong test | `apps/update-agent/installed_catalog.cpp:269-271` | Một đường đánh giá tương thích duy nhất |
| R32 | TB | `allowed_fallbacks` kiểm release `previous` sắp bị ghi đè thay vì `running` (xác minh slot đích) | `apps/update-agent/installed_catalog.cpp:269` | Kiểm với `running.release_id` |
| R33 | TB | Bước assess đọc lại 1,5–4,5 GB trong tối đa 30 s, gần như chắc hết hạn trên RK3562 (xác minh trên board) | `apps/update-agent/installed_catalog.cpp:134, 220-233` | Cache kết quả verify theo hash/inode; tách deadline |
| R34 | TB | Xác minh chữ ký phụ thuộc đồng hồ hệ thống: mất RTC về 1970 thì mọi gói bị từ chối; không có thu hồi | `tools/ota/rauc-verify-reader.c:92`, `tools/ota/verify-release-bundle.py:151, 179` | Mốc thời gian dưới bền vững; thu hồi qua `security_version` |
| R35 | TB (lab) | U-Boot env một bản; mất điện khi erase là mất slot và bộ đếm | `packaging/ota/qemu-fw-env-guard.patch:40-47` | Production dùng env redundant, có test mất điện |
| R36 | TB (lab) | RAUC `system.conf` thiếu `bundle-formats=verity`; status nằm trên tmpfs | `packaging/ota/qemu-rauc-system.conf:1-6` | Thêm `bundle-formats=verity`; status trên phân vùng bền |
| R37 | T | `sbk-edge-ota-transfer` phải chạy root để đọc receipt | `apps/update-agent/ota_transfer_main.cpp:221` | UID riêng, root publish receipt chỉ đọc |
| R38 | T | Trial bị loại vĩnh viễn vì gián đoạn đồng hồ ngắn hoặc hết lượt confirm do lỗi IO tạm thời | `libs/update/src/trial_health.cpp:40-43`, `confirmation_owner.cpp:168` | Phân biệt lỗi hạ tầng với lỗi health |
| R39 | T | JSON schema nhận trial policy mà parser trên thiết bị từ chối | `schemas/release-manifest-v1.schema.json`, `libs/update/src/trial_health.cpp:25-28` | Thêm ràng buộc hoặc test chéo |
| R40 | T | Listener transfer chạy nối tiếp, backlog 1; socket abstract có thể bị chiếm tên | `apps/update-agent/ota_transfer_main.cpp:226-239` | Socket file trong thư mục 0700 hoặc socket activation |

### Nền tảng, đóng gói, khởi động

| Mã | Mức | Vấn đề | Vị trí | Cách sửa |
| --- | --- | --- | --- | --- |
| R41 | TB | Chọn `userdata`/`misc` theo PARTLABEL trên mọi block device; cắm thẻ SD nạp Rockchip là chặn boot hoặc bootctl lỗi | `overlay/usr/libexec/sbk-edge/pre-init.sh:27, 33`, `overlay/etc/systemd/system/data.mount:5`, `horus-r1-compact-ab/bootctl.sh:15-16` | Lọc theo đĩa cha `mmcblk0` hoặc PARTUUID |
| R42 | TB | NetworkManager `Requires=sbk-lab-network.service`; script lab lỗi là mất toàn bộ mạng và mọi trial bị rollback | `overlay/etc/systemd/system/NetworkManager.service.d/sbk.conf:3` | `Wants=` + `After=`; image production không cài unit lab |
| R43 | TB | `/data` ext4 không bao giờ fsck (`fsck.mode=skip`), không có `errors=remount-ro` | `pre-init.sh:3, 34`, `data.mount:8` | `e2fsck -p` trước mount, ghi kết quả; `errors=remount-ro,noatime` |
| R44 | TB | Mẫu cấu hình đặt key và trạng thái bảo trì trong `/var`, mà `/var` là tmpfs; supervisor Python trong khi defconfig không có Python3 | `packaging/service/production-ports.example.json:9-10`, `pre-init.sh:54-55`, `CMakeLists.txt:93-94` | Chuyển state sang `/data/sbk-edge`; supervisor thành unit systemd |
| R45 | TB | Lý do trial bị từ chối mất sau reboot (journal volatile, script không in lý do) | `overlay/etc/systemd/journald.conf.d/sbk.conf:2`, `horus-boot-health.service:13` | In lý do từng bước, ghi `/data/os/boot-health.last` trước reboot |
| R46 | TB | chronyd có thể không ghi được driftfile do thư mục root 0700 (xác minh user chạy chronyd) | `overlay/etc/chrony.conf:3`, `prepare-data.sh:14-15` | Owner `chrony:chrony 0750` |
| R47 | T | Bẫy `set -e`: vòng lặp bên trái `\|\|` nên các `test` owner/mode không có hiệu lực | `overlay/usr/libexec/sbk-edge/lab-network-prepare.sh:21-31` | Thêm `\|\| exit 1` cho từng `test` |
| R48 | T | File A/B sinh riêng không chmod 0644, có thể tái phát cảnh báo "marked executable" | `tools/boards/sbk-edge-horus/build_linux61_ab.py:102-108` | chmod rõ ràng; mở rộng `runtime_checks.py` |
| R49 | T | RTC chọn theo thứ tự probe (`/dev/rtc0`); DTS không tắt node pcf8563 | `configs/lab/lab-2rs485-2eth.hardware.json:66`, `horus-ok3562-c-minimal.dts` | Tắt node không có; chọn RTC theo tên |
| R50 | T | Marker lab `/data/os/horus-lab-reject-trial` nằm trong health của image; file sót lại làm mọi trial bị rollback | `horus-r1-compact-ab/boot-health.sh:9` | Chỉ đưa vào profile lab, log khi gặp |
| R51 | T | Mất wakeup khi dừng (notify ngoài lock) ở `ProcessSignalBridge` và `RuntimeCore` | `platform/linux/src/process_support.cpp:57-70`, `apps/runtime/runtime_core.cpp:36-39, 248` | Notify dưới lock |

Ghi chú về log hiện tại: `log.txt.txt` đang mở là log mới hơn (lượt thử A/B rollback). Hai lượt trial slot B đều báo `[FAILED] Confirm a healthy Horus A/B trial` rồi quay về slot A với `attempts_left=0`. Nhiều khả năng do marker R50 nhưng không còn journal để khẳng định (R45). Các triệu chứng cũ (`stat: command not found`, emergency mode) đã được sửa trong repo (`busybox.fragment`, `pre-init.sh:13-15`).

## Tối ưu

Các mục dưới đây không phải lỗi chức năng. Lợi ích là ước lượng từ việc đọc mã, cần đo trên board trước khi ưu tiên.

| Mã | Hạng mục | Hiện trạng | Đề xuất | Lợi ích |
| --- | --- | --- | --- | --- |
| O1 | CPU lúc idle của IPC | QueryServer và Manager server lặp mỗi ≤5 ms, mỗi vòng `clock.check()` gọi `stat`/`open`/`read`/`close` trên `/proc`; ZAP poll 10 ms. Vài trăm tới hơn nghìn syscall/giây mỗi service khi không có việc (`libs/ipc/transport/query.cpp:229, 312`, `platform/linux/src/ipc_host.cpp:55-63`, `security.cpp:147`) | Cache `boot_id` và inode time-ns, kiểm lại mỗi vài giây; timeout `zmq_poll` 50–100 ms khi không có pending, hoặc bằng deadline gần nhất | CPU idle thấp hơn, CPU vào được trạng thái nghỉ sâu |
| O2 | Vòng chờ bận trong IEC104 | `evn_listener.hpp:111-119` `sleep_for(5ms)` (200 lần/giây), `evn_archive_worker.hpp:170` `sleep_for(10ms)` | `poll()` trên socket/eventfd hoặc condition variable theo deadline | Bớt \~300 lần thức/giây |
| O3 | Projection telemetry lặp lại | `polling_apply.cpp:93` gọi `capture()` mỗi 50 ms, mỗi lần tạo projection mới và `make_shared` kể cả khi không có mẫu mới | Chỉ publish khi sequence của thiết bị đổi | Giảm cấp phát và CPU |
| O4 | Cấp phát trong đường poll | `device_polling.cpp:211` tạo `std::vector<PointSample>` mỗi lần poll mỗi thiết bị | Tái dùng buffer trong `Device` | Giảm phân mảnh heap |
| O5 | Reconnect TCP | `TcpPool` backoff cố định 100 ms (`device_polling.cpp:173`) | Backoff mũ có trần | Không spam SYN tới thiết bị chết |
| O6 | Ghi eMMC mỗi commit cấu hình | `operations.json` (tới 128 KiB, `dump(2)` thụt lề) ghi lại toàn bộ hai lần mỗi commit, mỗi lần fsync file và thư mục; `usage()` duyệt đệ quy cả store; `verify_current()` chạy 2 lần (`file_config_store.cpp:84, 294, 620, 765, 828-841`) | `dump()` không thụt lề; journal append hoặc giữ ít record hơn; cache `usage` | Giảm ghi và thời gian commit |
| O7 | Đọc lại khi mở và khi truy vấn | `open()`, `gc()`, `prepare()` nạp và băm đầy đủ mọi generation (tới 8 MiB mỗi cái); `inspect_inventory` đọc mọi file 2 lần, bị gọi 3 lần trong `prepare_branch_impl`; `ConfigBranchRegistry::open` fsync thư mục ở mọi truy vấn chỉ đọc (`config_branch_registry.cpp:443`) | Cache kết quả verify theo (generation, digest); chỉ fsync khi vừa recover temp | Khởi động nhanh hơn, truy vấn không ghi eMMC |
| O8 | Ghi journal khi cảnh báo dao động | Debounce 250 ms, publish interval 100 ms chung; mỗi `append` là một transaction `synchronous=FULL` (`libs/observability/src/alarm_filter.cpp:46, 62`, `event_journal.cpp:272, 304`) | Thời gian giữ tối thiểu theo key (30–60 s), gộp thành bộ đếm "flapping"; ghi theo lô; cân nhắc `synchronous=NORMAL` cho journal chẩn đoán | Giảm mạnh số fsync khi một tài nguyên dao động |
| O9 | OTA: fsync và đọc lại | Xem R30, R33: fsync dồn cuối, assess đọc lại toàn bộ 3 bundle | `sync_file_range` định kỳ + `fadvise(DONTNEED)`; cache kết quả verify | Không đẩy page cache của service điều khiển ra ngoài |
| O10 | Cờ build cho target | Preset `horus-r1-lab-release` kế thừa `Release` (-O3), đè `-Os` của Buildroot; binary ARM hiện là biến thể development có `BUILD_TESTING` (`CMakePresets.json:22-29`, `CMakeLists.txt:47-49`) | `MinSizeRel` hoặc `-O2`, `-ffunction-sections -fdata-sections -Wl,--gc-sections`, cân nhắc LTO, strip khi cài; thêm biến thể production cho ARM | Binary nhỏ hơn, ít RAM hơn |
| O11 | Thời gian khởi động | Cmdline có `rootdelay=5` trong khi U-Boot vẫn nối `rw rootwait`; mmc sẵn sàng \~6,8 s nhưng root mount \~11 s (log dòng 299, 1340-1344) | Tìm nguồn chèn `rw rootwait` trong env U-Boot; bỏ `rootdelay` trên eMMC | Nhanh hơn \~4 s mỗi lần boot |
| O12 | RAM của supervisor | Supervisor và provision viết bằng Python (cần Python3, \~10–20 MB RSS) | Chuyển vai trò supervisor sang unit systemd (`Restart=`, `MemoryMax`, `WatchdogSec`) | Tiết kiệm 10–20 MB trên ngân sách 250 MB |

Điểm đang làm tốt, nên giữ: `-Werror` bật mặc định, có preset ASan/UBSan/TSan, dependency khoá `URL_HASH`; ghi file bền vững theo đúng trình tự temp → fsync → rename → fsync thư mục; socket IPC có CURVE, ZAP whitelist, giới hạn kích thước message và quyền 0600/0660; journald `Storage=volatile` nên log không mài mòn eMMC.

## Kế hoạch khắc phục

Thứ tự ưu tiên dựa trên câu hỏi: lỗi nào khiến phải cử người đến trạm? Các đợt sau có thể làm song song với đợt trước nếu khác người phụ trách.

1. **Đợt 1, trước khi lắp board ra hiện trường: tự phục hồi ở mức OS.** B1, B9, B10 (xác minh), R41, R42, R43, R45, R50. Đây là các lỗi làm board treo hoặc mất mạng mà không có đường phục hồi từ xa.
2. **Đợt 2, trước khi bật OTA cho production.** B2, B3, R28, R29, R30, R31, R32, R34, R35, R36. B2 và B3 là điều kiện chặn; R33 cần đo trên board trước.
3. **Đợt 3, dịch vụ ứng dụng tự phục hồi.** B4, B5, B6, R4, R15, R16, R19, R20. Nguyên tắc chung: lỗi không tự hết thì hoặc dựng lại tài nguyên có backoff, hoặc thoát process để systemd khởi động lại; không để process sống mà không làm việc.
4. **Đợt 4, lưu trữ cấu hình và Web.** B7, B8, R11, R12, R13, R23, R24, R25.
5. **Đợt 5, trước khi nối control vào actuator thật.** R1, R2, R3, R6, R9. Các lỗi này hiện chưa gây hậu quả vì `ready_for_control=false`, nhưng phải xong trước khi bật điều khiển.
6. **Đợt 6, tối ưu.** O1–O12, làm sau khi đo RAM, CPU idle và byte ghi eMMC trên board để có số trước/sau.

### Work item đề xuất

Theo `AGENTS.md` mục 2.1. Chưa ghi vào tracker; cần anh/chị duyệt trước.

| # | Loại | Tiêu đề | Phạm vi | Hoàn thành khi | Vai trò | SP |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | Bug | Bật lại watchdog systemd trên image A/B | B1 | `RuntimeWatchdogUSec=45s` trên board, có dòng `Using hardware watchdog`; test treo userspace thì board reset | Platform | 1 |
| 2 | Bug | Pre-init không treo vĩnh viễn, chọn phân vùng theo eMMC | B9, R41 | Lỗi pre-init trên slot stable dẫn tới reboot có giới hạn; cắm thẻ SD có `userdata` vẫn boot đúng | Platform | 3 |
| 3 | Spike | Xác minh shell root trên console | B10 | Có kết luận về nguồn prompt `#`; nếu là autologin thì đã gỡ và có kiểm tra trong `runtime_checks.py` | Platform | 2 |
| 4 | Bug | Tách unit lab khỏi NetworkManager, fsck `/data`, lưu lý do health | R42, R43, R45, R50 | Script lab lỗi không làm mất mạng; `e2fsck -p` chạy trước mount; `boot-health.last` còn sau reboot | Platform | 3 |
| 5 | Bug | Rollback thật khi trial bị từ chối | B2, R38 | Test QEMU và board: trial hỏng chức năng tự về slot cũ trong thời gian deadline | OTA | 5 |
| 6 | Bug | Discard gói staging và resume tải | B3, R28, R29, R30 | Upload gói hỏng rồi gói đúng thành công; tải 300 MiB qua link 256 kbit/s có ngắt giữa chừng vẫn hoàn tất | OTA | 8 |
| 7 | Bug | Một đường đánh giá tương thích release | R31, R32, R34 | Release cũ hơn bị từ chối; test cho `allowed_fallbacks` và cho đồng hồ 1970 | OTA | 5 |
| 8 | Bug | Bus RTU tự phục hồi sau quarantine, deadline theo transaction | B4, B5, R4 | Test: một slave tắt nguồn không làm bus INVALID quá 1 chu kỳ backoff; profile 3 block ở 9600 baud không timeout | Runtime | 5 |
| 9 | Bug | IPC client và server tự dựng lại hoặc thoát có kiểm soát | B6, R15, R16, R19 | Test lỗi đồng hồ tạm thời và multipart sai: dịch vụ phục hồi hoặc process thoát ≠ 0 | IPC | 5 |
| 10 | Bug | Dọn rác và file tạm trong config store, branch registry | B7, B8, R11, R12, R13 | Test 100 lần lưu cấu hình thời gian; test huỷ prepare 10 lần; test mất điện để lại temp; không còn `capacity` | Manager | 8 |
| 11 | Bug | Sửa race session và độ bền Web | R23, R24, R25, R26 | Test song song 2 request không mất session; exception trong job không làm chết process | Manager | 3 |
| 12 | Bug | An toàn control trước khi nối actuator | R1, R2, R3, R6 | Test stale policy không phát GOOD; `pending_` hết hạn; tolerance zero cấu hình được | Control | 5 |
| 13 | Task | Tối ưu CPU idle và ghi eMMC | O1, O2, O6, O7, O8 | Số đo trước/sau trên board: syscall/giây lúc idle và byte ghi mỗi ngày | Platform | 5 |
| 14 | Task | Cờ build target và thời gian boot | O10, O11, O12 | Biến thể production ARM; binary và RSS giảm có số đo; boot nhanh hơn không dưới 3 s | Platform | 5 |

Tổng 63 SP. Các mục thấp còn lại (R5, R7, R8, R10, R14, R17, R18, R21, R22, R27, R37, R39, R40, R44, R46–R49, R51) nên gom vào backlog và xử lý khi sửa khu vực liên quan.

### Phần chưa rà soát

Các phần sau chưa được đọc hoặc chỉ đọc lướt, nên có một lượt riêng:

- `apps/manager`: `config_ipc_lab.cpp`, `config_catalog_ipc.cpp`, `archive_catalog_ipc.cpp`, `factory_reset.cpp`, `time_owner.cpp`, phần lớn `observability/`, `web/hardware_capabilities.cpp`, `web/mx05_alarms.cpp`.
- `apps/update-agent`: nửa sau `root_job_records.cpp`, `root_job_broker.cpp` (race giữa thread), `config_branch_activation.cpp`, `source_catalog.cpp`.
- `libs/ipc`: `codec.cpp`, `manager_config/codec.cpp` (76 KB), các file `.proto`.
- `platform/linux`: `durable_files.cpp`, `release_files.cpp`, `netlink_*` mới đọc một phần.
- `sbk-edge-supervisor.py` (1.876 dòng), các script Python trong `tools/boards`, `web_ui`, toàn bộ `tests/`.
- Chưa có mã để rà soát: adapter UART/RS485 thật, GPIO, watchdog ứng dụng, unit systemd của ứng dụng, MQTT uplink (`libs/protocols/mqtt` chỉ có README), `libs/security`.

## Nhật ký sửa lỗi

### Tổng kết: mục nào đã sửa, sửa những gì

Dừng sau đợt 2 theo yêu cầu. Hai đợt đều đã được duyệt. **Chưa có thay đổi nào được chạy trên board, và phần C++ chưa được biên dịch** (máy này không có trình biên dịch). Chưa commit gì.

| Mã | Kết quả | Đã sửa gì (tóm tắt) | Kiểm tra đã làm |
| --- | --- | --- | --- |
| B1 | Đã sửa | Đổi tên drop-in watchdog thành `zz-horus-watchdog.conf` để thắng `RuntimeWatchdogSec=0` | Test mới về thứ tự drop-in đạt |
| B9 | Đã sửa | `pre-init.sh` lỗi thì in lý do, chờ 300 s rồi `reboot -f`, không treo vĩnh viễn | `sh -n`; marker vá của build compact còn khớp |
| R41 | Đã sửa | `userdata` và `misc` chỉ chọn trên eMMC, bỏ qua thẻ SD cùng nhãn; `bootctl.sh` từ chối nếu có hai ứng viên | `sh -n` |
| R42 | Đã sửa | NetworkManager chỉ còn `Wants=` với unit lab | Đọc lại file |
| R45 | Đã sửa | `boot-health.sh` in lý do từng bước, ghi `/data/os/boot-health.last`; unit gửi log ra console | `sh -n` |
| B3 | Đã sửa (có giới hạn) | Thêm lệnh `--track discard <root> <job>`. Chưa tự dọn khi job bị từ chối | Cân ngoặc; chưa biên dịch |
| R29 | Đã sửa | Reserve dung lượng 5% (1 đến 32 MiB) cho staging | `static_assert` + tính lại bằng Python; chưa biên dịch |
| R30 | Đã sửa | `fsync` mỗi 8 MiB khi nhận stream | Đối chiếu test hiện có; chưa biên dịch |
| R36 | Đã sửa | `bundle-formats=verity` cho daemon RAUC trên target | Đọc lại file |
| R43 | Một phần | Thêm `noatime,errors=remount-ro` cho `/data`. **Không** thêm `e2fsck -p` vì thiết kế ghi rõ không fsck lúc boot | — |
| R50 | Một phần | Marker lab giữ nguyên (là móc thử rollback), chỉ in rõ và ghi vào `boot-health.last` khi gặp | — |
| R28 | Một phần | Tổng thời gian tải theo kích thước gói (tối đa 1 giờ). **Chưa có resume** | `static_assert`; chưa biên dịch |
| B2, R31, R32, R33, R34, R35 | Chưa sửa | Cần quyết định thiết kế, xác nhận contract hoặc đo trên board (lý do chi tiết ở bảng "Những mục chưa sửa và lý do" của đợt 2) | — |
| B4–B8, B10, R1–R27, R37–R40, R44, R46–R49, R51, O1–O12 | Chưa làm | Thuộc đợt 3 đến 6, chưa được duyệt | — |

**Các file đã thay đổi:**

- Đợt 1: `packaging/buildroot/board/horus-r1-compact-ab/` (`zz-horus-watchdog.conf` thay cho `50-horus-watchdog.conf`, `bootctl.sh`, `boot-health.sh`, `horus-boot-health.service`); `packaging/buildroot/board/sbk-edge-horus/overlay/` (`usr/libexec/sbk-edge/pre-init.sh`, `etc/systemd/system/data.mount`, `etc/systemd/system/NetworkManager.service.d/sbk.conf`); `tools/boards/sbk-edge-horus/` (`build_linux61_ab.py`, `test_linux61_ab.py`); `docs/boards/sbk-edge-horus/sbk-image-build.md`.
- Đợt 2: `apps/update-agent/ota_transfer_main.cpp`, `apps/update-agent/include/sbk_edge/update/ota_ingress.hpp`, `platform/linux/src/ota_staging.cpp`, `packaging/ota/qemu-rauc-system.conf`, `docs/development/ota-rauc-target.md`, `docs/development/rl10-ota-transfer-interruption-plan.md`.
- Cả hai đợt: `SESSION.md`.

**Việc cần làm tiếp theo thứ tự:** (1) build và chạy test trên VM Ubuntu cho đợt 2; (2) thử trên board các mục đợt 1 theo danh sách "Cần thử trên board"; (3) chốt hai quyết định đợt 1 (fsck lúc boot, marker lab) và các quyết định đợt 2 (B2, R31, R32, R34); (4) khi đó mới commit.

### Đợt 1 (12/12/2026): khởi động và tự phục hồi mức OS

Đã được duyệt bằng từ "duyệt" theo `AGENTS.md` mục 1. Chưa build image, chưa chạy trên board. Kiểm tra đã làm: `sh -n` cho ba script; 23 test Python của `tools/boards/sbk-edge-horus` (OK, 9 test bị skip vì thiếu công cụ trên máy này); xác nhận marker mà `build_linux61_compact.py` dùng để vá `pre-init.sh` vẫn khớp đúng một lần.

| Mã | Đã sửa gì | File | Trạng thái |
| --- | --- | --- | --- |
| B1 | Đổi `50-horus-watchdog.conf` thành `zz-horus-watchdog.conf` (thêm chú thích vì sao); sửa đích cài trong `build_linux61_ab.py`; thêm test `test_runtime_watchdog_dropin_is_read_last` | `packaging/buildroot/board/horus-r1-compact-ab/zz-horus-watchdog.conf`, `tools/boards/sbk-edge-horus/build_linux61_ab.py`, `test_linux61_ab.py` | Xong, cần kiểm trên board |
| B9 | `fail()` in lý do, chờ 300 giây rồi `reboot -f` thay vì ngủ vô hạn; giữ nguyên đoạn mà build compact vá thành reboot ngay khi đang trial | `overlay/usr/libexec/sbk-edge/pre-init.sh` | Xong, cần kiểm trên board |
| R41 | `userdata` và `misc` chỉ chọn phân vùng thuộc thiết bị loại `MMC` (eMMC), bỏ qua thẻ SD có cùng nhãn; `bootctl.sh` còn yêu cầu đúng sector bắt đầu và từ chối nếu có hai ứng viên | `pre-init.sh`, `horus-r1-compact-ab/bootctl.sh` | Xong, cần thử cắm thẻ SD |
| R42 | `Requires=sbk-lab-network.service` thành `Wants=`; `After=` giữ nguyên | `overlay/etc/systemd/system/NetworkManager.service.d/sbk.conf` | Xong |
| R43 | Thêm `noatime,errors=remount-ro` cho `/data` ở `pre-init.sh` và `data.mount`. **Chưa làm `e2fsck -p`** | `pre-init.sh`, `overlay/etc/systemd/system/data.mount` | Một phần, xem quyết định bên dưới |
| R45 | `boot-health.sh` in lý do từng bước lỗi, ghi `/data/os/boot-health.last` (qua file tạm rồi `mv`) trước khi reboot, xoá khi thành công; unit gửi stdout/stderr ra journal và console | `horus-r1-compact-ab/boot-health.sh`, `horus-boot-health.service` | Xong, cần kiểm trên board |
| R50 | Marker lab giữ nguyên, nhưng khi gặp thì in rõ "LAB reject marker ... is present" và ghi vào `boot-health.last` | `boot-health.sh` | Một phần, xem quyết định bên dưới |

Tài liệu đã cập nhật: `docs/boards/sbk-edge-horus/sbk-image-build.md` (chọn userdata trên eMMC, mount option, hành vi khi pre-init lỗi) và `SESSION.md`.

**Hai quyết định còn mở, cần anh/chị chốt trước khi làm tiếp:**

1. `e2fsck -p` trước khi mount `/data` (R43). Tài liệu thiết kế hiện ghi "Không format, resize hoặc fsck partition ở bước boot này" và comment đầu `pre-init.sh` cũng nói vậy, nên mình không đảo ngược quyết định đó. Phần `errors=remount-ro` đã giảm rủi ro: lỗi metadata sẽ chuyển `/data` sang chỉ đọc thay vì tiếp tục ghi.
2. Marker lab `horus-lab-reject-trial` (R50) là móc thử rollback được mô tả trong `compact-ab.md`. Tách nó khỏi image production cần biết profile nào là lab; hiện chưa có cờ đó để dựa vào.

**Cần thử trên board (mình chưa làm được):**

- `systemctl show -p RuntimeWatchdogUSec` phải ra 45s, log boot có dòng `Using hardware watchdog`.
- Cắm thẻ SD có nhãn `userdata`/`misc`: board vẫn boot, `horus-bootctl status` chạy được.
- Ép lỗi health bằng marker lab: console in lý do, sau reboot có `/data/os/boot-health.last`.
- Ép lỗi pre-init (ví dụ đổi mode `/data/os`) trên slot stable: board reboot sau khoảng 300 giây, không treo.
- Script `lab-network-prepare.sh` lỗi: NetworkManager vẫn lên.

Ghi chú an toàn: trong lúc kiểm tra, mình đã lỡ chạy `pre-init.sh --check-utilities` trực tiếp trên máy dev và nó rơi vào đường `fail()` (thiếu `mountpoint`). May là máy này không có `/bin/busybox` nên không có gì xảy ra; script này chỉ nên chạy trong sandbox target.

### Đợt 2 (12/12/2026): đường OTA

Đã được duyệt. **Chưa biên dịch**: máy Windows này không có trình biên dịch C++ và không có WSL, còn dự án build trên VM Ubuntu. Mình giữ thay đổi nhỏ, không đụng chỗ nào mà test hiện có kiểm đếm lần gọi, kiểm cân bằng ngoặc và số học bằng script, và thêm `static_assert` để lỗi số học hiện ra ngay khi build. Phải build và chạy test trên VM trước khi coi là xong.

| Mã | Đã sửa gì | File | Trạng thái |
| --- | --- | --- | --- |
| B3 | Thêm lệnh `sbk-edge-ota-transfer --track discard <root> <job>`: mở staging dưới owner lock, dùng `reconcile`, gọi `discard()` có sẵn rồi ghi outcome `missing` vào bản ghi transfer (nếu không, `status` vẫn báo thành công). Bị từ chối khi tiến trình khác đang giữ artifact | `apps/update-agent/ota_transfer_main.cpp` | Viết xong, chưa biên dịch. Chưa tự dọn khi job bị từ chối |
| R29 | Reserve dung lượng tính từ filesystem chứa staging: 5%, từ 1 đến 32 MiB (`staging_reserve`), dùng cho `stage`, `status`, `require_ready`, `discard` | `ota_transfer_main.cpp`, `ota_ingress.hpp` | Viết xong, chưa biên dịch. Chưa `fallocate` |
| R30 | `fsync` mỗi 8 MiB trong `import_stream`, dùng lại `state_->sync`. Test hiện có dùng artifact nhỏ nên không chạm ngưỡng này | `platform/linux/src/ota_staging.cpp` | Viết xong, chưa biên dịch |
| R28 | Phần thời gian: `fetch` dùng tổng ngân sách theo kích thước gói (`transfer_budget`: tối thiểu 5 phút, tốc độ tối thiểu 128 KiB/s, tối đa 1 giờ), curl timeout lấy từ window. Gói 300 MiB được 2.401 giây thay vì 300 | `ota_transfer_main.cpp`, `ota_ingress.hpp` | Một phần. **Chưa có resume**: gói bị ngắt vẫn tải lại từ đầu |
| R36 | Thêm `bundle-formats=verity` vào `system.conf` của daemon trên target (khớp mọi cấu hình host); ghi chú trong tài liệu rằng statusfile trên `/run` chỉ dành cho LAB | `packaging/ota/qemu-rauc-system.conf`, `docs/development/ota-rauc-target.md` | Xong |

Kiểm tra đã làm: cân ngoặc và dấu ngoặc của ba file C++ đã sửa; tính lại bằng Python các giá trị ngân sách thời gian và reserve (khớp 6 `static_assert` thêm vào `ota_ingress.hpp`); đối chiếu test staging hiện có để chắc ngưỡng 8 MiB không đổi số lần `sync` mà test đang đếm.

**Những mục chưa sửa và lý do:**

| Mã | Vì sao chưa sửa | Cần gì để làm tiếp |
| --- | --- | --- |
| B2 | Không phải lỗi một dòng. Contract kênh xác nhận v1 cố ý bắt `rollback_permitted == false` (`confirmation_channel.cpp:80`) và trạng thái `needs_reconcile` là kết quả thiết kế; tài liệu ghi đây là giới hạn đang mở. Rollback thật cần Root thực hiện reboot và đổi slot, tức là contract v2, cộng kiểm trên board. Ở image Horus, `horus-boot-health` vẫn tự reboot và bộ đếm U-Boot trả về slot cũ cho lỗi mức OS (đã cải thiện ở đợt 1); lỗi mức ứng dụng thì chưa nối vào đó | Quyết định: ai thực hiện rollback khi `rejected`? Đề xuất: Root ghi intent rồi reboot có kiểm soát, có giới hạn số lần |
| R31, R32 | Là chính sách tương thích (`minimum_version`, `allowed_fallbacks` so với `previous` hay `running`). Không đọc được ngữ nghĩa `current`/`fallback` của cặp slot từ mã đủ chắc để đổi; sửa sai có thể chặn nhầm hoặc cho phép nhầm bản cài | Chủ contract xác nhận cặp `fallback` là slot sẽ bị ghi đè hay slot đang chạy; thêm test cho `allowed_fallbacks` |
| R33 | Cần đo thời gian verify trên RK3562 trước; nếu đúng vượt 30 giây thì mới thiết kế cache theo hash/inode | Đo trên board với 3 bundle cỡ thật |
| R34 | Liên quan bảo mật (mốc thời gian và thu hồi chứng chỉ); verifier native nằm ngoài phạm vi đã rà | Quyết định chính sách thời gian cho OTA |
| R35 | Thuộc patch U-Boot LAB; tài liệu đã ghi `redundant env` còn thiếu (`ota-boot-effect-gate-checkpoint.md:59`). Không sửa được nếu không có board và test mất điện | Giữ làm điều kiện chặn production; thêm test mất điện khi có board |
| R28 (resume) | Cần HTTP Range, giữ file `incoming` cùng offset và hash từng đoạn; đụng nhiều phần của chứng minh nhận dạng staging (`incoming` hiện bị xoá khi ngắt) | Thiết kế riêng, nghiệm thu bằng test ngắt giữa chừng |

**Cần làm trên VM Ubuntu:**

1. Build `sbk-edge-ota-transfer` và `ota_staging` (preset hiện dùng của dự án), chạy `ota_staging_test` và `release_files_test`; mình dự đoán không có lỗi biên dịch nhưng chưa chứng minh được.
2. Chạy thử `discard` và xem `status` sau đó trả `missing`, rồi upload gói mới thành công.
3. Mong muốn thêm test cho `discard` và cho `import_stream` với artifact lớn hơn 8 MiB (kiểm số lần sync); mình chưa thêm vì không chạy được.

## Đối chiếu lại ngày 12/12/2026

- **B1, B9 và đợt 1.** Kiểm cú pháp `pre-init.sh`, `bootctl.sh` và
  `boot-health.sh`, chạy `test_linux61_ab` trên Ubuntu VMware, đạt 4/4.
  `zz-horus-watchdog.conf` thắng drop-in cũ theo tên. `pre-init` đang
  đợi 300 giây rồi reboot. Điều kiện lỗi vĩnh viễn có thể lặp lại ở mỗi
  lần boot. Tiêu chí giới hạn số lần retry chưa có bằng chứng, cần chốt
  đường phục hồi phù hợp trước khi thay đổi trạng thái boot.
- **B2.** Kênh xác nhận v1 buộc `rollback_permitted=false`; owner trả
  `rollback_unavailable`. Giữ việc xử lý OTA cấp ứng dụng biệt lập với
  ca fallback boot-health LAB đã đạt trên Horus.
- **B4, B5 và R4.** Mã đang cách ly PTY sau lỗi frame và giữ nguyên
  cách ly trong suốt đời owner. Fixture DV01 đã yêu cầu hành vi này để
  tránh nhận nhầm phản hồi muộn. Mã polling dùng chung deadline 700 ms.
  Lỗi liên lạc khi đọc identity hiện được đưa về lỗi cấu hình.
- **B6, B7 và B8.** Đã thấy nhánh kết thúc IPC worker và Connector chỉ
  đếm lỗi, TimePolicyStore chưa có đường GC khi bị capacity, registry
  giới hạn số job và chỉ thu hồi theo nhánh rollover đủ điều kiện.
  Các ca hồi quy tương ứng cần chạy trước khi kết luận ở phạm vi runtime.
- **B10.** COM9 đang được dùng. Log prompt root cần đối chiếu với getty,
  boot flags và cách mở phiên console. Chưa có bằng chứng autologin.

### Phạm vi đề nghị cho đợt Runtime tiếp theo

Gộp B4, B5 và R4. Dự kiến sửa `libs/protocols/modbus/src/pty_rtu_pool.cpp`,
header của `PtyRtuPool` nếu cần báo trạng thái cho owner, và
`apps/runtime/device_polling.cpp`. Cập nhật fixture `tests/qemu/dv01-rtu-lab.cpp`,
`tests/integration/runtime_polling_test.py` và tài liệu kỹ thuật liên quan.

- Giữ lớp cách ly phản hồi muộn. Phục hồi chỉ khi owner có phiên transport
  mới đã xác minh hoặc điều kiện reset phiên đã được chứng minh với adapter
  tương ứng. Có backoff hữu hạn và health rõ khi phiên cũ còn bị cách ly.
- Giữ trần cho một chu kỳ polling. Kiểm ngân sách transaction và thời gian
  truyền theo baud, kích thước frame trước khi gửi. Timeout identity là
  lỗi liên lạc. Identity đọc thành công nhưng sai mới là lỗi cấu hình.
- Giữ schema cấu hình, wire IPC, snapshot identity, config v1 và quyền
  sở hữu bus. Nghiệm thu native với PTY hai bus, phản hồi muộn không được
  tái dùng, recovery sang phiên mới, profile 9600 có nhiều block và cả hai
  trường hợp identity. Chạy DV01 60 thiết bị trong QEMU sau khi native đạt.

B6, B7/B8 và chính sách B2/B9 sẽ dùng kế hoạch và ca nghiệm thu riêng vì
đụng vòng đời IPC, quyền xóa dữ liệu hoặc boot state.

### Kết quả và phạm vi đã xác minh trên Ubuntu VMware

| Mã | Kết quả | Bằng chứng hoặc điều kiện còn mở |
| --- | --- | --- |
| B1, B9, R41, R42, R43, R45, R50 | Script và công cụ Horus đạt native | Ba script qua `sh -n`. 61/61 ca Python đạt, gồm các ca A/B đã chạy riêng. Watchdog và lỗi boot trên firmware mới cần kiểm trực tiếp trên Horus. |
| B3 | Sửa báo nhầm `staged` sau khi đứt quãng thao tác discard | CLI trước sửa tái hiện `status=staged` với `require-ready=missing`. Sau sửa, cả hai trả `missing` và upload job kế tiếp thành công. 29/29 ca staging đạt. Tự dọn theo kết quả cài còn mở. |
| R28, R29, R30, R36 | Build OTA native đạt | Giữ retry từ byte 0 theo RL10. Release verifier đạt 51 ca và bỏ qua 4 ca yêu cầu mount. Chưa chạy lại ký/cài OTA từ thay đổi đợt này. |
| B4, B5, R4 | Đạt native và QEMU ARM64 | PTY hai bus xác nhận không gửi nếu thiếu ngân sách, chặn phản hồi muộn và phục hồi khi có phiên mới. Native process xác nhận ba block 325 ms. Fleet native 1/32/33/60 đạt. QEMU đạt apply, cold reopen và rollback, gồm tương thích v1 và đọc lại đủ 60 inverter sau timeout. |
| B6, B7 | Đã sửa và đạt native | Connector thay phiên IPC đọc có giới hạn. TimePolicy chỉ thu hồi generation hết tham chiếu. Chi tiết ở checkpoint bên dưới. |
| B2, B8, B10 | Còn mở | B2 cần quyết định contract rollback tầng ứng dụng. B8 cần xác định tập job có thể thu hồi cùng các tham chiếu OTA. B10 cần COM9 để kết luận nguồn prompt root. |

Đã đối chiếu SHA các file sửa giữa Windows và bản build VMware. Ba boot
QEMU thoát mã 0. Build ARM64 dùng toolchain và linker adapter riêng của
VMware. Các script shell dùng LF trong bản sao kiểm thử. Hai archive
đã xác minh SHA-256 trên Windows. Đã giải phóng 4.401.823.744 byte tệp tạm
do lượt kiểm tạo trên VM sau khi xác nhận QEMU dừng.
[Bằng chứng native](../../build/evidence/source-review-20261212/native-evidence.tar.gz)
và [bằng chứng QEMU](../../build/evidence/source-review-20261212/qemu-evidence.tar.gz).

### Phạm vi đã duyệt cho B6 và B7

- **B6.** Sửa vòng đời client đọc tại `apps/connector/main.cpp` và
  `apps/connector/time_client.hpp`. Dùng cờ lỗi của owner IPC để rút
  snapshot, đóng và tạo lại một session khi lỗi có thể phục hồi. Hết số
  lần thử hoặc gặp lỗi clock không thể phục hồi thì dừng Connector với
  mã lỗi cho supervisor xử lý. Giữ schema và ACL hiện tại. Test process
  ca trả lời lỗi, clock tạm lỗi, lỗi kéo dài, restart Runtime và quality
  IEC104 trong lúc mất nguồn, với giới hạn backoff và không replay control.
- **B7.** Sửa `apps/manager/time_policy_store.cpp` và test store đang có
  theo mẫu `PollingConfigOwner`. Chỉ thu hồi generation đủ điều kiện khi
  owner ở trạng thái ready. Cho phép tối đa một lần lưu lại dưới cùng
  deadline, expected revision và operation ID. Test lưu 100 lần, giữ
  generation active/confirmed, reopen, conflict và lỗi sync trong GC.
  Cơ chế này dùng schema và transaction hiện tại. Việc thu hồi job trong
  branch registry cần kiểm riêng tập job có thể xóa và các tham chiếu OTA.

Native baseline `iec104-connector-ipc-process` và `ipc-query-process`
đạt 2/2. Hai test này chưa kiểm vòng đời sau lỗi fatal trên Connector.
Ca `RetentionCapKeepsFourGenerationsAndDoesNotDeleteToMakeSpace` đạt và
xác nhận chính sách hiện hành trả `capacity` ở lần lưu tiếp sau khi đủ
bốn generation trước bản sửa B7.

### Checkpoint B6 và B7 trên Ubuntu VMware

- **B6.** Connector rút snapshot khi worker chết, giữ bộ kiểm clock và
  chống replay qua các phiên, rồi tạo mới tối đa bốn lần. Test process
  quan sát IEC104 INVALID khi mất clock, mẫu mới sau khi phục hồi và
  nhận epoch mới sau restart Runtime. Lỗi clock kéo dài và lỗi time
  namespace đều thoát mã 1. Runtime 256 MiB có thể giữ session cũ 5 giây,
  và Connector chờ theo nhịp đọc. Ca IPC process đạt thêm ba lượt lặp.
- **B7.** Save khi đầy chỉ thu hồi generation hết tham chiếu dưới cùng
  khóa owner, sau đó thử đúng một lần với cùng revision, operation ID
  và deadline. Test lưu 100 lần, giữ active, confirmed, pin và applied,
  quota vẫn đầy khi cả bốn generation đều được giữ. Lỗi fsync và stop
  giữ binding/journal cũ cho đến khi xác minh lại.

Native tổng **244/244 ca**, gồm 3 process, 9 TimeClient, 32 IPC Query,
25 TimePolicyStore, 27 TimeOwner và 148 FileConfigStore. Đối chiếu SHA
của 10 file sửa giữa Windows và bản build trong guest. Đã xác minh
archive và dọn 1.799.307.264 byte build/test tạm trên VM.
[Bằng chứng native](../../build/evidence/review-b6-b7-20261212/native-evidence.tar.gz).

### Checkpoint B8 trên Ubuntu VMware

CP0 tái hiện quota bốn job. CP1–CP2 native đạt **318/318 ca**, gồm chín
ca B8 và 13 ca IPC trong namespace UID/GID 0. Đường B8 chỉ lấy lại quota
sau khi Root chốt dấu hủy, Manager xác minh thư mục thật đã vắng và commit
registry. Đã kiểm crash/reopen, đích đổi inode, mất lease, fallback còn giữ,
reset cũ, Root job record và chặn replay. Job thứ năm reserve và prepare
được bằng ID mới. B2 và B10 để sau.

B8 đã kiểm xong phần native. OTA triển khai chưa bật B8 vì còn cần adapter
production cho boot/effect/archive và xác minh cặp reader đã ký.
[Hành vi và giới hạn](../development/config-branch-manager.md#b8--thu-hồi-job-ota-chưa-phát-effect) ·
[Bằng chứng native](../../build/evidence/review-b8-20261212/native-evidence.tar.gz).

### Tiến độ CP3 B8 trên Ubuntu VMware

Đã nối đường quan sát chỉ đọc của Root cho reservation, boot/NOR và archive
trong trial helper LAB, cùng bộ đọc ELF note B8 của Root và Manager. Native
tập trung đạt **37/37 ca**. B8 còn mở vì transaction đóng reservation và
source hold trước effect cùng fence qua signed startup chưa hoàn tất. Chưa
ký ảnh hoặc thử rollback CP3. B2, B10 và board thật để sau.
[CP3](../development/b8-ota-branch-abandonment-cp3-plan.md#checkpoint-native-ngày-12122026) ·
[Bằng chứng](../../build/evidence/review-b8-cp3-20261212/native-evidence.tar.gz).

Checkpoint tiếp theo đã đóng hai reservation và source hold trong
composition native, thêm worker Manager và cổng startup LAB. Lượt cuối
đạt **13/13** ca đóng và **29/29** ca reader/nguồn Root. B8 còn mở ở bước
ghi exact inode của thư mục đích từ Manager đã hạ quyền sang Root, rồi cần
kiểm hai slot đã ký qua rollback. [Kết quả CP3](../development/b8-ota-branch-abandonment-cp3-plan.md#bằng-chứng-native-cho-lệnh-đóng-và-startup).

Đường giữ lịch sử đã xác minh ba job committed qua cùng chuỗi metadata.
Bộ kiểm Ubuntu VMware cuối đạt **57/57** publication, **13/13** ca đóng,
**30/30** ca reader và worker, cùng **15/15** ASan/UBSan theo phạm vi. B8
ở checkpoint này còn chờ native prepare qua hai process và rollback hai reader đã ký.
[Bằng chứng cuối](../../build/evidence/review-b8-history-20261212/native-evidence.tar.gz).

Checkpoint B1 sau đó đã kiểm Root ghi đúng bốn inode của Manager UID/GID
21001 và hai reader đã ký qua rollback B → A0. Registry, index và raw slot
giữ nguyên khi đọc lại. B8 CP3 còn mở để kiểm dấu hủy, quota và chống
replay qua rollback/cold reopen. [Bằng chứng B1 và rollback](../../build/evidence/review-b8-prepare-20261212/signed-B1-reader-rollback.tar.gz).

Ngày 13/12, xác nhận thật B1 và cold reopen đã đạt trên QEMU Ubuntu
VMware. Root nhả nguồn, cold reopen đọc lại cùng branch và giữ hai ảnh
slot đã ký. B8 còn mở ở ca dấu hủy, replay và nhả quota xuyên hai slot.
[Bằng chứng xác nhận và cold reopen](../../build/evidence/review-b8-cp3-20261213/confirmed-cold-b1.tar.gz).

A2 đã ghi receipt `cancelled` và nhả staging qua owner thật. Root từ
chối bước recheck trước transaction. Readback sau replay journal trên
một bản sao cho thấy source hold còn hiệu lực, registry còn hai job và
index chỉ có pin prepare cho A2. Hai ảnh đã ký giữ nguyên, NOR chỉ đổi
lượt boot của B từ 3 về 2. B8 còn mở ở dấu hủy Root, replay và nhả quota.
[Bằng chứng A2](../../build/evidence/review-b8-cp3-20261213/a2-discard-root-recheck-20261213.tar.gz).

Cohort chẩn đoán ký lại đã tái hiện lần từ chối ở `b8_signed_pair`, mã
`window_closed`, lúc operation tổng còn 25.822 ms. Native đạt 31/31.
Post-replay journal xác nhận quota và source hold A2 còn hiệu lực. B8
còn mở đến khi qua cổng cặp ảnh, replay và nhả quota.
[Kết quả cohort chẩn đoán](../../build/evidence/review-b8-cp3-20261213/qemu-guard-checkpoint.tar.gz).

Cohort mới chụp lại cặp ảnh sau I/O đã qua ca đóng A2. QEMU xác nhận dấu
hủy hoàn tất, thu hồi hai reservation Root và nhả một chỗ quota. Replay
A2 bị từ chối trên B1. Hai slot đã ký đọc lại cùng dấu hủy và registry sau
chuỗi B → B → A. B8 còn mở cho ca signed fallback reader cũ, quota chạm
trần/job thứ năm và replay trực tiếp trên slot còn lại.
[Kết quả A2 trên cohort mới](../../build/evidence/review-b8-cp3-20261213/b8-pair-qemu-checkpoint.tar.gz).
