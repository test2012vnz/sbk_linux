# MX06 CP0–CP2 · Phân tích lệch công suất PV theo nhóm trên dữ liệu live

Ngày 10/12/2026. Phạm vi trình duyệt là backend MX06 trong LAB native trên
Ubuntu VMware. Dùng snapshot từng inverter đang có trong RAM để so sánh
công suất phát giữa các thiết bị cùng điều kiện. Đầu ra là kết quả hiện
tại kèm lý do, đọc được từ fixture LAB. Database, lưu bền, board thật và
OP01 để sau. Mốc này không cần deploy Web, cloud hay connector mới.

## Rà roadmap

| ID | Quyết định sau MX05 LAB |
| --- | --- |
| **MX06 · Phân tích PV theo rule** | Ưu tiên. Khớp GAP07 và MKT-T06. Dùng lại canonical point DV03, SG33CX/DV04, fleet PTY DV01 và `DevicePolling`. So sánh công suất tức thời theo công suất lắp đặt và nhóm. Có thể nghiệm thu phần live độc lập trong RAM. |
| MX04 · Thiết kế Q/PF tại PCC | Phương án kế tiếp nếu cần chốt một spike. Có thể làm simulator và chốt contract/plan HIL trên VMware. Readback/effect trên thiết bị thật thuộc mốc triển khai sau spike. |
| MX03 · Inventory DI/DO/AI/CAN | Có thể chuẩn bị schema/resolver với mock. Adapter thật, phép đo điện và hành vi driver vẫn cần phần cứng phù hợp. |
| MX01 / OP06 · Commissioning | Có thể chuẩn bị preflight với fixture. Luồng đầy đủ còn scan, topology và gate shadow/enable. |
| NB02, MX09, RL10 | Outbox và ledger đầy đủ có gate lưu bền/reboot. RL10 LAB đã đạt, còn backend phát hành và board. Giữ các mốc này theo lịch riêng. |

