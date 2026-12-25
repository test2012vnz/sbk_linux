# Dọn build và ảnh thử cũ trên Ubuntu VMware

Kiểm kê chỉ đọc trên `fancy-vm`. `/dev/sda3` là ext4, còn **77.422.592 byte
(73,8 MiB)** ở lần kiểm cuối. Tổng đề xuất thu hồi **8.946.188.288 byte
(8,33 GiB)** từ hai nhóm dưới đây. Dự kiến còn khoảng **8,40 GiB** trống
nếu dung lượng hệ thống không đổi. Số đo tính block đã cấp, loại hard link
ngoài từng mục, và chỉ tính trên filesystem gốc. Không tính `/dev/shm`.

## A · Cache build cũ, khoảng 3,71 GiB

| Đường dẫn VMware | Byte có thể thu hồi |
| --- | ---: |
| `/var/tmp/sbk-op02-tsan.IDbhpCbV/tsan-build` | 1.007.013.888 |
| `/var/tmp/sbk-pl10-tsan-20261210-r1/build` | 866.791.424 |
| `/var/tmp/sbk-p3-ports-20261210-r1/gcc-build` | 2.108.661.760 |
| **Tổng A** | **3.982.467.072** |

OP02 và PL10 đã có log/binary đã xác minh trên Windows. P3 có biên bản,
source parity và hash bộ native, đồng thời đã có hồi quy launcher P3 mới.
Lần build lại các biến thể cũ cần configure/biên dịch lại. Giữ cây `src`,
`evidence`, toolchain `llvm-root` và cache chung. Rà trong các vùng làm việc
không thấy tiến trình mở các mục đề xuất ở thời điểm kiểm. Tài liệu dọn cũ
có ghi lại đường dẫn hai cache TSan.

[OP02 TSan](../../build/evidence/op02-tsan-20261208-r1/windows-verification.json) ·
[PL10 TSan](../../build/evidence/pl10-tsan-native-vmware-20261210-r1/report.md) ·
[P3 cổng Linux](../../build/evidence/p3-linux-ports-vmware-20261210-r1/report.md).

## B · Lưu lạnh bản thử trung gian rồi dọn, khoảng 4,62 GiB

| Đường dẫn VMware | Byte có thể thu hồi |
| --- | ---: |
| `/var/tmp/sbk-b8-close.Zl9p55/assembly/b8-confirm-1213` | 1.171.111.936 |
| `/var/tmp/sbk-b8-close.Zl9p55/assembly/b8-pair-confirm-1213` | 1.166.966.784 |
| `/var/tmp/sbk-b8-close.Zl9p55/assembly/b8-pair-cancel-1213` | 1.405.095.936 |
| `/var/tmp/rl10-ab-cp2.MMyAzcw2/https-control` | 1.220.546.560 |
| **Tổng B** | **4.963.721.216** |

Đây là ảnh thử có log/provenance tương ứng. Hồ sơ RL10 Windows hiện có
chủ yếu là báo cáo, nên giữ thêm ảnh nguồn bằng bản lưu lạnh đầy đủ trước
khi xóa. Sau khi duyệt, truyền trực tiếp archive sparse sang thư mục mới
ở `E:\NamNN\sbk_linux\build\vm-cold-storage`, không tạo tar lớn trên
ổ đang đầy. Ổ E còn 131.947.655.168 byte tại lúc kiểm kê. Bản lưu giữ đường
dẫn, quyền, link, ảnh và báo cáo. Tính SHA-256, kiểm archive đọc được và so
manifest nội dung trước khi bỏ từng bản VM. Giữ mục không vượt kiểm tra.

[Hồ sơ B8](b8-ota-branch-abandonment-cp3-plan.md) ·
[Hồ sơ RL10](rl10-ota-transfer-interruption-plan.md) ·
[Lần đã lưu lạnh](../../build/evidence/review-b8-cp3-20261213/vm-storage-cleanup-result.json).

## Giữ tại chỗ

- Bộ OP03 đã chốt, log, source và SHA-256 nằm ở workspace Windows.
  Giữ cây build chính, dependency cache Noble, toolchain/SDK Horus R1 và
  cache QEMU dùng chung.
- Giữ checkpoint MX05 đang dùng, factory r28 làm đầu vào, A2 r29 cùng ảnh
  đối chứng, A0, B1 r27, B8, 256 mẫu IEC104 và log Horus. Không tính scratch
  RAM MX05 vào dung lượng ổ đĩa có thể dọn.
- B8 giữ `b8-full-confirm-{b1,a2,b3}`, signed cohort, ca recheck cuối,
  trạng thái/NOR cuối, preimage A4, payload và cây build B8 đã ghi giữ ở
  kế hoạch trước. RL09 giữ các checkpoint cha và ảnh ký còn dùng. Cả
  40 đường dẫn trong danh sách dọn RL09 cũ hiện đã vắng, nên không tính lại.
- RL10 giữ `seed`, `web`, `https`, `https-retry`, ảnh `*-activated`,
  `web-cold` và `web-fallback`. Ba thư mục thử `web`, `https` và
  `https-retry` vẫn xuất hiện trong lineage, input hoặc lệnh replay.
- Giữ cây BSP `/var/tmp/h61`. `output/update/Image/update.img` trùng SHA-256
  với ảnh base-04 trên Windows. Rootfs output trùng bản prebuilt. Cả hai
  tệp vẫn là đích của symlink vendor dưới `output/`, nên loại khỏi phép tính.
  Các bản VMDK/snapshot VMware, khóa ký và dữ liệu thiết bị cũng được giữ.

Ngay trước khi dọn cần kiểm lại đường dẫn chuẩn, owner, cùng filesystem,
mount, tiến trình mở và phụ thuộc mới. Chỉ áp dụng danh sách A/B đã duyệt.
Sau mỗi nhóm ghi `df` và manifest. Kiểm kê ban đầu chỉ đọc. Kết quả thực
hiện theo phê duyệt được ghi bên dưới.

## Đã thực hiện trên VMware

Đã lưu bốn archive nhóm B trên ổ E, tổng 3.672.476.799 byte. SHA-256 luồng
gửi khớp tệp nhận. Đọc lại 211 mục, đối chiếu loại, owner, mode, đích link
và SHA-256 của từng tệp thường theo manifest. Đối chiếu lại nội dung nguồn
trước khi xóa bản VMware. Hậu kiểm xác nhận cả bảy mục A/B đã vắng và các
đường dẫn checkpoint kiểm mẫu vẫn có cùng thiết bị và inode.

| Mốc ext4 `/dev/sda3` | Trống theo `df` (byte) |
| --- | ---: |
| Trước dọn | 77.406.208 |
| Sau nhóm A | 4.059.832.320 |
| Sau nhóm B và hậu kiểm | 9.023.541.248 |

Thu hồi ròng 8.946.135.040 byte (8,33 GiB). Ổ hệ thống còn 8,40 GiB trống,
`df` báo 97% sử dụng. Chưa thao tác Horus.

[Biên nhận từng mục](../../build/evidence/vmware-storage-cleanup-20261225/result.json) ·
[Hậu kiểm](../../build/evidence/vmware-storage-cleanup-20261225/postflight.txt) ·
[SHA-256 bốn archive](../../build/vm-cold-storage/vmware-ab-20261225T043611Z/SHA256SUMS).

[OP03 launcher VMware](../../build/evidence/op03-production-launcher-vmware/receipt.md)
