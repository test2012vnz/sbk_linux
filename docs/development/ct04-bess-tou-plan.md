# CT04 Điều phối BESS và lịch TOU

Mốc QEMU tiếp theo dùng ARM64 256 MiB, tối đa hai Ethernet WAN/LAN và EH12 qua Modbus TCP. Mục tiêu là đánh giá đề xuất sạc/xả, đổi chiều qua 0 W và giữ giới hạn trong điều kiện mất feedback, lệch giờ hoặc mất owner. Tích hợp ghi thật và bench sẽ có evidence riêng trên board đã chọn.

## CT04.1 Lịch TOU thuần

- Thêm evaluator trong `libs/control` với tối đa 16 cửa sổ, ID ổn định, mask từ thứ Hai đến Chủ nhật, giờ địa phương và khoảng mở ở cuối. Dùng UTC từ time provider và offset phút của công trình để đối chiếu Aster. Kiểm cấu hình trùng ID, giờ sai, đoạn chồng nhau và cửa sổ qua nửa đêm/cuối tuần. Giữ hành vi ngoài lịch theo mode theo chiến lược hoặc idle. Dữ liệu giờ chưa tin cậy trả trạng thái riêng.
- Gắn output với revision chính sách và clock generation. Khi RTC bất định hoặc time provider phát hiện clock step, ngưng phát lệnh từ lịch tới khi provider trả view tin cậy mới. Deadline thực thi vẫn dùng monotonic. Không đổi schema site ở checkpoint này. DST và IANA zone sẽ dùng time service khi nối cấu hình vận hành.
- Golden đối chiếu Aster cho lịch thứ Hai 08:00–09:00 UTC+07, biên loại trừ 09:00, cửa sổ Chủ nhật qua thứ Hai, lệch phút dương/âm, lịch 0 W, overlap và giờ chưa đồng bộ.
- `TouSchedule` kiểm cấu hình lúc tạo và giữ tối đa 16 cửa sổ trong mảng. Cấu hình offset nhận ±840 phút và mốc UTC từ 2000 tới trước 2100 như Aster. Giữ bước 100 W, biên công suất ±1 GW và phút địa phương 0–1.439. Lịch bật cần ít nhất một cửa sổ bật. Cửa sổ kết thúc ở 00:00 dùng giá trị 0 và giữ biên kết thúc loại trừ.

## CT04.2 Phân bổ và bảo vệ

- Dùng `StorageFeedback` DV05 theo binding và age để quyết định PCS đủ điều kiện. Áp SOC min/max, mức công suất động BMS, capability/config và ngân sách PCC/PV trước khi chia tổng mục tiêu cho các PCS hợp lệ. Charge âm, discharge dương. Lịch sạc không được lấy thêm công suất lưới khi tắt quyền grid charge. Giới hạn anti-export và Solar ceiling của CT03 tiếp tục giữ theo từng kênh.
- Chuẩn hóa theo bước công suất của profile và giữ tổng đã chia trong target và headroom. Phân loại phần chưa phân bổ để chẩn đoán thiết bị fault, cần chuyển chiều hoặc chưa có dữ liệu. Duy trì một context runtime trên từng binding, không tự gom target vào PCS đang lỗi hoặc mất lease.
- Khi cần đảo chiều và profile yêu cầu trung gian, đầu tiên đề xuất 0 W. Chỉ mở chiều mới khi trace đúng owner, binding và command ghi 0 W đã có readback và mẫu 0 W hợp lệ đến sau đó. Mất quyền/đổi revision/feedback stale chặn đề xuất. Chỉ phát mới khi có mẫu mới cùng scope. Rule này dùng `CommandArbiter` và `StorageCommandTrace` làm nguồn bằng chứng.
- Giới hạn mỗi PCS theo min của capability, BMS, SOC và số bước W trọn vẹn. Chia theo capacity còn dùng được và phân phần dư theo device ID để có kết quả ổn định. Giữ ngân sách site độc lập với ngân sách mỗi thiết bị. Budget charge-only-từ-PV lấy từ composition đã cân bằng phụ tải và input fresh. Nếu dữ liệu site không đủ thì proposal mới bị chặn.
- Đầu vào ngân sách phân biệt hạn sạc tổng, phần cho phép sạc từ PV, phần dư của chiến lược load-first và hạn xả theo PCC. TOU phải còn đúng policy revision và clock generation. Guard đổi chiều giữ một intent 0 W trong cùng lease, xác nhận qua kết quả effect gắn sequence từ `StorageCommandTrace` và kiểm lại `CommandArbiter`. Sau bằng chứng 0 W, đề xuất chiều mới phải dùng một snapshot mới hơn snapshot đã xác nhận.

