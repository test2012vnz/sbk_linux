# Chuyển môi trường sang Ubuntu 22.04 VMware

Đợt chuyển máy ngày 06/12/2026 theo yêu cầu người dùng. Đây là chuyển môi
trường phát triển; chưa thay source, schema hoặc điều kiện nghiệm thu RL09.

## Máy nguồn và máy đích

- Nguồn: `fancy@192.168.17.128`, Ubuntu 20.04.6, kernel 5.15.0-139.
- Đích: `fancy@192.168.17.129`, hostname `fancy-vm`, Ubuntu 22.04.5,
  kernel 6.8.0-149, 12 vCPU/16 GiB RAM, ext4 khoảng 244 GiB.
- Cả hai dùng UID/GID 1000 cho `fancy`; giữ `/home/fancy/work` để các đường
  dẫn bwrap, CMake và toolchain hiện có tiếp tục trỏ đúng.
- Source chính vẫn là workspace Windows `E:\NamNN\sbk_linux`, gồm thay đổi
  chưa commit. Không thay source chính bằng một Git clone thiếu working tree.
- Người dùng đã xác nhận clipboard và độ phân giải ổn. Không đổi phiên đồ họa
  hoặc cấu hình hiển thị trong bước chuyển dữ liệu tiếp theo.

SSH mới dùng public key đã có trên Windows; private key không được chép vào
VM. Ed25519 host fingerprint của đích là
`SHA256:lawbWqJZsfsVBxKKdkmRHKl6fEzcFnP3V26XT8H4pZw`; đã đối chiếu lại với
host public key trong guest. Host-key verification giữ bật. Windows OpenSSH
được chọn KEX `curve25519-sha256` cho kết nối này vì keyscan mặc định báo không
hỗ trợ `sntrup761x25519-sha512@openssh.com`.

## Dữ liệu và cách chuyển

Giữ tám guest roots trong
[handoff inventory](../../build/evidence/qemu-vmware-rl09-cow-startup/fallback-finalize/fallback-finalize-pause-handoff.json):
source/build cache, Noble rootfs, ARM gateway build/lineage, ARM toolchain,
ARM RAUC sysroot, boot inputs, native OTA tools và phần QEMU còn dùng.
Inventory ban đầu khoảng 102 GiB allocated, 151 GiB logical do sparse images.
Theo yêu cầu dọn dung lượng, bộ chuyển đã thu gọn còn khoảng 22 GiB:

- Giữ Debug incremental; loại ba cache có thể build lại `linux-asan`,
  `linux-tsan`, `linux-release` (khoảng 7,5 GiB).
- Giữ hai cohort `cow-fallback-finalize-1796483156232`,
  `cow-inventory-parse-1796483156232` cùng hai thư mục LAB keys tương ứng.
- Giữ snapshot `fallback-finalize-health-r1-1796483156232`,
  `inventory-parse-health-r1-1796483156232`,
  `confirmed-cold-health-r5-1796483156232`, `fallback-cow-r2-1796483156232`.
- Giữ `cow-1796483156232-preflight/settings.json`; bỏ raw disks/staging cũ
  trong preflight và các run lịch sử khác (khoảng 71,5 GiB).
- Giữ QEMU cache ngoài `runs`, package/toolchain/lineage và bằng chứng lịch sử.
  Đã kiểm các đường dẫn inputs của snapshot giữ lại không phụ thuộc run bị bỏ.

Lượt chuyển toàn bộ và backup toàn bộ đã chủ động dừng khi người dùng yêu cầu
thu gọn. Backup Windows bỏ dở 35.396.866.048 byte đã xóa sau khi xác nhận tiến
trình đóng và kiểm đúng đường dẫn. Bản gốc trên VM cũ chưa bị xóa.
Đã dọn 144 đường dẫn copy thừa trên VM mới theo allowlist giữ lại; inventory
trước xóa là 20.326.043.648 byte allocated (khoảng 18,9 GiB). Danh sách và
kết quả nằm tại `build/evidence/ubuntu22-migration/cleanup-{plan,result}.json`.
Các vùng làm việc khác ngoài `/home/fancy/work` được giữ nguyên.

QEMU nguồn đã dừng trước khi chuyển. Rsync trực tiếp giữa hai VM dùng
`-aHAXSx --whole-file --numeric-ids` với allowlist/exclude trên, bảo toàn
owner/mode, hardlink, symlink, ACL, xattr và sparse data; không dùng `--delete`.
Đích được kiểm trống trước lần đầu; dữ liệu thừa từ lượt bị dừng đã được dọn
theo danh sách xác minh. Có 25 entry nguồn owner 0:0
nên receiver chạy bằng sudo; mọi regular
file nguồn đọc được bởi `fancy`. Mật khẩu chỉ qua prompt không echo, không
ghi vào argv, source, script file hoặc log. Không chuyển private SSH key.

