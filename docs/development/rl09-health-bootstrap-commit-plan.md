# RL09: chuẩn bị checkpoint và commit head đầu tiên

Trạng thái ngày 07/12/2026: Admin Coordinator đã duyệt theo ủy quyền của người dùng. Phạm vi là bootstrap rolling health window trên Root actor, trước khi mở phiên health. [Bằng chứng r11](../../build/evidence/rl09-vmware-r11-20261207/summary.md).

R11 đã chọn slot B sau signed install và activation. Log còn 202 ms sau `source_validated`, còn 53 ms sau `bank_synced`, sau đó `head_staged` hết hạn 1 ms trên đồng hồ guest. Deadline steady vẫn mở, stop chưa được yêu cầu và record session vẫn hợp lệ. Đọc state sau khi QEMU tắt cho thấy bank A và staged head đã ghi, active head vẫn zero. Cần đặt thời điểm lấy bằng chứng ngắn sát với lần công bố active head.

## Phạm vi triển khai

- `tests/lab/rauc_health_checkpoint_store.hpp`: bổ sung API nội bộ `prepare_first_head` và `exchange_first_head`. Kết quả chuẩn bị là handle riêng của store, không copy được, chỉ dùng một lần và giữ cùng khóa. Handle pin active head chưa bind, `Head` dự kiến, exact payload digest, file node IDs, bytes/size của các vùng đã reserve và thứ tự bank/head. `publish()` hiện tại tiếp tục phục vụ append, compaction và các store khác.
- `tests/lab/rauc_health_window.hpp` và `rauc_health_window_owner.hpp`: tách scope chuẩn bị chỉ cho bank và staged head khỏi scope công bố active head. Dùng lại phép đo owner, activation records và retention. Kiểm nguồn chính xác tại handoff và trước exchange. Scope mới không có đường gọi append/compaction hoặc cấp quyền NOR.
- `tests/lab/rauc_health_window_recovery.hpp`: actor dùng hai pha dưới cùng operation khởi động 30 giây. Chuẩn bị hoàn tất trước khi đo fresh native boot và signed pair dành cho exchange. `Owner::confirm` và phép đo Main/RAUC giữ nguyên luồng, deadline và receipt.
- `tests/unit/update/rauc_install_record_test.cpp`: regression cho hai pha, mutation tại cut, lease/deadline và reopen. Cập nhật contract trong `native-health-checkpoint.md`, bằng chứng VMware và `SESSION.md` cùng lượt triển khai.

## Pha chuẩn bị

Root recovery actor giữ global journal lock, metadata owner, record session và health store lock. Chỉ mở đúng kho đã reserve, có active head zero và binding khớp install intent. Trước khi được chuẩn bị phải xác minh policy đã pin, native boot đúng vai trò target/fallback, metadata đã commit, plan/target/reset khớp, activation ledger đủ, retained readers hợp lệ và hai archive đã xác minh chữ ký. Actor giữ nguồn đã xác minh và scope đầy đủ. Stage không được mở một storage root mới, thêm file, chạy effect, hoặc xuất health/release receipt.

Preparation budget tối đa 5 giây tính từ lúc bắt đầu stage và giới hạn bởi deadline startup gốc 30 giây. Cả wall/steady và monotonic/boottime phải còn hiệu lực, giữ suspend policy và cancellation. Trước từng lần ghi, kiểm lease, metadata/reset, activation, record binding, reader floor và boot identity dưới scope chuẩn bị. Chỉ ghi, sync và đọc lại bank đang không được chọn và staged head trên các inode đã cấp phát. Active head và vị trí chọn vẫn giữ nguyên. Không grant thêm thời gian khi hết budget.

Kết quả chuẩn bị giữ exact bytes của activation ledger, job/generation, hai slot, release/plan, context/selection/reset và metadata job. Pin digest/identity của retention binding, reader floor, policy, plan input, installed trust, slot device mapping, archive và rolling/lineage checkpoint trước đó. Prepared handle giữ digest của payload sau khi sync, staged head bytes, binding/inodes và active head preimage. Handle chỉ có hiệu lực trong process đã chuẩn bị.

## Pha công bố