## Kiểm thử

- CP1 native cho lịch, loss/recovery, biên SOC, giới hạn BMS/PCC, budget và đổi chiều. Dùng sanitizer tập trung khi có chuyển đổi W hoặc arithmetic thời gian mới.
- CP2 ARM64 chạy với snapshot EH12 thật từ simulator, kích lịch charge/discharge rồi fault/owner loss. Phân biệt đề xuất, claim, readback và effect từng ca, cùng IPC/WAN/LAN và số đo RAM. Lab mô phỏng hành động, chưa ghi thanh ghi lên thiết bị thật.

## Checkpoint CT04.1

Evaluator lịch đã đạt Debug **6/6** và ASan/UBSan **6/6** tại `build/evidence/ct04-native/`. Golden so với lịch Aster ở commit `e7dd23d1fc6d` dùng các ca UTC+07, biên 09:00, qua đêm Chủ nhật, đồng hồ mất tin cậy, idle và lịch overlap. Giữ tương thích fixed offset và độ phân giải W của Aster. Chưa nối dữ liệu giờ của service thật hay đưa lịch tới PCS. Phần phân bổ, đổi chiều và QEMU nằm ở CT04.2.

## Checkpoint CT04.2

- **Native Debug 19/19** gồm 7 ca BESS, 6 ca DV05 và 6 ca TOU. **ASan/UBSan 13/13** cho BESS và DV05. Evidence `build/evidence/ct04-native/`. Có kiểm hai chiều đảo dấu, số tổng điều phối tại biên int32, quota và làm tròn theo bước, SOC, thiết bị lỗi/không owner, binding và proof 0 W hỏng hoặc cũ.
- **QEMU ARM64 256 MiB, hai Ethernet** đạt 1/1, guest exit 0. Dùng cùng arbiter và transport owner EH12 với CT02. Lịch sạc −1.200 W được giới hạn còn −200 W theo ngân sách PV fixture. Từ PCS đang xả, lệnh 0 W được admit, claim, dispatch mô phỏng, readback FC03 và xác nhận qua FC04 sau **125,463 ms**. Readback đơn lẻ và việc tái sử dụng snapshot đã chứng minh 0 W đều bị chặn. Snapshot kế tiếp mới cho phép đề xuất sạc −200 W, thấy effect sau **125,487 ms**.
- Fault BMS và mất phản hồi health không ra setpoint. Lease cũ mất quyền công bố evidence. Clock chưa tin cậy và clock generation cũ đều bị chặn. Lịch xả 1.500 W sau phục hồi bị giới hạn **500 W** theo ngân sách PCC fixture và vẫn phải đề xuất 0 W trước chiều mới. Hồi quy CT01–CT03, IPC 40/40 mỗi dịch vụ, LAN 3/3, WAN phục hồi. RAM khả dụng thấp nhất **117.820/208.332 KiB (56,6%)**, swap 0.
- Evidence `build/evidence/qemu-arm64-ct04-bess-tou-256mib/`. Ngân sách PCC/PV trong probe BESS do fixture cấp. CT03 đo riêng đầu vào PCC/PV qua Modbus trong cùng guest. Nối budget vào composition Runtime, ghi thật và HIL còn phạm vi riêng. Source local tại `e0008b24c57d`, chưa commit/push.

[Technical lịch TOU](../architecture/tou-schedule.md) · [Technical BESS](../architecture/bess-dispatch.md) · [Lệnh chạy QEMU](../../tools/qemu/README.md#ct04-bess-và-tou) · [Feedback DV05](../architecture/storage-feedback.md) · [CT03](ct03-anti-export-solar-ceiling-plan.md) · [Kế hoạch northbound NB03](nb03-northbound-projection-plan.md).
