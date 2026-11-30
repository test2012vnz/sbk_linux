# DV03 Canonical point, quality và snapshot

## Mục tiêu

Đưa kết quả đọc RTU/TCP vào kiểu dữ liệu chung để Runtime, northbound và tầng tổng hợp có cùng semantics. Giữ các ID, đơn vị, quy ước dấu và instance từ catalog Aster đang dùng. Quản lý tuổi dữ liệu, mất mẫu hoặc lỗi từng block để consumer nhận biết dữ liệu còn dùng được. QEMU giữ 256 MiB, hai Ethernet và để tunnel cho mốc riêng.

## Các lát triển khai

1. **DV03.1 catalog và snapshot domain.** Đối chiếu nguồn Aster `components/edge_monitor/include/sbk_edge/monitor/point_catalog.def`, `types.hpp` và thiết kế Point Model V2. Bắt đầu với nhóm đo cần cho fixture PCC/inverter và ít nhất một point lặp để kiểm instance. Giữ đúng số ID và key. Tạo kiểu thuộc `libs/domain` với point key `(PointId, instance)`, giá trị hữu hạn và `PointQuality`. Tách quality của point khỏi trạng thái `partial` của toàn đợt đọc. Point thiếu hoặc lỗi mang trạng thái tương ứng; dữ liệu `GOOD` chỉ xuất hiện khi thực sự đọc được và còn trong tuổi tối đa.
2. **DV03.2 identity và age.** Snapshot bất biến giữ version riêng, ID thiết bị, config revision, identity generation, sequence và Runtime epoch. Reuse `RuntimeEpoch` vì nó phân biệt lần khởi tạo Runtime. Gắn boot ID khi đưa snapshot qua biên tiến trình. Tuổi mẫu dựa monotonic time trong cùng boot, thời gian quan sát UTC chỉ được thông tin nếu nguồn giờ hợp lệ. Từ chối duplicate key, sequence cũ, snapshot gửi lại từ epoch hoặc binding cũ. Consumer nhận view có lifetime rõ ràng.
3. **DV03.3 lab composition và CP2.** Fixture map register thử của hai bus RTU và endpoint TCP khỏe thành một vài sample chuẩn. Chạy golden point, mất một block, peer im lặng, dữ liệu hết tuổi và chuyển epoch mô phỏng. Chạy cùng IPC, WAN/LAN và capture RAM để giữ `MemAvailable` ít nhất 25% `MemTotal`. Bản đầu kiểm snapshot trong lab. Wire projection, restart Runtime với snapshot qua IPC, profile thiết bị thật và permission northbound có các gate tiếp theo.

Phạm vi dự kiến gồm `libs/domain`, module snapshot của Runtime hoặc adapter lab, native test và runner QEMU. Đợt DV03.1 giữ nguyên hardware schema, file cấu hình persistent và protobuf hiện hữu. Cần fixture golden lưu giá trị dương, âm, 0 hợp lệ và quality bị hạ, cùng kiểm age/restart ở nhánh tích hợp. [DV02](dv02-tcp-pool-scheduler-plan.md) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## Quyết định cho DV03.1

- Tạo catalog tối thiểu từ các entry Aster AC, năng lượng import/export, grid exchange và MPPT. Số ID, key, đơn vị và trần instance lấy theo catalog nguồn. Giữ quy ước `hybrid.grid_exchange.active_power` dương khi mua điện và âm khi bán điện. Adapter profile sau này chuyển dấu vendor theo từng điểm đo có định nghĩa rõ.
- Bản dựng snapshot nhận stamp version 1 gồm `RuntimeEpoch`, ID thiết bị, config revision, identity generation và sequence. Chấp nhận danh sách sample trong giới hạn caller khai báo, sắp và kiểm trùng `(PointId, instance)`. `received_at` là mốc monotonic khi nhận đợt đọc. `sampled_at` của từng điểm thuộc cùng miền thời gian và không muộn hơn `received_at`.
- Entry `good` bắt buộc có giá trị số hữu hạn và timestamp. Entry lỗi có thể mang mốc mẫu gần nhất với value rỗng. Consumer đọc qua hàm kiểm age, dùng TTL và `now` monotonic của cùng epoch. Giá trị quá tuổi trả `stale` với value rỗng. Tổng hợp `partial` khi còn ít nhất một điểm `good` và có điểm lỗi hoặc stale. Trạng thái từng điểm và toàn đợt có kiểu riêng.
- Cập nhật `libs/domain`, fixture golden và technical docs. Native kiểm điểm dương, âm, 0, instance, error, future timestamp, metadata và limit. Sequence/reboot admission và nối Runtime thuộc DV03.2.

## Kết quả DV03.1 CP0 native (30/11/2026)