Sau khi bank và staged head đã sync và đọc lại, actor kiểm deadline startup gốc trước khi đo mới. Dùng các archive đã xác minh chữ ký và vẫn còn hiệu lực để đo và pin lại signed pair trên hai slot chỉ đọc, rồi đo lại boot/NOR, startup/service executables và slot-device mapping. Nếu archive proof đã hết hạn hoặc measurement thất bại thì trả lỗi; một attempt không tự gia hạn hoặc tự lặp. Exchange dùng thời hạn nhỏ nhất của operation gốc, fresh boot và fresh signed pair. Cancellation/suspend giữ nguyên. Fresh proof chỉ cho phép bước công bố storage, không dùng làm health evidence hoặc RAUC/NOR grant.

Ngay trước exchange, kiểm lại global journal lock, store lock, Root record session, exact committed metadata/reservation/context/selection/reset, record/retention digest, activation bytes, rolling/lineage digest và revision, readers của cả hai slot, policy/installed trust/plan, boot ID/role/device mapping và signed pair, cùng original inodes/allocated extents và binding của store. Đọc staged head và bank, kiểm exact bytes/digest và active head vẫn zero theo CAS. Chặn nếu có thay đổi, mất owner, đổi slot/boot, clock không hợp lệ, stop hoặc expiry. Native proof phải sống tại lời gọi exchange và trong guard của thao tác exchange.

Sau atomic exchange, sync directory và đọc lại active head dưới startup operation để chốt durability. Nếu hết hạn hoặc lỗi sau exchange, kết quả được coi là chưa rõ và phải mở lại snapshot đã commit. Không rollback file bằng cách exchange một lần nữa. Việc đọc lại và hoàn tất durability không cấp quyền health hoặc NOR. Foreground chỉ mở khi active head hợp lệ, khớp activation và boot. Khi nhận một yêu cầu health sau đó, actor dùng policy/operation/health sample riêng như hiện tại.

## Restart, quota và tương thích

- Nếu crash trước exchange, head zero là nguồn sự thật. Bank/staged head đã ghi chỉ là dữ liệu tạm. Mở lại phải đo boot/owner/activation như luồng mới và rederive exact payload từ nguồn hiện hành. Có thể ghi lại vào đúng inode đã reserve sau khi xác minh lại. Không xem payload còn sót lại là evidence hoặc quyền commit. Nếu boot, job, reset hoặc store binding đã đổi thì từ chối dùng storage scope cũ.
- Nếu crash sau exchange, mở lại chỉ chọn active head đọc được và đã qua đầy đủ kiểm payload/binding/activation. Có thể nhìn thấy head cũ hoặc mới tùy điểm durability. Staged head riêng không được chọn. Nếu active head mới đã có, bootstrap không dựng lại hay overwrite; nếu active head vẫn zero, chuẩn bị lại theo kiểm tra ở trên. Áp dụng recovery hiện có cho active head không xác minh được.
- Giữ cùng hai bank và hai head inode đã reserve, cùng quota và cùng format/reader ELF. Không cần migration. Cleanup checkpoint thu dọn ảnh/copy/khóa lab sau khi lưu report, không xóa file cố định của store trong recovery.

## Điều kiện hoàn tất

1. Native ext4: positive commit và reopen head/payload chính xác, không phát sinh file hay allocation. Stage một mình luôn để active head zero.
2. Native: ngắt ở bank sync, staged-head sync, exchange và directory sync. Reopen chỉ nhận một active head hợp lệ, không promote staging. Tình huống mutation có chủ đích đổi metadata/reset, record source, staged bytes hoặc inode, reader/policy/binding phải chặn exchange. Mất owner, stop, clock/suspend hoặc expiry sau chuẩn bị phải giữ head chưa commit. Kiểm riêng trường hợp 30 giây startup hết trước khi bắt đầu lấy fresh proof.
3. Native: bằng chứng nhánh commit còn hiệu lực qua handoff, và expire trước exchange trả lỗi. Test chứng minh không nối mới deadline của operation gốc, cũng không tái sử dụng prepare handle, RAUC grant hoặc health intent. Các đường write/retention và readers hiện có tiếp tục qua regression liên quan.
4. Sau CP1, so Windows/native/ARM64 source closure và metadata, build ARM64 incremental, rồi dựng cohort mới. Chạy tuần tự startup, signed install, target health, confirmed cold reopen và fallback nếu checkpoint trước đạt. Log ghi riêng chuẩn bị, fresh measurement, thời hạn tại exchange và readback. Không dùng r11 cold serial đã tiêu thụ. RL09 còn giữ trạng thái mở tới khi các gate rollback dữ liệu dịch vụ và job 5/quota/rollover có bằng chứng.
