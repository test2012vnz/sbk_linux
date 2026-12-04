# Dung lượng cho checkpoint RL09 source activation

Ngày04/12/2026. Source maintenance IPC đã terminal/pass315native/schema1 và
63nonroot. Đợt source activation kế tiếp đang viết code, chưa build/test.
Windows C đo3.899.785.216B, dưới native floor3,75GiB (4.026.531.840B), chưa
đủ image/QEMU6GiB. VHDX dense Archive,55.635.345.408B. Không gọi fstrim là
Windows reclaim, không xóa frozen evidence hoặc tự hạ disk gate để lấy pass.

Đã kiểm elevated-exec token chỉ là FANCY\test2, Administrator=false. Đây là
thiếu Windows token thực cho Optimize-VHD, không là chờ duyệt code. Process
inventory không có compiler/test/QEMU/Python live; vẫn có interactive bash,
không tự terminate distro của người dùng. Tiếp tục source/review bằng Windows
trong lúc cần người dùng thực hiện thao tác Administrator riêng.

Script cụ thể `build/evidence/wsl-headroom-2026-12-04/compact-ubuntu.ps1` chỉ
compact detached dynamic VHDX đúng registered Ubuntu-24.04/current account/
GUID/path, chặn reparse và attached disk. Không shutdown/xóa/export/import;
report timestamp riêng, không ghi đè evidence compact trước. Chưa chạy Optimize-
VHD, không công bố dung lượng thu hồi. Syntax-check bằng PowerShell parser đã
đạt, không chạy script để test. Sau kiểm C đo3.848.704.000B, vẫn dưới margin.

Người dùng đóng công việc WSL khác rồi chạy bằng **Windows PowerShell Admin**:

```powershell
wsl.exe -d Ubuntu-24.04 -u root --exec /usr/sbin/fstrim -v /
wsl.exe --terminate Ubuntu-24.04
& 'D:\Project\code_linux_v2\build\evidence\wsl-headroom-2026-12-04\compact-ubuntu.ps1'
```

Sau khi báo xong, agent đọc actual report/free C, mở lại đúng distro, kiểm
ext4/read-write và actual protected input/cache/artifact hashes theo evidence
trước khi build. Không coi compaction script syntax pass là đã compact hoặc
test code mới. Không gọi WSL trong lúc người dùng đang compact; chưa có native
build/image live cần resume/restart.

## Kết quả thực tế sau người dùng chạy script

Report `compact-status-20261204-075140.json` state complete. VHDX từ
55.635.345.408B xuống54.671.704.064B, giảm963.641.344B (919MiB). Windows C
trong report từ3.881.672.704B lên4.844.855.296B, tăng963.182.592B; không đồng
nhất file-length delta với Windows free delta. Không xóa file/evidence để lấy chỗ.

WSL mở lại ext4 rw; `post-compact-verification.json` kiểm26checksum: current
native ELF/cache và protected input/cache/13R9 quiescent disks nguyên hash.
Sau đó mới build source-activation group, đạt186native/host-refusal1 và37UID;
không phải chạy lại QEMU vì compact. C cuối native group4.750.864.384B, đủ
native margin nhưng chưa đủ image/QEMU6GiB. Đợt compact này đã hoàn tất, không
còn chờ thao tác Admin hoặc giữ WSL dừng.