[Roadmap MX06/GAP07](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#175-backlog-bổ-sung-từ-nghiên-cứu) ·
[DV01 Manager → Runtime](dv01-rs485-60-cp2-plan.md#kết-quả-trên-ubuntu-vmware) ·
[Hợp đồng polling hiện có](manager-runtime-polling.md).

## Đầu vào, đầu ra và ranh giới

1. **Runtime giữ quyền sở hữu bus.** Dùng `DeviceSnapshot` immutable đã
   có trong `DevicePolling`, đọc `ac.active_power.total` theo `PointKey`
   đã bind và chuyển W thành kW. Dùng positive-generation convention của
   binding PV đã validate. Đọc tuổi/quality theo timestamp mẫu gốc. Dùng
   một thời điểm capture chung để kiểm tuổi và skew. Match device ID,
   identity generation, Runtime epoch và scope cấu hình trước khi so
   sánh. `EvnProjection` hiện tổng hợp site và báo cáo DV01 xuất từng máy
   trong LAB. Ghép ở capture per-device để giữ metadata, không tách một
   transport hay suy riêng từng máy từ tổng site.
2. **Nhóm và công suất lắp đặt là metadata của fixture.** Dùng khai báo
   startup LAB có version, tối đa 60 mục để khớp trần DV01 LAB, bind theo
   ID logic và revision cấu hình đang chạy. CP2 dùng polling v1 đủ cho
   fixture nhỏ và CP1 kiểm trần evaluator. Metadata mỗi inverter gồm ID,
   nhóm so sánh và công suất DC lắp đặt `kWp` dương, có nguồn gốc. Nhóm
   khai báo riêng cho các dàn cùng định hướng, điều kiện chiếu sáng và
   cấu hình tương đương. Không suy `kWp` từ model, công suất AC định mức
   hoặc từ giá trị lớn nhất đã đọc. Dữ liệu fixture có thể đặt trong `/tmp`
   khi chạy. Không thêm trường vào polling v1/v2 hoặc site schema.
3. **Kết quả chỉ mô tả chênh lệch.** Tính `kW/kWp` của từng inverter, rồi
   so với median của các peer hợp lệ cùng nhóm, không gồm inverter đang
   xét. Ghi kW, kWp, tỷ số, reference, số peer dùng và lý do loại. Thử
   với ngưỡng cấu hình LAB đã pin, ví dụ tối thiểu 3 peer, median tối
   thiểu 0,20 kW/kWp và chênh lệch tương đối lớn hơn 20%. Tách trạng thái
   `unavailable`, `excluded`, `within_threshold`, `deviation`. Kết quả
   lệch là tín hiệu để kiểm tra, chưa xác định nguyên nhân hỏng. Không
   tạo ACK, lệnh điều khiển hoặc event lịch sử.
4. **Chặn kết luận khi thiếu điều kiện.** Mẫu stale, sentinel, thiếu,
   không hữu hạn, sai binding hoặc lệch thời gian không đi vào median.
   Mẫu 0 GOOD giữ nguyên 0. Khi reference đủ cao và các điều kiện còn lại
   đạt, 0 có thể là lệch. Khi reference quá thấp hoặc peer thiếu,
   không kết luận. Curtailment có hiệu lực và maintenance loại inverter
   khỏi cả phía được chấm và tập tham chiếu. Thiếu trạng thái giới hạn
   đáng tin cậy thì báo unavailable. Chỉ dùng bằng chứng đúng device,
   epoch/revision, còn hạn và có thời điểm phù hợp mẫu. Capability, lệnh
   accepted/dispatched hoặc một giá trị site aggregate không chứng minh
   inverter đang hoặc đã hết bị giới hạn.

Profile SG33CX hiện có điểm công suất AC, chưa map điểm MPPT mặc dù
canonical catalog đã có các ID MPPT. Polling hiện tại cũng chưa cung cấp
trạng thái giới hạn phát được xác minh cho từng inverter. CP2 dùng **số
đo Modbus đọc thật từ simulator** và trạng thái curtailment/maintenance
**do fixture LAB cung cấp độc lập**, ghi provenance riêng trong report.
Khi không bật fixture thì thiếu trạng thái và evaluator trả unavailable.
MPPT dùng snapshot canonical tổng hợp trong unit fixture để kiểm đường
thiếu kênh và sai lệch giả lập nếu có đủ đầu vào. Đọc MPPT thực, tính PR
từ bức xạ, xác nhận effect curtailment ở production và chẩn đoán nguyên
nhân cần scope riêng. Không thêm mapping thanh ghi suy đoán.

## CP0–CP2 trên Ubuntu VMware

| Mốc | Việc triển khai và kiểm | Điều kiện đạt |
| --- | --- | --- |
| **CP0 · Contract và đường lấy mẫu** | Rà `DeviceSnapshot`, `DevicePolling`, profile SG33CX và các dữ kiện control có sẵn. Pin fixture, max age/skew, ngưỡng và metadata. So hành vi probe DV01 và baseline `runtime-device-polling-process` khi input cũ còn khớp. Xác minh cách tạo một capture có cùng scope cấu hình. | Có sơ đồ input nào do Runtime đọc, input nào do fixture cấp, bảng công thức/lý do, oracle mẫu và nguồn hash. Mọi input chưa đủ để chẩn đoán được khai báo rõ. |
| **CP1 · Evaluator native thuần** | Implement evaluator đồng bộ C++20 nhận immutable view và `now`, có test vector xác định. Kiểm normalized ngang nhau dù kWp khác, lệch thật, giá trị 0 hợp lệ, đủ/thiếu peer, nhóm khác, thấp sáng, ngưỡng đúng biên, stale/missing, NaN/Inf, skew, sai/trùng ID, invalid kWp, sai epoch/revision và curtailment/maintenance. Đo 1/5/60 mục, kiểm giới hạn 61 và không tăng trạng thái theo số lần chạy. | Unit pass, kết quả và lý do khớp oracle. Mẫu không hợp lệ cũng không ảnh hưởng kết quả của peer khác. Dữ liệu hợp lệ chấm đúng và không phát trạng thái dựa trên sample cũ. |
| **CP2 · Runtime polling qua PTY** | Dùng `sbk-edge-ipc-lab serve-256mib-polling` và Modbus RTU PTY với 5 Unit ID trên một bus, 4 máy cùng nhóm và 1 máy khác nhóm. Runtime tự đọc SG33CX. Capture evaluator trong cùng đường owner, view LAB opt-in xuất mỗi lượt có giới hạn. Kịch bản các mức W, sentinel, gián đoạn/recovery, bật/tắt curtailment fixture, restart Runtime và hồi quy probe OFF. Native Debug trước, thêm Release smoke và ASan/UBSan tập trung nếu boundary vừa đổi. | Trace nguồn có exact device/config/runtime identity, W đo được và oracle. Nhận đúng inverter lệch, loại máy đang giới hạn hoặc thiếu dữ liệu, giá trị về đúng khi phục hồi. Restart dùng epoch mới, output bắt đầu unavailable tới khi dữ liệu đủ. Polling và telemetry EVN hiện có qua hồi quy. |

Ví dụ đối chứng CP1/CP2. A, B, C, D cùng nhóm, E ở nhóm khác. Ba peer
A/B/C có cặp `kWp → kW` là `10 → 8`, `20 → 16`, `40 → 32`, cùng tỷ số
`0,80`. D có `20 → 10`, tỷ số `0,50`, thấp hơn reference `37,5%`.
D được đánh dấu lệch. Khi fixture xác nhận D đang chịu giới hạn phát, D
bị loại khỏi so sánh. Khi D trở lại `20 → 16` và có mẫu mới đúng scope,
kết quả trở lại trong ngưỡng. E không được thêm vào reference của nhóm A.

## Phạm vi dự kiến sau duyệt

- `libs/analytics/` và đăng ký target trong root `CMakeLists.txt` cho
  evaluator và public header `include/sbk_edge/analytics/`. Target chỉ
  cần domain/build options. Giữ độc lập với database, giao tiếp mạng và
  cơ chế cấu hình persistent.
- `apps/runtime/{device_polling.cpp,ipc_lab.cpp}` và header
  `apps/runtime/include/sbk_edge/runtime/device_polling.hpp` cho capture
  chỉ đọc và đầu ra opt-in LAB. Fixture mới dùng lại simulator fleet ở
  `tests/qemu/dv01-rtu-lab.cpp` dù chạy native. Giữ nguyên mode fleet cũ.
- `tests/unit/analytics/`, `tests/integration/mx06_pv_live_test.py` và
  `tests/CMakeLists.txt` cho unit và process test mới. Dùng `ctest -N`
  trước khi chọn, chạy unit MX06 và `runtime-device-polling-process` khi
  các option RTU/TCP và dependency tương ứng đã bật. Ghi tên/lệnh thật
  sau khi target được đăng ký.
- Tài liệu kỹ thuật và `SESSION.md` đi cùng từng checkpoint. Giữ IPC
  công khai, EVN register/IOA, polling v1/v2 và profile đã phát hành.
  Cấu hình thiếu block LAB dùng hành vi cũ. Không cần migration.

Lưu report từng ca với hash source, config, profile, simulator, binary và
toolchain, thước đo burst, stdout/JUnit và giới hạn chưa kiểm. Dùng scratch
riêng. Sau khi lưu và so checksum, dọn tệp chuyển, PTY/fixture và output
tạm đã dừng, giữ cache incremental. QEMU, nếu cần khi có thay đổi ABI
ngoài phạm vi này, có kế hoạch riêng. CP2 đạt thì ghi **MX06 live LAB**;
đối chiếu riêng gate MKT-T06 và phần MPPT/control production trước khi
gạch ID đầy đủ. Lượt này chỉ lập kế hoạch và chưa sửa mã hay chạy test.