Backup độc lập lưu ngoài Git tại
`E:\NamNN\sbk_vm_backup\ubuntu22-20261206-selected\sbk-work-selected.tar.zst`.
GNU tar giữ numeric owner/ACL/xattr/sparse; zstd mức 1, hai thread.
Luồng binary SSH được
chép bằng `StandardOutput.BaseStream` vào file Windows; không đưa qua pipeline
text của PowerShell. Backup ACL giới hạn chủ sở hữu, SYSTEM và Administrators
vì archive chứa trạng thái LAB và vật liệu ký thử nghiệm cần giữ riêng.
Stream đã hoàn tất exit 0; Windows bsdtar kiểm archive thành công. Archive
11.687.538.150 byte (10,88 GiB), SHA-256
`3fa883538165ef45b2d0385c51a098458b8c2fa366128012b5bf03c3a1d0c8d6`.
Đã đối chiếu 170.261 entry, đúng tám roots/chín run dirs, preflight chỉ có
settings; không chứa các run/cache đã loại hoặc rsync partial. Manifest công
khai tại `build/evidence/ubuntu22-migration/backup-{manifest,selection}.json`;
archive riêng tư nằm ngoài Git.

## Kiểm trước khi chốt chuyển máy

1. Rsync kết thúc exit 0; kiểm checksum dry-run toàn bộ tập dữ liệu và metadata.
   Không xuất hash hoặc giá trị từng secret vào evidence.
2. Đối chiếu SHA-256 snapshot Root57 confirmed, signed A/B, Root261 cold5,
   pending fallback r2 và package metadata với bằng chứng đã lưu trên Windows.
3. Kiểm bwrap, compiler/dependency của Noble và toolchain ARM đúng bản đã giữ.
   Host Ubuntu mới không tự thay ABI, dependency hoặc flags của artifact cũ.
4. Chạy incremental/focused native checks, kiểm target ARM và smoke QEMU theo
   phạm vi chuyển môi trường. Tách kết quả này khỏi nghiệm thu toàn RL09.
5. Lưu report/log/checksum về Windows, cập nhật SESSION và dọn partial/scratch
   do đợt này tạo. Chỉ nhận môi trường mới sẵn sàng khi có kết quả thực tế.

Đã hoàn tất chuyển/backup và các kiểm tra dưới đây. Bản gốc VM nguồn giữ nguyên;
đã đủ điều kiện xóa VM cũ cho bộ dự án này, agent chưa xóa VM. RL09 vẫn còn
cold/fallback Root57, dữ liệu service ghi trước OTA và chuỗi năm job/rollover/
quota/GC. Roadmap vẫn paused; không replay snapshot pending r2.

Rsync chọn lọc exit 0. Checksum dry-run toàn bộ nội dung chỉ báo timestamp của
hai thư mục `runs` và preflight do cleanup, không có file thay đổi; script
exit 1 vì diff không rỗng. Sau khi backup stream đóng, đã phục hồi đúng hai
mtime rồi kiểm lại toàn bộ metadata bằng dry-run không checksum: exit 0,
diff rỗng. Dùng lại kết quả hash nội dung vì không sửa file data. Chi tiết
trong `build/evidence/ubuntu22-migration/migration-checkpoint.json`.

Môi trường Noble trên kernel mới đã đạt: bwrap user namespace hoạt động,
GCC 13.3.0, CMake 3.28.3, Ninja 1.11.1, Python 3.12.3. Bộ làm việc đích đo được
23.573.286.912 byte allocated (khoảng 22 GiB), 32.760.098.330 byte logical.
Chín anchor khớp cả SHA/size/UID/GID/mode/link count với nguồn. Whole NOR Root57
cũng khớp SHA-256 checkpoint `be5ebec0...`; không rearm boot counters.

Native smoke dùng source/build chỉ đọc và temp ext4 riêng ngoài working set:
incremental dry-run báo `no work to do`, 50/50 tests của `RaucFixedHealthSlots`,
`RaucFallbackObservation`, `RaucHealthPlan`, `RaucGenerationSource` đạt trong
90,819 giây; temp đã dọn. Hai health actor ARM đúng ELF64 little-endian
AArch64. Sau dry-run, incremental build native/ARM thật đều exit 0 và báo
`no work to do`; mount source/cache chỉ đọc giữ nguyên tập đang backup.
Chưa chạy lại sanitizer.

QEMU 8.2.2/TCG, `virt`/cortex-a53, 2 vCPU/256 MiB khởi động U-Boot đã khóa,
thoát qua monitor exit 0. Không gắn disk image; đây là firmware smoke,
chưa phải Linux cold boot/fallback hoặc nghiệm thu RL09 trên VM mới.

Virtual disk mới dùng LSI Logic, guest báo `DISC-MAX=0`: không hỗ trợ TRIM
trực tiếp. File VMDK lúc kiểm khoảng 45,2 GB; không chạy zero-fill, shrink
hoặc tắt VM khi đang chuyển/kiểm và có vùng làm việc khác. Dung lượng working
set và kích thước file VMDK là hai số khác nhau; compact offline chỉ xét sau
khi dừng các job và tắt VM theo một checkpoint riêng.

Khôi phục archive vào ext4 bằng GNU tar có `--numeric-owner --acls --xattrs
--xattrs-include='*' --sparse` dưới quyền phù hợp, rồi đối chiếu manifest/checksum.
Không giải nén bộ dữ liệu Linux trực tiếp thành cây file NTFS để dùng build.
Archive đã kiểm tính toàn vẹn và selection; chưa diễn tập giải nén toàn bộ
archive thành một VM khác. Default môi trường phát triển hiện là VM22.04 tại
192.168.17.129; chưa có commit/CI mới, không đổi source/schema nghiệp vụ.
