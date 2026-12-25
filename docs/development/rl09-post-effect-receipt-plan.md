# RL09 — hoàn tất receipt sau NOR effect

Trạng thái 07/12/2026: Admin Coordinator đã duyệt có điều kiện, theo ủy quyền người dùng. Điều kiện đã đạt sau terminal r14. Offline journal và NOR xác minh exact intent/plan, whole-sector after và marker khớp boot/operation. Serial ghi một grant tại 946,374 ms và readback sau writer reap tại 963,193 ms tính từ khi Root vào. Main mở request 25 ms trước Root, hết hạn 1.000 ms tính từ khi phát. Root unwind tại 983,130 ms trước `receipt_durable`. Durable receipt và last-good đều vắng. [Bằng chứng r14](../../build/evidence/rl09-vmware-r14-20261207/summary.md).

## Mục tiêu và contract

Giữ quyền RAUC/NOR trong đúng request/proof gốc. Tách quyền ghi journal cho receipt và last-good sau khi writer đã được reap và whole-sector readback khớp plan đã commit. Khi phần ghi durable chưa hoàn tất trong request confirm gốc, Root trả `indeterminate`. Main dùng `inspect` đã có để đối chiếu lại cùng operation và chỉ xác nhận sau khi đọc được receipt hợp lệ và last-good. Không kéo dài deadline gốc, không tạo health proof/grant mới và không phát lại RAUC command.

## Phạm vi và thứ tự triển khai

1. `tests/lab/boot_effect_support.hpp`, `tests/lab/rauc_effect_instance.hpp`: trên rolling foreground, đặt cờ one-shot trước khi thử `send` grant. Từ cut này, khóa mọi dispatch thêm cho cùng actor, kể cả send lỗi hoặc RAUC thử lại. Chỉ tạo bằng chứng hậu kỳ nội bộ khi writer của lần đó đã reap, có result mang cùng operation/boot/slot và whole-sector NOR hash khớp plan đã durable. ACK thành công hoặc một mẫu counter riêng lẻ không đủ. Không xuất quyền này qua IPC. Lỗi trước dispatch hoặc không có exact readback theo đường recovery của startup, không được báo confirmed. Giữ guard, preimage, source, deadline/stop và pidfd đến cut dispatch.
2. `tests/lab/rauc_health_owner_lab.cpp`, `rauc_health_native.hpp`, `rauc_health_window.hpp`: khi đã gửi grant nhưng còn thiếu durable receipt/last-good, Root giữ operation ở trạng thái pending. Sau khi scope confirm gốc tháo và writer đã quiescent, một yêu cầu `inspect` đã xác thực có thể kích hoạt reconcile storage-only cho đúng pending operation trong cửa sổ hữu hạn của chính `inspect` (tối đa 1.000 ms; stop và clock guard của Root vẫn buộc). Dùng lại `Journal::recover()` cho một operation đã xác định, không scan để chọn operation khác. Ràng buộc exact intent/plan, Root membership, metadata/reset, reader floor, active head/bank, boot/slot/pair/policy, Unix peer và actual NOR readback với giá trị `after` đầy đủ. Chỉ cung cấp quyền publish bounded cho receipt và last-good đúng identity/chain. Reconcile không nhận handle ghi NOR, không cấp grant và không gọi `confirm()`. Nếu cần thêm một lượt `inspect` vì receipt đã durable nhưng last-good chưa xong, mở lại head để kiểm bytes và tiếp tục đúng bước còn thiếu dưới quyền storage-only. Thiếu terminal hoặc source đổi thì tiếp tục pending hoặc fail closed theo contract hiện hành.
3. Chỉ emit event confirmed sau khi receipt và last-good durable, đọc lại exact binding và NOR còn khớp. Nếu thời hạn `inspect` hết trên đường publish, trả trạng thái indeterminate và để lần `inspect` sau xác minh từ head đã commit. `ConfirmationChannelBackend` đã có chế độ drain reply trễ rồi phát `inspect` mới. Giữ `inspect` read-only đối với Main và thiết bị, dùng nó làm trigger cho reconcile journal của Root trong rolling lab. Chỉ sửa `apps/update-agent/lab_main.cpp`, `platform/linux/src/confirmation_backend.cpp` hoặc supervisor nếu test chứng minh đường đọc hiện có không chuyển được thành `receipt_verified`; nếu phát sinh sửa các file đó, trình phạm vi bổ sung trước. Giữ Profile3 và reader/runtime khác.
4. Recovery sau crash sử dụng cùng pending durable plan và actual NOR qua startup hiện hành. Mất reply, partial receipt hoặc sync không chắc chắn thì đọc lại active head; không đổi head ngược và không gọi lại RAUC. Không đổi protocol, record schema hoặc migration. Log các mốc grant attempt, child quiescent/readback, receipt durable, last-good durable, inspect result và `effect_dispatches` riêng.

### Bổ sung đã duyệt cho reopen trong cùng process

