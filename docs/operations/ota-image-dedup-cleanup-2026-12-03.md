# Kế hoạch giảm bản sao image OTA trùng byte

Đã thực hiện sau current pre-confirm R1 terminal/freeze/archive audit:
9rootfs copy trùng byte và9staging directory được bỏ theo guard dưới đây.
Không compact WSL hoặc dùng UAC. Original reference/NOR/journal giữ nguyên.

Mục tiêu là giảm ext4 allocation cho lần build sau và giữ Windows C trên
floor6GiB. Không nhận số byte xóa trong ext4 là dung lượng Windows đã thu hồi.

Chỉ xét các cohort legacy đã terminal/freeze dưới `/var/tmp`:
`sbk-edge-legacy-pre-r1`, `sbk-edge-legacy-pre-r2`, `sbk-edge-legacy-pre-r3`,
`sbk-edge-legacy-post-r1`, `sbk-edge-legacy-post-r2`. Mỗi target phải là absolute
resolved directory, không symlink, không có QEMU/driver live tham chiếu.

Đối với từng A/B rootfs copy: cần frozen quiescent hash, actual current hash
và size cùng khớp một release image immutable còn giữ trong baseline
`/var/tmp/sbk-edge-generation-v5-r7`. Chỉ khi đủ ba bên mới unlink đúng file
copy đã kiểm; không recursive delete hoặc hardlink vào original. Factory
inactive image không có exact reference phải giữ lại. Không thay bằng ảnh
rebuild gần giống, sparse logical bytes khác hoặc chỉ cùng release label.

Giữ nguyên original baseline/release/payload/kernel, mọi NOR/journal, boot
image, source ZIP/manifest, logs và evidence. Báo cáo retirement ghi path đã
bỏ, reference còn giữ, SHA256/size/allocated bytes trước và cách phục hồi bằng
copy từ exact reference. Frozen checkpoint cũ giữ nguyên; báo cáo mới bổ sung
vòng đời artifact, không đổi lịch sử thành chưa từng có copy.

Sau dọn kiểm original/reference/NOR/journal hashes, byte counters và Windows
free space. Nếu hash/path/process guard không khớp thì bỏ qua file đó. Staging
current R1 có thể dọn bằng kế hoạch riêng sau freeze; không gộp xóa cache app,
private key, source, user data hoặc distro/VHDX vào công việc này.

## Staging current pre-confirm R1

R1 đã natural exit0 và freeze153artifact/12diskhash/157source, archive audit
private copy đạt. Cho phép dọn đúng9directory dưới absolute resolved
`/var/tmp/sbk-edge-preconfirm-source-r1`: generation-state-stage, payload-stage,
stages, userspace, mtd-modules, install-modules, bundle-1, bundle-2, kernel.
Không có QEMU/driver live tham chiếu; yêu cầu rmtree chống symlink và kiểm
mọi đường dẫn resolved vẫn là con trực tiếp của target. Kiểm tất cả top-level
file hash trước/sau: giữ nguyên toàn bộ image/NOR/journal/Image/sourceZIP/
manifest/log, host QEMU runtime và sibling lab keys. Ghi allocated ext4 bytes
riêng, không báo là Windows đã reclaim hoặc compact xong.

## Kết quả đã đo

R9 post-confirm cũng đã terminal exit0/freeze455artifact/13diskhash/391source.
Cho phép retire10staging giống R8 (thêm bundle-3 so với pre-confirm R1), dưới
`/var/tmp/sbk-edge-generation-fallback-r9`, kiểm root/process/top-level checksum
trước/sau. Giữ frozen source-tree, private host runtime, mọi image/NOR/journal/
log/archive. Trước retire giữ thêm exact Owner9dc ELF tại baseline evidence trên
ổ D để tiếp tục reader compatibility khi ARM cache sau này đổi. Không compact
WSL hoặc quy allocation ext4 thành Windows reclaim.

- Current R1 staging:1.360.035.840byte allocated ext4, giữ nguyên79top-level
  files cùng12owned image hashes. Evidence
  `build/evidence/ota-pre-confirm-source/qemu-r1/staging-cleanup.json`.
- Legacy9rootfs copies:1.892.999.168byte allocated ext4. Mỗi copy khớp frozen
  hash/size và exact immutable release còn giữ; NOR/journal/boot và factory
  image không trùng giữ nguyên. Reference path/mode/restore instructions tại
  `build/evidence/ota-legacy-recovery/duplicate-image-retirement.json`.
- Tổng3.253.035.008byte ≈3,03GiB allocation trong WSL được giải phóng để tái
  sử dụng. C đo sau thao tác còn7,16GiB; không quy số này thành3,03GiB Windows
  đã thu hồi. VHDX chưa compact; checkpoint cũ và báo cáo retirement giữ riêng.