Debug đạt **6/6** ca catalog, giá trị có dấu và 0 hợp lệ, nhiều instance, stale và partial, sai stamp, lỗi timestamp, capacity và duplicate. [Log](../../build/evidence/dv03-domain/debug.log) · [Contract snapshot](../architecture/device-snapshot.md).

## Quyết định cho DV03.2

- `DeviceSnapshotSlot` là nơi publication cho đúng một thiết bị. Owner xác định binding gồm epoch, ID, config revision và identity generation trước khi nhận sample. Publish chỉ nhận stamp đúng binding, sequence tăng và thời điểm nhận không lùi. Consumer truyền binding đang tin cậy để đọc immutable snapshot.
- Owner dùng compare-and-rebind khi đổi cấu hình hoặc Runtime epoch. Cùng epoch thì revision/generation không giảm và có ít nhất một trường tăng. Epoch mới do owner tin cậy cấp. Rebind xóa snapshot đang publish, cho phép sequence mới bắt đầu lại. View cũ còn sống cho đến khi consumer trả hết reference.
- Test native kiểm sequence trùng hoặc đi lùi, sai epoch, config revision và identity generation, timestamp lùi, rebind cạnh tranh và lifetime độc lập. Dùng mutex bảo vệ publication; giải phóng snapshot bị thay ra ngoài lock. Giữ boot ID và clock identity hiện có khi nối IPC ở mốc wire projection.

## Kết quả DV03.2 CP1 native (30/11/2026)

Debug và TSan Clang 19 đều đạt **9/9**. Ba ca publication kiểm binding và sequence cũ, received time đi lùi, compare-and-rebind, view đã cấp còn sống, và publisher cạnh tranh với rebind. [Debug](../../build/evidence/dv03-domain/publication-linux-debug.log) · [TSan](../../build/evidence/dv03-domain/publication-g034-tsan.log).

## Quyết định cho DV03.3

- Dùng chung helper snapshot lab trong workload RTU và TCP hiện có. Fixture với hai ID RS485 khai báo và hai endpoint TCP dùng ID thiết bị ổn định. Chỉ sau một FC03 trả đủ dữ liệu, helper chuyển golden register sang hai điểm `grid_exchange_active_power` và `voltage_l1_n` với scale thử nghiệm. TCP peer timeout publish hai điểm `communication_error`, value rỗng.
- RTU đọc bổ sung một block địa chỉ vượt map của simulator. Sau exception thực tế trả về, hai điểm bắt buộc vẫn tốt và point optional giữ `configuration_error`, làm snapshot thành `partial`. Kiểm TTL và drop giá trị cũ bằng thời gian đọc giả lập vượt giới hạn so với mốc sample thật.
- Trong mỗi publisher, khi đã có snapshot, đổi epoch lab sau lần publish thứ ba. Xác nhận slot rỗng và sample từ epoch cũ bị từ chối. Lần I/O mới tạo sequence 1 cho epoch mới. Tách phép kiểm này khỏi quy trình restart service Runtime thật.
- `--dv03` dùng build DV02 và thêm mode kiểm snapshot trong fixture. Giữ WAN/LAN, RTU, TCP, IPC và tiêu chí RAM 25%. Kiểm các mode trực tiếp ở native và chạy lại một CP2 QEMU 256 MiB. Bàn giao flow simulator → canonical snapshot, giữ wire projection IPC và mapping profile sản phẩm cho các mốc tương ứng.

## Kết quả DV03.3 CP2 (30/11/2026)

- Native Debug chạy trực tiếp `serve-snapshot` và dừng sạch **2/2** fixture. Mỗi bus RTU publish **16** snapshot `partial`. TCP publish **16** snapshot `good` và **6** snapshot mất dữ liệu vì timeout. [Log native](../../build/evidence/dv03-domain/snapshot-workload-debug.log).
- QEMU ARM64 256 MiB đạt **1/1**. Hai bus RTU publish **82 snapshot `partial` mỗi bus** với hai điểm bắt buộc hợp lệ và một block optional trả exception. TCP publish **88 snapshot `good`** ở peer khỏe và **34 snapshot `unavailable`** với `communication_error` ở peer im lặng. Bốn publisher kiểm age và từ chối epoch cũ theo dữ liệu thu được. LAN ping **3/3**, WAN lấy lại lease và IPC **40/40** mỗi dịch vụ.
- `MemAvailable` thấp nhất **114.832 KiB / 208.332 KiB (55,1%)** qua 100 mẫu. Swap 0 và không OOM. PSS đỉnh của RTU fixture **2.556 KiB** và TCP fixture **916 KiB**. [Evidence QEMU](../../build/evidence/qemu-arm64-dv03-256mib/).

Kết quả này xác minh snapshot nội bộ phiên lab ở tiến trình RTU/TCP. Publisher restart của Runtime qua wire và thời gian khôi phục trên board sẽ cần evidence riêng. Bước tiếp theo là [DV04 profile thiết bị đầu tiên](dv04-device-profile-plan.md).
