# Publication P0/time/OTA sau C3C2B

Người dùng đã yêu cầu tự commit code lên Git, kiểm CI và sửa nếu cần, sau đó tiếp
tục tự động. Yêu cầu này thay chỉ đạo tạm dừng sau checkpoint trước đó. Chưa commit
hoặc push khi tạo kế hoạch; main local hiện dựa trên7be91564e60e81596e955ad0841f7b60a1622ade.

## Phạm vi và điều kiện chốt

Commit phần P0 đã triển khai trong worktree: time service, provisioning/config,
OTA framework/catalog/health/source adapters, QEMU boot/RAUC/Root journal gates,
candidate/activation gate cùng tests/schema/build/package/technical docs tương
ứng. C3C2B phải hoàn thành component checks, actual QEMU256MiB/hai Ethernet,
raw audit và verifier replay trước publication. Các gate production/repeated OTA
còn mở phải ghi rõ; commit không tự biến LAB thành production support.

Giữ nguyên và không tự stage các thay đổi riêng của người dùng: AGENTS.md,
web_ui/, docs/proposals/solar-ems-web-ui-plan.md, docs/user manual/. Không stage
build/evidence, SDK/build cache, disk images, signer LAB/private keys hoặc logs.
Đối chiếu từng file trong staging manifest; không dùng git add toàn bộ worktree.

## Triển khai

1. Chốt technical/checkpoint/SESSION, source/artifact hashes, toàn bộ jobs terminal
   và lệnh/kết quả thật. Không full local matrix lại khi component không đổi.
2. Kiểm intended diff/whitespace/links, filenames/size và secret patterns; phân
   biệt public LAB fixtures với credential thật. Kiểm remote/main, không force
   hoặc bỏ thay đổi chưa commit. Quyền push/private repo đã kiểm bằng authenticated
   GitHub API; credential chỉ ở bộ nhớ, không ghi evidence hoặc log.
3. Stage explicit approved file list, review staged manifest/stat và commit mô tả
   final behavior/validation/limits. Push thông thường lên configured origin/main.
4. Theo dõi push run đúng commit SHA của native.yml và toàn bộ jobs. Lỗi cần sửa
   code phải có regression/check trực tiếp phù hợp, technical docs và commit fix;
   chỉ nhận CI pass khi job/run của exact final SHA terminal success, không dùng
   run cũ hoặc việc chưa thấy failure làm pass.
5. Lưu link/run/job/checksum kết quả, cập nhật SESSION/report. Nếu thêm commit chỉ
   Markdown ghi kết quả thì ghi rõ source CI SHA và dùng skip-ci phù hợp. Sau CI
   thành công, tiếp tục roadmap tự động theo chỉ đạo mới; không mở tunnel/board.

Không đổi ABI/schema vì thao tác Git. Những version/config đã đổi trong các
component được mô tả tại technical docs tương ứng; publication không migration
hoặc ghi persistent data trên board thật.
