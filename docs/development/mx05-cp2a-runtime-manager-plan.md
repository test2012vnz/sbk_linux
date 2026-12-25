# MX05 CP2a · Runtime → Manager với cảnh báo trong bộ nhớ

Ngày 10/12/2026. Người dùng đã duyệt và CP2a đạt native. Dùng kết quả
[CP0–CP1 native](mx05-alarm-lifecycle-plan.md#kết-quả-cp0cp1-native-ngày-10122026)
làm baseline. Mục tiêu CP2a là chứng minh Runtime đọc SG33CX qua PTY,
Manager nhận telemetry qua IPC rồi mở, ACK và hết cảnh báo bằng lõi MX05.
Kiểm trên Ubuntu VMware bằng process native. Database, lưu bền, board thật
và OP01 để sau. API/Web thuộc CP2b.

## Luồng tích hợp

1. **Runtime giữ quyền sở hữu bus.** Dùng `sbk-edge-runtime-service` với
   polling v1 và một SG33CX mô phỏng. Manager dùng `QueryClient` gọi
   `Query::telemetry_snapshot`, lấy `EvnMetric::production_kw` từ
   `EvnProjection`. Đây là số đo công suất phát tổng theo kW. Dùng một peer
   LAB opt-in có quyền `telemetry_reader`, bộ key riêng do fixture cấp và
   cùng miền đồng hồ monotonic với Runtime. Bổ sung peer ở bootstrap của
   Runtime bằng tùy chọn tin cậy. Giữ thay đổi ở composition, dùng wire
   telemetry hiện hành. Tham chiếu cách `RuntimeTelemetry` của Connector
   dùng QueryClient, deadline hữu hạn và kiểm phiên bản của capture.
2. **Manager là owner duy nhất của cảnh báo.** Worker MX05 tuần tự poll,
   gọi `AlarmLifecycle` và xử lý ACK. RPC có deadline, chỉ một lượt poll
   đang chạy, nằm ngoài vòng lệnh và state lock ConfigOwner. Worker phát
   view bất biến gồm nguồn/quality/tuổi mẫu, Manager epoch, rule revision,
   occurrence active, ACK và transition gần nhất mỗi rule. Chọn một rule
   LAB dùng ngưỡng mở/hết **75/70 kW** và delay **1/2 giây**. Điểm xuất phát
   cho fixture native là Runtime lấy mẫu mỗi 200 ms, Manager poll mỗi
   200 ms với RPC tối đa 150 ms, tuổi trường tối đa 600 ms và `max_gap`
   800 ms. Pin thông số dùng thực tế trong report.
3. **Chỉ tính dữ liệu mới.** Kiểm đúng scope `runtime_epoch` và
   `site_revision`, sequence, `captured_at`, quality và thứ tự các
   timestamp của trường. Kiểm tuổi theo `oldest_sample_at` và giới hạn
   age chặt hơn của rule/capture. Dùng `newest_sample_at` làm thời điểm
   mẫu của lõi. Capture mới với cùng timestamp nguồn không xác nhận
   delay. Timeout, sai peer, Runtime chưa sẵn sàng hoặc trường thiếu/hết
   tuổi làm nguồn unavailable. Nếu đã có mẫu trước đó, dùng đúng cursor
   từng chuyển vào lõi để báo unavailable và hủy delay, không tạo mẫu 0
   hoặc sequence tổng hợp. Khi chưa có mẫu, hiển thị nguồn chưa sẵn sàng.
   Sau gián đoạn hoặc Runtime đổi epoch, mẫu mới bắt đầu lại delay còn
   dang dở. Occurrence và ACK đã có giữ nguyên khi Manager sống.
4. **ACK chỉ ở ranh giới LAB.** Harness lấy view qua `mx05-status` rồi
   gửi `mx05-ack` theo bộ `manager_epoch / rule_id / occurrence_id` qua
   pipe riêng của Manager LAB. Actor đến từ ngữ cảnh tin cậy đã provision
   ở startup, không nhận từ JSON lệnh. Unit test ghép worker kiểm ngữ cảnh
   có quyền và chỉ đọc. Queue lệnh hữu hạn với ngân sách đề xuất 8 slot.
   Kiểm deadline, Manager epoch và quyền ngay ở bước xử lý. Queue đầy
   hoặc request hết hạn trước xử lý bị từ chối và giữ nguyên trạng thái.
   Nếu mất phản hồi sau khi worker đã ACK, harness đọc lại view hoặc ACK
   lặp cùng bộ ID. Lần ACK đầu giữ nguyên actor và thời điểm. Khi Manager
   restart, tạo epoch mới, view bắt đầu rỗng và từ chối token ACK của
   epoch cũ ngay cả khi occurrence mới trùng số.

Rule/tham số và quyền được chọn khi dựng fixture. Bật maintenance cho
MX05 qua ngữ cảnh tin cậy của harness để kiểm hủy delay, giữ occurrence
và ACK hợp lệ. Revision rule cố định trong luồng process này. Thay rule
đã có ca riêng trong CP1. Dừng Manager đóng admission, dừng poll, xử lý
kết quả còn chờ theo deadline và reap worker trước teardown. View và
transition gần nhất chỉ ở RAM. Cấu hình polling LAB tiếp tục đi qua luồng
Manager hiện có.

## Ma trận native trên Ubuntu VMware

| Ca | Điều cần chứng minh |
| --- | --- |
| Normal → raise → ACK → clear | Dùng PTY peer trả SG33CX lần lượt **65 → 80 → 72 → 65 kW**. Runtime tự poll và phát telemetry thật, trace từ register tới `production_kw`. 80 kW đủ delay sinh một raise, 72 kW giữ occurrence đang mở, 65 kW đủ delay mới clear. ACK đúng ID giữ nguyên actor/thời điểm khi lặp. Lần mở sau có ID mới. |
| Capture lặp, timeout và quality lỗi | Adapter test dùng đồng hồ điều khiển được để kiểm capture mới nhưng mẫu cũ, `oldest_sample_at` hết tuổi, scope cũ, timestamp ngược và trường thiếu. Process test cho SG33CX trả sentinel khi đang đếm delay hoặc khi đã ACK. Báo unavailable, hủy delay, giữ occurrence đã mở. Sau hồi phục, chỉ mẫu mới tiến trạng thái. |
| Runtime restart và reconnect | Dừng Runtime khi cảnh báo đã ACK, giữ Manager sống. Quan sát mất IPC và giữ nguyên ID/ACK. Khởi động lại Runtime với epoch khác, thấy dữ liệu mới. Khi telemetry thấp đủ delay, clear đúng occurrence cũ. Kiểm bất kỳ candidate đang chờ cũng reset qua gián đoạn. |
| Manager restart | Dừng/reap Manager, chạy lại Manager và kiểm view mới trước khi có mẫu được phép raise. Khởi động lại luồng telemetry, khi vẫn cao phải có đủ delay mới raise. Gửi token ACK từ epoch cũ, phải bị từ chối và không ảnh hưởng occurrence mới. |
| Principal, quyền ACK và deadline | Peer status-only và key sai không lấy được telemetry. ACK với ngữ cảnh chỉ đọc, ID giả/cũ, deadline hết trước xử lý hoặc khi queue đầy không thay đổi state. Kiểm request lặp hoặc mất reply sau ACK chỉ ghi nhận một lần trong bộ nhớ. |
| Maintenance, isolation và teardown | Dùng hộp điều khiển LAB để bật/tắt maintenance, kiểm không tạo transition mới đến khi có mẫu mới đủ delay. Poll chậm hoặc ACK burst không chặn đường đọc Manager config. Opt-in tắt giữ hành vi hiện tại. Kết thúc các process và PTY trong ngân sách fixture. |

## Trình tự và phạm vi dự kiến

1. Pin source Windows/VM và baseline CP1. Lấy `manager-runtime-polling-process`
   làm đối chứng cấu hình và lifecycle nếu inputs còn khớp. Build native
   incremental một lượt cho nhóm target MX05, Manager LAB, Runtime
   service, key tool và PTY lab. Dùng CTest với regex nhóm mới, các ca lõi
   CP1 và hồi quy Manager–Runtime bị chạm. Lệnh CTest mới chỉ có sau khi
   đăng ký fixture. Dùng ASan/UBSan hoặc TSan cho worker/queue có thay đổi
   tại mốc kiểm tích hợp native.
2. Đề xuất scope source ở `apps/manager/observability/` cho adapter và
   worker MX05, `apps/manager/config_ipc_lab.cpp` cho bootstrap/trusted
   pipe, `apps/runtime/managed_main.cpp` cho peer LAB và đăng ký target
   trong `apps/manager/CMakeLists.txt`, `tests/CMakeLists.txt`. Nếu cần cho
   root build link lõi khi OP02 OFF, dùng lại định nghĩa target
   `sbk_edge_alarm_lifecycle` từ `libs/observability/CMakeLists.txt` qua
   một phần CMake chung tách khỏi dependency journal. Hồi quy nhánh build
   MX05 bật riêng và nhánh opt-in tắt.
3. Thêm fixture `tests/integration/mx05_runtime_manager_test.py`. Tái dùng
   setup Manager/Runtime từ các ca polling hiện hành. Ở
   `tests/qemu/dv01-rtu-lab.cpp`, dùng lại `Simulator`/peer của DV01 qua
   mode cho Runtime ngoài process, thêm điều khiển PV W và sentinel theo
   fixture. `serve-control-limits` hiện tự mở reader, còn `serve-simulators`
   chưa nhận điều khiển mức PV. Mode CP2a cần SG33CX trả ổn định ở mỗi mức
   cho tới khi harness đổi, giữ các mode cũ. Runtime là Modbus master duy
   nhất, mở đầu PTY slave. Simulator giữ đầu PTY master để trả thanh ghi.
4. Lưu report theo từng ca có boot/epoch, capture, oldest/newest, quality,
   kW, timestamps raise/ACK/clear, độ sâu queue và exit code. Pin hash
   binary, source, fixture, toolchain và so đúng đơn vị. Dùng scratch
   riêng, bảo vệ key của fixture, archive log đã bỏ thông tin nhạy cảm,
   kiểm checksum rồi dọn tệp chuyển/scratch. Giữ cache incremental.

**Đạt CP2a khi** worker Manager quan sát được telemetry Runtime thật qua
IPC, đúng chuỗi raise/ACK/clear và đủ ca mất dữ liệu, restart, quyền, tải
và teardown ở native. Bằng chứng ghi rõ phần trạng thái chỉ có hiệu lực
trong vòng đời process Manager. Khi đạt có thể gạch mốc **CP2a native**.

## Kết quả native

- Ubuntu VMware 22.04.5, x86_64, build và chạy native trong userland Ubuntu
  24.04.5 với GCC 13.3.0. Khi bật MX05 đạt 3/3 CTest gồm unit worker, ca
  Runtime–Manager–PTY thực tế và hồi quy polling. Khi tắt MX05 đạt 1/1
  hồi quy polling. Worker qua ASan/UBSan. Lõi qua lại 10/10 ca CP1 với
  source và fixture đã đối chiếu hash CP1.
- Chuỗi native 65 → 80 → 72 → 65 kW kiểm raise, ACK lặp, hysteresis,
  sentinel, maintenance và clear. Ca Runtime restart giữ nguyên ID, actor
  và thời điểm ACK. Mẫu mới sau reconnect đủ 2.001 ms mới clear trong lần
  đo. Ca Manager restart khi Runtime vẫn chạy bắt đầu rỗng và từ chối ACK
  của epoch cũ khi số occurrence trùng. Peer chỉ đọc status và key ngoài
  allowlist không cung cấp được telemetry. Worker từ chối lệnh chỉ đọc,
  quá deadline và vượt 8 slot. Các process kết thúc exit 0.
- Build từ snapshot VM `3a1c988` có trạng thái worktree riêng. Đối chiếu
  12 đầu vào Windows. Ghép đúng phần CP2a vào 5 tệp có baseline khác,
  giữ 7 đầu vào khớp từng byte sau chuẩn hóa LF. Archive có patch overlay,
  hash nguồn và binary, log, JUnit và trace process. Build gộp với phần
  OP02 đang có trên Windows chưa được kiểm ở checkpoint này.
- Đã so SHA-256 archive giữa hai máy và hash 20 tệp bên trong. Dọn các
  tệp chuyển và thư mục thử riêng khoảng 5,6 GiB, giữ cache native gốc.
  [Tổng hợp bằng chứng](../../build/evidence/mx05-cp2a-20261210/summary.json) ·
  [Archive](../../build/evidence/mx05-cp2a-20261210/mx05-cp2a-native.tar.gz) ·
  [Contract kỹ thuật](../architecture/mx05-ram-alarm-lab.md).
