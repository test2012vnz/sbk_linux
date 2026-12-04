# Baseline phục hồi và đường nâng cấp P0

Quyết định triển khai theo ủy quyền tự động, dựa trên negative evidence legacy
post-R2; chưa là tuyên bố đã phát hành hoặc đạt toàn bộ RL09.

## Kết luận từ bằng chứng

O v5/tám format là artifact lab đã freeze. Trong post-R2, actual executable
đã confirm B1 rồi sau ba fault không confirm được source A0; reject
`install NOR primary scope`, Root journal/NOR giữ nguyên. Pre-R2/R3 còn pending
intent và timeout, không phải negative result có exact reason. Không thể dùng
extension note của candidate để sửa executable O đang nằm ở retained slot.

P0 không nhận O v5 là baseline OTA được hỗ trợ. Repo hiện chưa có bằng chứng
đã phát hành O v5 ra board sản phẩm; board thực cũng chưa chốt. Nếu cần tiếp
nhận thiết bị dùng bản đó, phải có quy trình provisioning/recovery riêng với
backup/restore config/identity và quyền thao tác board được cấp rõ. Không tự
flash board, xóa journal, thay image source tại chỗ hoặc bỏ native reader gate.

Baseline đầu tiên được hỗ trợ phải có current pre-confirm fix, post-confirm
fallback, full confirmation window và reader v6/chín format. Chỉ gắn baseline
với exact release/ELF/package/source đã nghiệm thu; không suy từ note version6
đơn lẻ, vì các binary cùng note có thể khác hành vi phục hồi.

## Gate phục hồi đã kiểm và gate còn mở

- Pre-confirm: candidate fault→source native confirm→cold source→next signed
  install. Current Owner R1 đã đạt cả5boot/2install/3native proof, freeze157source;
  [checkpoint](ota-pre-confirm-source-qemu-checkpoint.md) đã có raw evidence.
- Post-confirm: [R9](ota-post-confirm-fallback-r9-qemu-checkpoint.md) đạt11boot/
  3install/7native confirmation, launcher exit0/2082,139s. Frozen391source,
  455artifact/13diskhash; exact Owner9dc15240…6151 cùng pre-confirm R1 và
  cùng package R7. Gate phục hồi baseline LAB với artifact hiện tại đã đạt.
  R8 trên binary cũ vẫn giữ riêng, không đổi nhãn thành ELF mới.
- Pin package/toolchain/config/dependency, rollback/cold/proof/receipt chain;
  không có pending transaction chưa được giải thích. COW/GC/reservation và
  board/HIL là các gate riêng, chưa đạt từ hai mốc recovery này.

Owner exact SHA `9dc15240f2fdb7ee5d283bbbb5e59fa04e77ea8ce291662a40c4f50a60ea6151`,
package SHA `33738792379dee4556debc406c4f9723659a4716a233acb4aeb7fe255b558a94`.
Đây là baseline phục hồi LAB để phát triển reader/COW tiếp, không tự tạo một
release đã ký/phát hành, không chứng minh old O v5 upgrade hoặc writer COW.

## Điều chỉnh thứ tự reader-first

[Kế hoạch O/R/W cũ](ota-reader-first-rollout-plan.md) đã phát hiện baseline O
không đáp ứng gate phục hồi; giữ nó và raw evidence như lịch sử, không đánh
dấu pass. Phần codec bridge từ v5/tám format tạm không triển khai trước khi
có recovery route phù hợp; không đầu tư một bridge chỉ sửa parser mà bỏ lỗi O.

Đường P0 tiếp theo bắt đầu từ baseline phục hồi đã nghiệm thu ở trên. R/W
sau đó phục vụ thay đổi schema/data thực của COW: bridge đọc được format
tương lai nhưng giữ writer cũ khi retained slot chưa đọc được format mới.
Full actual ELF/image/reader set phải cấp điều kiện, không nhận flag từ client.
Candidate writer mới phải bị baseline cũ từ chối trước mutation nếu thiếu R.
Số version/type/record mới chưa chốt trong tài liệu này.

Khi chuẩn bị COW, tách install image khỏi activation: nếu định dạng mới cần
mọi retained reader hỗ trợ, chỉ được publish dữ liệu mới sau full target
readback chứng minh đã thay old reader, trước activation của slot mới. Lỗi
ghi target phải giữ target disabled và source bootable; không viết schema mới
trong lúc target vẫn là old/partial image. Owner Manager chuẩn bị branch,
updater điều phối, Root gate kiểm receipt/selection theo actual boot/release.

Trước code bridge/COW phải cập nhật contract về writer declaration, prepare/
selection/reset barrier và actual old-baseline test. Không đổi phần này thành
boolean hỗ trợ chung, không nhận model test là actual reader/boot pass.

Quyết định này chọn minimum supported baseline theo nhánh đã cho phép trong
legacy spike plan. Nó không chứng minh old O v5 đã nâng cấp được, không đóng
reader-first/RL09/P0 và không thay nghiệm thu board hoặc secure-boot platform.