`BasicStore` hiện đóng handle sau lỗi ghi giữa các cut. Với receipt hoặc last-good, lần `inspect` tiếp theo cần mở lại trạng thái trên chính file objects và owner lock đang giữ. Đề xuất thêm đường private chỉ cho settlement trong `tests/lab/rauc_health_checkpoint_store.hpp`. Trước lần ghi, giữ định danh và digest của predecessor và candidate. Khi handle đóng, chỉ chấp nhận active head bằng một trong hai pin, rồi đọc và verify exact frame/bank, binding, inode, extent. Sync directory và đối chiếu lại trong storage deadline mới trước khi khôi phục handle. Nếu head lạ, nguồn đổi, lỗi I/O hoặc hết hạn thì giữ trạng thái indeterminate. Không promote staged head, không sửa/cấp lại quyền effect, không đổi reopen của publish cũ. Thêm ca lỗi sync sau exchange, reopen trong cùng process thấy đúng receipt, thử head foreign bị chặn, sau đó chỉ ghi last-good một lần.

### Ranh giới một record mỗi inspect

R15 serial đã ghi exchange và directory sync của receipt, sau đó publisher báo indeterminate. Các lần `inspect` tiếp theo báo lỗi ở những mốc được gộp chung thành activation/reset hoặc boot/device. Chỉ chốt trạng thái receipt/last-good sau readback terminal. Tách một lượt `inspect` tối đa một durable publication trong các file settlement đã duyệt. Nếu thiếu receipt, kiểm exact plan và readback rồi công bố receipt và trả pending. Nếu receipt đã committed và khớp bytes dự kiến, bỏ đường công bố lại receipt, xác minh exact plan rồi chỉ công bố last-good. Nếu cả hai tồn tại đầy đủ thì verify và trả confirmed. Khi handle còn dùng được, dùng snapshot để chọn bước còn thiếu và giữ full source check tại pre-stage/pre-exchange. Khi handle đã đóng, vẫn kiểm đầy đủ trước reopen/sync. Giữ deadline, stop, readback/pin và chuỗi record hiện hành.

Đề xuất bổ sung `tests/lab/rauc_health_window_recovery.hpp` cho diagnostic ranh giới này. Lấy sample thời gian còn lại tại các bước protected input, metadata/activation, boot/device, cộng result code có giới hạn. Ghi lỗi theo tên bước và phase, không in dữ liệu input. Mục tiêu phân biệt hết hạn với đổi nguồn/thiết bị thật. Xác minh bằng native regression mất deadline ở từng mốc và snapshot/receipt thực của cohort mới. Không cấp thêm thời gian, grant hay thay điều kiện thẩm quyền.

## Nghiệm thu

- Native ext4: confirm hết hạn sau effect, request inspect sau trả proof từ receipt/last-good. Cùng operation chỉ có một dispatch. Chèn lost reply, mất/sai plan, thay NOR tail/digest, boot, slot, reset, reader/policy, peer chết, stop/expiry trước từng publish. Kiểm từng cut trước và sau commit receipt/last-good, crash/reopen và thời điểm Main nhận trạng thái. Các ca pregrant vẫn zero dispatch và giữ nguyên NOR. Giữ `indeterminate` khi chưa thấy terminal, kiểm không replay kể cả khi grant attempt mất ACK.
- Đối chiếu Windows/native/ARM closure trước ký fresh cohort. Chạy startup → signed install → target health. Chứng minh durable intent → plan → một grant đúng hạn → actual NOR readback → durable receipt/last-good → Main `receipt_verified` → source release. Sau đó chạy confirmed cold reopen, fallback và đối chiếu dữ liệu, reader compatibility và chuỗi signed job 5/rollover/quota/GC theo kế hoạch RL09. Lưu evidence trước dọn từng checkpoint.

## Sửa đường receipt rolling trong RL10

Hai lần boot thử HTTPS hạ WAN đọc lại NOR thành công. Sau đó đường RAUC
vẫn gọi publisher để ghi receipt trong scope của confirm gốc, sát hạn 1 giây.
Kiểm source trong lần ghi có thể làm mất hiệu lực phiên record khi scope hết
hạn. Inspect tiếp theo thấy `protected_session` dù sector đã khớp plan.

Root rolling giữ proof nội bộ sau khi writer đã được reap và toàn sector NOR
khớp plan. Confirm trả `indeterminate` và đóng scope confirm. Inspect xác
thực dùng scope storage hiện hành để kiểm lại operation, chain và NOR rồi
hoàn tất receipt và last-good. RAUC gọi lại trong cùng lần cấp quyền chỉ
dùng kết quả đã quan sát. Lost-reply injection tiếp tục áp dụng tại mốc
receipt và last-good đã bền. Đường fixed/legacy vẫn ghi receipt đồng bộ.
Deadline confirm 1 giây, guard trước ghi NOR, format và schema giữ nguyên.
