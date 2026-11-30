# VP03.4 CP0.3A — kế hoạch source pressure test combined

Ngày lập: 29/11/2026

Trạng thái: đã được duyệt, triển khai và kiểm chứng CP0 native; chỉ thêm test cùng tài liệu, không đổi production source/wire/HWM/dependency.

## 1. Trạng thái và giả định

Kế hoạch được lập sau khi người dùng duyệt bước tiếp theo CP0.3. Tôi hiểu lựa chọn là **phương án A** trong [memory envelope plan](vp03-cp0.3-memory-envelope-plan.md): giữ ZeroMQ, tách app ledger khỏi queue envelope và thu thập evidence trước khi đặt giới hạn production. Nếu từ “duyệt” có nghĩa chọn phương án B hoặc yêu cầu hard cap 2 MiB tới lúc peer consume, cần dừng ở đây để đổi source plan sang feature credit/ACK.

RAM reservation của board chưa chốt. Vì vậy CP0.3A chỉ bổ sung regression/measurement test, không tự chọn HWM, session limit, reply cap hay claim pass/fail theo ngân sách RAM board.

## 2. Mục tiêu

Mở rộng pressure evidence cho hai RPC family chạy đồng thời trong cùng process/context, để đo cách chúng chia sẻ `ByteBudget` và cách payload queue tăng sau khi libzmq nhả backing. Giữ một peer nhanh trên mỗi family để kiểm tra slow readers không làm liveness của peer khác mất tiến triển.

Kết quả là measurement cho cấu hình hiện tại, không phải production hard cap và không thay phép đo hai process hoặc board.

## 3. Phạm vi source dự kiến

### Test

- `tests/unit/ipc/manager_config_pressure_test.cpp`
  - Bổ sung một transport pressure case riêng cho Manager + Runtime RPC dùng chung `process_budget()` và `shared_context()`, dùng hai ROUTER listener, ZAP policy và `CapLane` fixture hiện có.
  - Dùng tối đa 8 principal trên mỗi family tính cả peer nhanh: 7 peer chậm + 1 peer nhanh, một route/principal; giới hạn này khớp `transport::permissions()` và Manager credential policy. Manager và Runtime giữ listener riêng.
  - Gửi reply frame ở hard cap từng family (Manager 160 KiB, Runtime 256 KiB), dùng callback-backed message như production send path và dừng peer đọc trong pha pressure.
  - Cho tải hai family chạy đồng thời/luân phiên để thấy family nào dùng credit trước; record sent/unread payload, app-ledger peak, app-budget refusal, HWM refusal, RSS sample/peak và FD.
  - Giữ peer fast độc lập ở mỗi endpoint; yêu cầu cả hai trả lời khi slow routes đã bị pressure.
  - Khi đóng client/listener, xác nhận `ByteBudget.used()==0` và FD trở về baseline.
- Fixture này kiểm tra transport socket, auth principal, output backing và shared process ledger; nó **không chạy** `QueryServer`/`Manager::Server` handler, Hello/session admission hoặc pending gate. Các API/process behaviors đó tiếp tục được bao phủ bởi test hiện có; không gọi combined fixture là end-to-end service test.
- Không sửa production source, HWM, session/pending limit, wire, schema, CMake target hay dependency trong CP0.3A.
- Không sửa `status_transport_test.cpp` hoặc `query_test.cpp` nếu code không đổi; dùng evidence có sẵn làm đối chiếu. Các test hiện có `FullSizePubPressureAcrossEightSlowConnections`, `FullSizeQueuePressureOneAndTwoPrincipals`, `ThirtyTwoPendingContextsAndPrincipalAdmission` vẫn được ghi là bằng chứng riêng, không gộp RSS với case combined.

### Tài liệu kỹ thuật

- Cập nhật [Manager IPC technical](manager-config-ipc.md) và [IPC contract](../architecture/manager-config-ipc-contract.md) với số đo mới, topology và giới hạn.
- Cập nhật [memory envelope plan](vp03-cp0.3-memory-envelope-plan.md) để ghi kết quả CP0.3A và phần board/multi-process còn mở.
- Cập nhật `SESSION.md` cùng checkpoint, command và kết quả.

## 4. Cách triển khai sau khi được duyệt

