# VP03.4 CP0.3E — Runtime RPC và PUB dùng chung budget

Ngày lập: 29/11/2026

Trạng thái: hoàn thành trong ủy quyền tự động CP0.3; stress fixture test-only.

## 1. Mục tiêu

CP0.3C đo RPC 32 route; CP0.3D đo status PUB/SUB 32 subscriber. Hai luồng này chia sẻ `process_budget()` trong Runtime nhưng phép đo tách rời chưa cho biết queue status chậm ảnh hưởng lượng RPC trả lời lớn ra sao. Checkpoint này kết hợp chúng trong cùng Runtime server process và ledger.

## 2. Phạm vi

- Sửa `tests/unit/ipc/manager_config_pressure_test.cpp`:
  - Child Runtime tạo cùng lúc ROUTER và PUB, cùng CURVE/ZAP policy và `ByteBudget`.
  - Supervisor tạo 32 RPC route và 32 status SUB route (8 principal × 4 mỗi loại), tách contexts phía client để không áp đặt một tiến trình client giả lập.
  - Làm chậm 28 RPC reader và 31 status reader; giữ một RPC reader cùng một status reader nhanh.
  - Warm auth/route; tạo backlog status theo chu kỳ 200 ms rồi gây RPC pressure; ghi app budget, payload, RSS, FD và fast-lane response.
- Cập nhật Manager IPC technical, IPC contract, CP0.3 memory envelope và `SESSION.md` sau khi kiểm chứng.
- Không đổi production source, policy, HWM, API/wire/schema, dependency hoặc CMake target.

## 3. Kiểm thử

- Incremental Debug build `sbk-edge-manager-config-tests`.
- Test mới pass một lần, lặp 10 lần và regression focused liên quan.
- Pass nếu route/subscription topology được warm đầy đủ, slow route bị budget/HWM phân loại, fast RPC và fast status vẫn tiến triển, ledger child về 0, process được reap và FD trở baseline.
- Đo unread PUB và RPC riêng; không cộng thành hard RSS cap. Ghi rõ test không chạy `QueryServer`/Hello/session admission thực và PUB không có consume ACK.

## 4. Kết quả CP0.3E

Incremental Debug build `sbk-edge-manager-config-tests` đạt. `ManagerConfigPressure.RuntimeRpcAndStatusShareBudgetAtMaximumTopology` đạt một lượt, lặp **10/10**, và đạt trong focused pressure/credential-slot suite **8/8**.

Mỗi lượt dùng 32 RPC route + 32 status SUB route, 8 principal × 4, với 28 RPC route và 31 SUB route chậm. Tám status publication pressure (chu kỳ 200 ms) không bị drop; fast SUB nhận 9 event tổng gồm warm-up. Slow SUB giữ 62 unread frame (**15,872 KiB**). Trong khi backlog status tồn tại, Runtime chấp nhận **34–48** reply RPC lớn (8.5–12 MiB unread); cả 28 slow RPC route cuối cùng bị app-budget refusal, 0 HWM refusal. Fast RPC vẫn đáp ứng. App-ledger peak ổn định **1,835,008 byte**. Server RSS sample delta mỗi lượt **10,736–11,892 KiB**; FD server 84→84, parent 4→143→4. `ss -x -m` ghi 66 endpoint rows và transmit queue 646,400–3,799,040 byte.

Đây là transport-only child: không chạy QueryServer handler/Hello/session admission; reply bytes và status cache là fixture buffers, còn raw SUB không bị ghép với RPC session ở server. Số đo xác nhận hai queue tranh cùng budget trong topology tham chiếu, không xác nhận fair-share, board RSS hoặc cap subscriber cưỡng chế. PUB/SUB admission gap ghi ở CP0.3D vẫn là production decision.
