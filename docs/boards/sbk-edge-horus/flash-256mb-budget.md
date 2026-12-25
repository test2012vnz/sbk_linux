# Ràng buộc lưu trữ 256 MB cho image SBK

Ngày 08/12/2026. Yêu cầu mới: tổng bộ nhớ lưu trữ eMMC hoặc NAND của
hệ thống đích tối đa 256 MB. Người dùng xác nhận **chưa chốt loại flash**.
Đây là ràng buộc storage, tách khỏi profile RAM 256 MiB đã có.
Trạng thái: bước2 đo footprint/lập phương án đã được duyệt và hoàn thành
báo cáo OS/partial app; xem [số đo và ngân sách cuối](footprint-audit.md).
Chưa có layout/image mới được nạp hoặc bằng chứng full product fit.
[Thứ tự triển khai và scope đề nghị duyệt](implementation-roadmap.md).

Horus compact eMMC lab đã build `horus-r1-compact-01`. File nạp 138.805.834
byte, layout cần tối thiểu 253.772.288 byte gồm GPT dự phòng. Đã ghi và đọc
lại các vùng trên file disk 256.000.000 byte. Bản này dùng kernel nền
nén LZ4 theo zboot R1, SquashFS XZ, slot B và vùng staging dành chỗ.
Số đo dưới đây lưu kết quả khảo sát trước build compact.
[Layout và kết quả compact](linux61-baseline.md#firmware-compact-emmc-256-mb).

## Phương án thu hồi recovery cho rollback A/B

Đã build profile lab `horus-r1-compact-ab-02` theo phạm vi người dùng
duyệt. Xem layout, artifact và phạm vi đã kiểm trong
[tài liệu compact A/B](compact-ab.md). Phương án dưới đây lưu ngân sách
và trình tự thiết kế trước khi build.

`horus-r1-compact-01` có recovery 58 MiB, boot một slot và để trống
`boot_b`, `rootfs_b`, `ota_stage`. BSP R1 đã build dùng
`RK_AB_UPDATE` tắt. Việc thu hồi recovery cần đi cùng boot selector
và cơ chế xác nhận hạn chế số lần boot thử.

| Vùng đề xuất | MiB |
| --- | ---: |
| Loader, GPT đầu đĩa, U-Boot, env và misc | 20 |
| Slot A, boot 24 và rootfs 32 | 56 |
| Slot B, boot 24 và rootfs 32 | 56 |
| `userdata` ext4 dùng chung | 48 |
| Staging OTA | 56 |
| **Tổng trước GPT dự phòng** | **236** |

Tính thêm 33 sector 512 byte cho GPT dự phòng, cần 247.480.832 byte.
Còn 8.519.168 byte dưới trần 256.000.000 byte. Đây là ngân sách layout,
cần kiểm lại file gói, FIT, rootfs đã tích hợp công cụ boot và bundle
ký thực tế trước khi chốt. Dành đường cứu qua USB Loader/Maskrom và xác
minh trên board lab trước khi bỏ recovery onboard.

1. Đối chiếu U-Boot R1 trên đúng board. Kiểm đường nạp FIT theo slot với
   PARTUUID riêng, reset khi mất health, khả năng lưu trạng thái boot
   chống lỗi ghi và đường nạp lại bằng USB. Defconfig hãng khai báo
   `ENV_IS_IN_BLK_DEV`. Cần xác minh offset, format và khả năng lưu dư
   trước khi tạo config ghi env. Nếu phải rebuild U-Boot, dùng source
   khớp BSP và giữ recipe trong repo Windows.
2. Thêm profile, parameter, lựa chọn slot và gói xác nhận boot riêng
   trong `packaging/buildroot/board/horus-r1-compact-ab/` cùng cấu hình
   Buildroot có liên quan. Mở rộng kiểm đóng gói Horus trong
   `tools/boards/sbk-edge-horus/`. Seed hai cặp kernel/rootfs có thể boot
   trong một `update.img`. Mỗi kernel đưa Linux tới rootfs đúng slot.
3. Khi thử bản mới, ghi slot không chạy sau khi xác minh bundle, đặt slot
   đó làm trial và lưu bộ đếm trước khi boot. Đề xuất hai lần thử. Xác
   nhận khi đúng slot, mount `/data` và health cục bộ đạt. Nếu kernel lỗi,
   watchdog reset hoặc hết hạn xác nhận, lần boot sau chọn bản đã xác
   nhận. Sau khi đổi layout lần đầu, OTA và rollback dùng chung
   `userdata` 48 MiB và giữ schema tương thích giữa hai slot.
4. Kiểm trước trên file eMMC 256.000.000 byte. Sau khi có quyền nạp, kiểm
   COM9 trên board với A và B, trial thành công, kernel/FIT lỗi, userspace
   chưa xác nhận, cắt nguồn lúc lưu trạng thái và dữ liệu qua rollback.
   Nạp layout lần đầu cần backup/restore dữ liệu theo file. Windows giữ
   source/config/script. VM chỉ thực thi build. Ghi riêng kết quả mô hình
   và board thật.

[OTA U-Boot trong repo](../../development/ota-qemu-uboot.md) ·
[RAUC và U-Boot](https://rauc.readthedocs.io/en/latest/integration.html#u-boot).

## Số đo và đề xuất cho Horus R1 ngày 10/12/2026

Gói `horus-r1-headless-05-full-01` có 381.620.810 byte (363,94 MiB).
`userdata.img` mẫu của Forlinx chiếm 146,59 MiB, rootfs ext4 104,02 MiB,
recovery 57,74 MiB và boot 46,64 MiB. Thay filesystem userdata mẫu bằng
ext4 sạch 16 MiB cho gói cài mới ước tính còn 244,69 MB (233,36 MiB).
Con số này là phép tính theo payload và overhead hiện tại. Chưa build
gói 16 MiB đó. [Manifest gói R1](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05-full-01/build-manifest.json).

GPT R1 cấp 2 GiB cho `userdata` và đặt rootfs tại byte 2.403.336.192
(2.292 MiB). Muốn chạy trên flash 256 MB cần layout mới cho toàn bộ các
vùng. Gói cài mới với ext4 sạch 16 MiB vẫn có cùng layout R1 trên eMMC
lab và vẫn thay userdata cũ khi nạp tổng.
[Parameter R1](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-headless-05-full-01/parameter.txt).

Phép đo trên Ubuntu VM dùng rootfs đã xác minh của `horus-r1-headless-05`.
`debugfs rdump` qua fakeroot đọc được đúng 74.661.552 byte file thường.
`mksquashfs -no-xattrs` khớp cấu hình SquashFS của kernel R1. Kernel
được trích từ FIT R1 và nén thử bằng `gzip -n -9`.

| Thành phần thử | Byte | MiB |
| --- | ---: | ---: |
| Kernel trích từ `boot.img` | 47.864.320 | 45,65 |
| Kernel gzip | 17.366.879 | 16,56 |
| Rootfs SquashFS gzip | 27.623.424 | 26,34 |
| Rootfs SquashFS XZ | 21.626.880 | 20,63 |

Kết quả gzip qua `gzip -t`, hai filesystem đọc được superblock bằng
`unsquashfs -s`. Kernel R1 có SquashFS XZ. Kích thước nén chưa được xác
nhận khi boot từ U-Boot R1 và chưa gồm ứng dụng SBK. Kernel gzip hiện
vượt ngân sách 8 MiB đã đề xuất cho mỗi slot. Đã dọn output thử khỏi VM.

### Phạm vi đề nghị duyệt cho bản compact eMMC lab

Tạo defconfig Buildroot riêng, fragment kernel và parameter GPT cho
Horus compact trong `packaging/buildroot/`. Rootfs dùng SquashFS XZ chỉ
đọc, `/data` dùng ext4 riêng. Giảm kernel/module theo phần cứng lab đã
chốt, gồm eMMC, hai Ethernet, console, RS485, RTC và watchdog. Tính
recovery, hai slot, staging theo OTA và dung lượng dữ liệu/dự phòng trước
khi chốt layout. Thêm phép kiểm dung lượng vào runner Horus trong
`tools/boards/sbk-edge-horus/` và xuất một `update.img` có checksum. Source,
config và script ở Windows, Ubuntu VM chạy build.

Kiểm layout trên file disk image giới hạn 256.000.000 byte, gồm LBA cuối,
GPT dự phòng, alignment và kích thước payload của từng phân vùng. So
kích thước file nạp với cùng trần, rồi kiểm boot, IO và `/data` trên board
khi có quyền nạp. Chuyển layout cần sao lưu và khôi phục dữ liệu theo file.
Gate sản phẩm còn cần đủ ứng dụng, OTA/rollback, dung lượng khả dụng và
chip lưu trữ đã chốt. Nhánh raw NAND cần geometry và backend MTD riêng.

## Vì sao image/layout hiện tại chưa phù hợp

Firmware lab b2-sbk-full-01 là RKFW khoảng 488 MiB; dữ liệu payload:

| Thành phần | MiB xấp xỉ |
| --- | ---: |
| Userdata khởi tạo ext4 | 256 |
| Rootfs ext4 | 129 |
| Boot | 41,81 |
| Recovery | 52,29 |
| Thành phần khác và container | 8,95 |

Bỏ payload userdata chỉ còn khoảng 232 MiB cho file gói. Đây chưa là
bằng chứng chạy vừa flash 256 MB: image hiện chưa tích hợp ứng dụng SBK,
chưa dành ngân sách A/B/staging và vẫn mang layout R2 nhiều GiB.

Factory parameter R2 đặt rootfs bắt đầu LBA 0x78000, sector 512 byte,
tức **240 MiB**; riêng partition rootfs có 0xc00000 sector = **6 GiB**.
Boot/recovery/backup đã chiếm vùng lớn trước rootfs. Vì vậy cần layout
khác; không thể chỉ nén file hoặc bỏ userdata rồi gọi là hỗ trợ 256 MB.
Nguồn: build/boards/ok3562-c/artifacts/factory-r2-parameter.txt và
artifacts/b2-sbk-full-01/package-components.json.

256 MB thập phân bằng khoảng 244,14 MiB; 256 MiB là 268435456 byte.
Trong lúc chưa có mã chip/dung lượng khả dụng, dùng 256000000 byte làm
trần bảo thủ cho kế hoạch, chưa coi toàn bộ là vùng payload sử dụng được.
Phải chốt dung lượng báo thực, alignment và phần dự phòng theo thiết bị.

## Hai backend cần khảo sát

| Thiết bị/BSP thực tế | Hướng khảo sát |
| --- | --- |
| eMMC hoặc managed flash được Linux cung cấp như block device | Layout block gọn; root readonly nén như SquashFS là ứng viên, vùng state ghi riêng như ext4 |
| Raw NAND/SPI NAND được BSP cung cấp qua MTD | Kiểm ECC/OOB, eraseblock, bad-block reserve và hỗ trợ boot; khảo sát UBI/UBIFS phù hợp MTD |

SquashFS là filesystem nén chỉ đọc, phù hợp đánh giá cho rootfs embedded.
[Tài liệu kernel](https://docs.kernel.org/filesystems/squashfs.html).
UBIFS làm việc qua UBI trên MTD, khác filesystem block thông thường; UBI
xử lý giới hạn wear/bad block của raw flash.
[Tài liệu kernel](https://docs.kernel.org/filesystems/ubifs.html).

Không chọn chỉ theo tên vật lý NAND: phải xác định BSP expose MTD hay
FTL/block, boot ROM/U-Boot hỗ trợ gì, và geometry thực. Chưa hứa một image
nhị phân dùng chung cả eMMC và raw NAND.

## Kế hoạch audit/thiết kế trước khi triển khai

1. Khi chọn board/chip: ghi model, dung lượng usable, erase/page size,
   ECC/OOB, bad-block policy, driver/bootloader và đường recovery/nạp.
2. Đo rootfs đã cài thực, executable/thư viện ứng dụng Release đã strip,
   module/firmware/kernel và kích thước root nén thử. Không lấy size tar/
   zip tải xuống làm dung lượng thực phải dành trên flash.
3. Rà package/driver theo capability cần dùng, giữ networking/IPsec,
   crypto/certificate verification và service ownership. Không hạ phiên
   bản thư viện hoặc xóa provider/clock/pinmux chỉ để giảm file size.
4. Kiểm kernel nén và rootfs nén với đúng BSP/U-Boot trước khi chốt format.
   Tính cả RAM/CPU giải nén theo giới hạn RAM riêng; không suy giảm flash
   đồng nghĩa còn đủ RAM.
5. Lập ngân sách bao gồm bootloader/metadata, cặp kernel/rootfs/app A/B,
   cấu hình/identity, dữ liệu/outbox/history có quota, staging OTA và dự
   phòng thiết bị. Không âm thầm bỏ A/B/rollback/recovery để vừa storage.
   Chưa có bảng partition cuối hoặc cam kết size mỗi slot.
6. Xác định backend OTA cần full bundle file hay streaming đã xác minh.
   Nếu cần lưu cả bundle, phải tính staging vào 256 MB. Không mặc định
   inactive slot thay được mọi staging hoặc giữ cả image trong RAM.
7. Profile/build phải từ chối khi tổng partition/volume/overhead vượt
   dung lượng thực hoặc slot không chứa nổi artifact. Phân biệt gói nạp,
   dữ liệu ghi vào flash và kích thước filesystem/volume provisioned.
8. CP theo backend: config/schema/size gate, boot với layout đích, seed
   state/idempotence, quota/full-disk, cập nhật/rollback và power-cut.
   Với NAND cần evidence trên backend/chip phù hợp; chỉ build pass hoặc
   rootfs QEMU không thay cho kiểm raw NAND/boot ROM.

Codebase và dependency lock dùng chung; storage profile/backend thay đổi
theo phần cứng. Source/config/script canonical ở Windows, VM chạy build.
Thông số layout/kernel/filesystem và migration mới cần kế hoạch/duyệt
riêng sau audit và chọn backend.

## Quan hệ với board test và kế hoạch IP/SSH

OK3562-C hiện đang kiểm lab theo R2 trên eMMC dung lượng lớn hơn 256 MB.
Không tự repartition/erase board test hoặc biến rootfs update giữ userdata
thành migration sang layout mới. Bản lab R2 chưa được công bố tương thích
flash 256 MB.

Kế hoạch DHCP/SSH vẫn là bring-up trên board test; kết quả network/SSH
có thể dùng để kiểm phần mềm nhưng không thay nghiệm thu footprint của
image sản phẩm. Profile storage 256 MB phải có size evidence riêng; không
chép mock hardware profile hoặc layout QEMU lên board thật.

Công cụ đo đã thêm trong tools/boards/sbk-edge-horus; source/build/runtime của
image net02 giữ nguyên. Chưa tạo/nạp image layout256MB hoặc nhận full fit.