1. Mở rộng helper `CapLane` trong pressure test để nhận `ByteBudget` và tạo message qua `make_budgeted_message_copy()` cho cả Manager lẫn Runtime. Giữ đường không budget hiện có để không làm mất HWM-only D4 control.
2. Dựng hai endpoint/listener với principal policy riêng và một `process_budget()` chung. Cấu hình reply bytes đúng hard cap, HWM hiện tại và CURVE/ZAP hiện có.
3. Warm từng raw DEALER tới khi fixture thấy đủ User-Id/route, rồi tạo tải; phân biệt rõ refused do app credit với refused do route HWM. Fixture không mô phỏng Hello/session admission.
4. Chạy tải slow cho hai family, xen kẽ, trong khi poll hai peer fast. Ghi counter bằng fixture, không đọc kernel/client queue thành app credit.
5. Tháo toàn bộ clients/listeners, kiểm ledger/FD cleanup; lặp case 10 lần để lấy khoảng số đo.
6. Cập nhật tài liệu cùng source/test trong đợt; không đổi contract production chỉ để test thuận tiện.

## 5. Kiểm thử theo checkpoint

Kết quả sau khi source plan được duyệt:

1. Build Debug incremental target `sbk-edge-manager-config-tests`: đạt.
2. Chạy combined case, `ManagerConfigPressure.BothFamiliesAtFrameCapWithSlowReadersAndSharedBudget`, `ManagerConfigPressure.EightSlowPeersCanQueueMoreThanApplicationLedgerCovers`, pending-limit pressure và global credential-slot pressure: **5/5 đạt**.
3. Lặp riêng combined case 10 lần: **10/10 đạt**. Mỗi lượt giữ fast peer của cả hai family hoạt động, ledger trả về 0 và FD trở lại baseline.
4. Không chạy full matrix hoặc lặp lại Runtime/PUB component tests nếu source/fixture của chúng không đổi. Dùng lại baseline có sẵn cho `IpcQuery.FullSizeQueuePressureOneAndTwoPrincipals`, `IpcStatusTransport.FullSizePubPressureAcrossEightSlowConnections` và `IpcQuery.ThirtyTwoPendingContextsAndPrincipalAdmission`; nếu dependency/scenario đổi thì nâng mức theo `testing-checkpoints.md`.
5. Chạy `git diff --check`; kiểm tài liệu và link. Không chạy QEMU/board vì scope CP0.3A chỉ bổ sung native fixture.

## 6. Tương thích, giới hạn và ngoài phạm vi

- Không đổi API/wire/schema/dependency hoặc behavior production; client cũ, OTA compatibility và config migration không bị ảnh hưởng.
- Test dùng hai family cùng process để đo ledger chung. Nó không giả lập Manager/Runtime tách process, không đo cgroup/socket memory toàn board và không chốt RAM target.
- HWM là message count/pipe; queue payload measurement không phải hard RSS bound. HWM refusal và app-budget refusal phải log riêng.
- Shared ledger không cấp fair-share giữa family. Lượng reply được gửi thay đổi theo family/thứ tự scheduler; CP0.3A chỉ ghi nhận hành vi hiện tại, không áp đặt fairness policy.
- Không nới credential global slot. Secret bundle vẫn chỉ dùng fixture và không in bytes/log nhạy cảm.
- Sau CP0.3A sẽ báo lại số đo và đề xuất CP0.3B riêng nếu cần actual separate-process pressure hoặc policy source change. Route/HWM/byte-credit source behavior chỉ đổi theo kế hoạch mới được người dùng duyệt.

## 7. Điều kiện hoàn tất

- **Hoàn thành:** combined test đạt 10/10 native Debug; focused pressure + credential-slot đạt 5/5.
- **Hoàn thành:** Runtime và Manager cùng liveness peer pass khi slow peers gây pressure.
- **Hoàn thành:** ledger về 0, FD trở về baseline; app-budget và HWM refusal được ghi riêng.
- **Hoàn thành:** technical docs và `SESSION.md` ghi số đo cùng giới hạn process/board.
- **Còn ngoài checkpoint:** không tuyên bố production queue cap hoặc board RAM envelope đã chốt; multi-process/QEMU/board/HIL chưa chạy.
