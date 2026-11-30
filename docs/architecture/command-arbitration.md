# Arbitration của lệnh công suất

`CommandArbiter` trong [command_arbitration.hpp](../../libs/control/include/sbk_edge/control/command_arbitration.hpp) nhận intent đã qua bước xác thực và map quyền ở composition. Instance giữ trạng thái của một logical device và được gọi tuần tự bởi Runtime owner. Bảng ưu tiên dùng điểm lớn để thắng. Điểm 0 vô hiệu nguồn. Bảng CP1 là fixture; DEC02 quyết định bảng production trước khi nối các API ghi.

## Danh tính, quyền và hạn

- Target gồm Runtime epoch, device ID, config revision, identity generation và authority generation. Mỗi nguồn được cấp một lease tăng generation cho target đó. Activate và revoke đều kiểm target đầy đủ. Một lần disconnect đến muộn không thu hồi lease mới. Mọi nguồn cần được cấp lại lease khi target đổi.
- Mỗi lease giữ một high watermark command ID. ID khác 0 và tăng đều, timestamp dùng monotonic. Arbiter tiêu thụ ID đúng lease trước các kết quả expired, protection denied, priority conflict và dispatch busy. Sender cần phát yêu cầu mới với ID mới sau khi sửa điều kiện. Mốc deadline tính là expired.
- Composition cấp `PowerPermission` hiện tại gồm min/max W sau khi kiểm capability, mode và constraint. Range phải chứa target tại admission và claim. Permission bị thu hồi hoặc target vượt range khi refresh sẽ hủy ứng viên. Khi permission mở lại, ứng viên đã hủy không được tự khôi phục.

## Claim và cleanup

- Tối đa một intent active, một dispatch in flight và một slot O(1) mỗi nguồn. Khi chưa có dispatch in flight, ưu tiên cao hơn hoặc lệnh mới của đúng lease có thể thay intent active. Nguồn cùng ưu tiên từ lease khác không giành quyền. Arbiter không giữ hàng dự phòng để replay khi owner hết hạn.
- `claim()` giao intent active tối đa một lần. Lệnh khác bị chặn trong khi adapter còn chưa hoàn thành hoặc chưa xác nhận hủy. Revoke lease, đổi target và hết deadline thu hồi active nhưng vẫn giữ gate in flight.
- `complete()` chỉ mở gate cho receipt khớp toàn bộ intent sau khi adapter đã quiesce. `retired` cho biết authority, thời gian hoặc protection đã thay đổi. `unknown` không mở gate. `current` xác nhận intent vẫn hiệu lực tại thời điểm cleanup. Runtime gọi `is_current()` trước khi cập nhật evidence cho lệnh đã claim. Readback-verified và effect-observed thuộc [StorageCommandTrace](storage-feedback.md) khi áp dụng EH12.

## Site policy cho EVN và SolarBK

`SitePolicyOwner` dùng chung lease và revision cho grid limit, PV ceiling và PCS target. Phần grid dùng cùng logic đề xuất với `GridLimitOwner`. Khi SolarBK gửi hai kênh, owner giữ cả hai trong dispatch, kiểm lại giới hạn từng kênh ở admit, claim và commit. Commit làm đổi cùng một snapshot policy. External target đang hiệu lực thuộc lease, có TTL monotonic và bị xóa khi binding/quyền/feedback không còn hợp lệ. Lab chứng minh policy commit và thu hồi. Readback và effect tiếp tục cần bằng chứng theo từng actuator. [Technical SolarBK](solarbk-northbound.md#holding-register-và-điều-khiển).

[Phạm vi và checkpoint CT02](../development/ct02-command-arbitration-plan.md).
