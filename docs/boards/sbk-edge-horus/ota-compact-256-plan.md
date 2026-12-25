# Đề xuất Horus compact với OTA ký số và B8

Ngày 15/12/2026. Người dùng đã duyệt phương án compact. Đích là Horus R1 eMMC, với cả
`update.img` và layout tối đa **256.000.000 byte**, cùng profile RAM
**256 MiB**. Giữ hai slot boot, quy trình OTA ký số, hai lượt trial cho
B1 và ca hủy trước ghi slot rồi replay B8 với A2.

## Số đo và layout đề xuất

R4 có `update.img` 592.644.682 byte và layout 608.190.976 byte kể cả GPT
dự phòng. P9/p10 lần lượt là 144/256 MiB. Một bundle R4 là 51.140.581
byte (48,77 MiB). Hai bundle factory và một ứng viên đã chiếm 153.421.743
byte, trước metadata, ext4 và bản sao ứng viên trong staging. Rootfs R4
là 33.120.256 byte trước padding, còn 434.176 byte trong mỗi slot 32 MiB.
[Số đo RKFW](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-bench-schema-r4-20261214/evidence/package-check.json) ·
[Seed factory](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-bench-schema-r4-20261214/evidence/seed.json).

| Vùng | R4 (MiB) | Compact (MiB) | MiB đầu trong layout compact |
| --- | ---: | ---: | ---: |
| Loader, khoảng đầu đĩa, GPT chính, U-Boot, env, misc | 20 | 20 | 0 |
| Slot A, FIT 24 và rootfs 32 | 56 | 56 | 20 |
| Slot B, FIT 24 và rootfs 32 | 56 | 56 | 76 |
| p8 `userdata` | 48 | 36 | 132 |
| p9 `ota_stage` | 144 | 64 | 168 |
| p10 `ota_archive` | 256 | 10 | 232 |
| **Tổng trước GPT dự phòng** | **580** | **242** | |

- **Layout dự kiến 253.772.288 byte**, gồm 33 sector GPT dự phòng, dư
  **2.227.712 byte** so với trần. Giữ p1–p7, offset boot state, thứ tự
  phân vùng và PARTUUID hai rootfs. P8 giữ LBA đầu, p9 và p10 đổi LBA.
- **`update.img` ước tính 238.225.994 byte**, lấy ảnh R4 trừ 338 MiB chênh
  tổng p8–p10. Phải cân file RKFW sau khi đóng, đọc lại và kiểm payload
  tối đa 24/32 MiB mỗi slot. Phần dư 434.176 byte của rootfs R4 cần được
  đo lại khi build reader và Root mới.
- **P9 64 MiB** dành một bundle tối đa 50 MiB, journal ext4 dự kiến
  4 MiB, mục tiêu giữ trống ít nhất 8 MiB, và tối đa 2 MiB cho metadata
  filesystem cùng control files. Kiểm bằng số block khả dụng thật khi
  stage và prepare một gói chạm trần.
- **P10 10 MiB** dành 4 MiB cho journal, tối đa 1 MiB cho metadata
  filesystem, 1 MiB cho tối đa bốn bộ bằng chứng (256 KiB mỗi bộ), 2 MiB
  cho references, context/selection, receipt, last-good, reservation và
  B8 index, và 2 MiB trống dự phòng. 256 KiB đủ chứa giới hạn hiện hành
  của CMS (64 KiB) và release manifest (128 KiB), còn 64 KiB cho record
  liên kết và overhead. Giữ quota B8 và số record hiện hành trong bài
  đo đầy kho. Cả p8 cần được đo với dữ liệu factory, credential, hai
  nhánh cấu hình, một nhánh đang prepare và archive SQLite theo profile.
  Nếu ext4 hoặc trạng thái thực vượt phân bổ, dừng ở mốc đo và cập nhật
  ngân sách trước khi chốt layout.

## Luồng cài, bằng chứng đã cài và RAM

1. **Một bản staging trên p9.** Supervisor chuyển B1 hoặc A2 theo luồng
   vào tệp tạm của staging dưới khóa job. Root ghim inode, kiểm SHA-256,
   rồi nhận chính tệp trên cùng ext4 bằng rename và fsync. `ready` của
   staging xác nhận identity của byte đã lưu. Root kiểm chữ ký và toàn bộ
   verity trước khi báo `horus_ota_staged`, và kiểm lại khi reserve/cài.
   Plan/marker lưu cùng identity và trạng thái bền vững.
   Kiểm retry ở ranh giới nạp, rename và công bố `ready`. Giữ owner/mode,
   deadline, khóa và chỉ nhận một job đang chiếm staging.
2. **Bằng chứng ký số nhỏ trên p10.** Lưu nguyên CMS inline của RAUC
   verity và `sbk-release.json` từ bundle đã xác minh đầy đủ, cùng record
   Root ràng buộc digest bằng chứng với bundle, job, slot và generation.
   Khi mở lại, dùng verifier RAUC đã khóa phiên bản để kiểm lại CA,
   purpose code signing, thời hạn và manifest. Đối chiếu digest release,
   board/ABI/layout/schema/security floor, bootname và kích thước/hash
   đã ký với FIT/rootfs đọc trực tiếp từ slot, gồm kiểm phần padding.
   Giữ kiểm ELF/note reader, owner/metadata, install context, selection,
   receipt và last-good. Commit nguyên tử trước khi cho phép arm. Giữ cả
   bằng chứng của slot chạy và fallback, giữ record đang tham chiếu qua
   crash/reopen, thu hồi theo quota và fence bền vững.
   [RAUC 1.15.2, verity và CMS](https://rauc.readthedocs.io/en/v1.15.2/reference.html#verity-format).
3. **Phân quyền theo loại bằng chứng.** Chỉ bundle đầy đủ còn trong p9
   và đã qua verity mới có quyền cấp dữ liệu cho cài slot inactive.
   Bằng chứng p10 chỉ xác thực các byte đã nằm trên slot để kiểm lại,
   công bố reference, arm/confirm, rollback và B8. `b8-close` vẫn phải
   đo cặp installed, last-good và dấu hủy đúng identity, plan, epoch và
   generation. Giữ dấu hủy và input replay sau khi đã lưu fence bền vững.
   Bộ đọc startup Manager v1/v2 dùng các kiểm tra R4.
4. **Giảm RAM lúc ghi.** R4 giữ hai ảnh đã giải nén trong `memfd` cùng lúc
   (24 + 32 = 56 MiB). Đề xuất kiểm hash cả hai ảnh theo luồng trước lần
   ghi đầu tiên, rồi giữ tối đa một ảnh trong `memfd` có seal, kiểm lại
   kích thước/hash, ghi và đọc lại dưới cùng intent, lease và deadline.
   Đóng ảnh FIT trước khi giải nén rootfs. Trần riêng của bộ đệm ảnh giảm
   từ 56 xuống 32 MiB, tức 24 MiB theo phép tính. Giữ I/O theo khối và
   đếm cả page cache, kernel, tmpfs và các dịch vụ trong số đo toàn guest.
   Ghi dở slot inactive giữ A ổn định, chặn công bố/arm và chỉ tiếp tục
   qua contract khôi phục của đúng job.

Đổi layout hash và version của định dạng reference/bằng chứng cục bộ khi
cần. Bộ compact dùng factory A/B, B1 và A2 ký cùng đợt, cùng layout hash
mới. Bundle R4 bị chặn ở kiểm layout. Chuyển từ R4 bằng ảnh factory có
thay p8–p10, cần sao lưu theo file và đối chiếu những dữ liệu được phép
khôi phục. Job đang dở của R4 kết thúc ở mốc backup hoặc làm lại trên
compact bằng job mới. Phạm vi triển khai kế hoạch này dừng ở ảnh nạp và
bằng chứng VMware. Thao tác trên eMMC thật theo lượt được ủy quyền riêng.

## Phạm vi và điều kiện nghiệm thu VMware

| Mốc | Cách kiểm và điều kiện đạt |
| --- | --- |
| CP0, dung lượng | Dùng layout compact trong `packaging/buildroot/board/` và mở rộng recipe Horus hiện có trong `tools/boards/sbk-edge-horus/`. Tạo GPT trên **file 256.000.000 byte**. Đo block/inode bằng ext4 thực với một bundle tới 50 MiB, record p10 đầy quota và `/data` có nhánh prepare. Build thử Root/reader ARM64, cân FIT/rootfs và kiểm `e2fsck -fn`. |
| CP1, contract | Sửa staging/verifier/installer trong `platform/linux`, sandbox/Root/pipeline/catalog B8 trong `apps/update-agent` và ingress Supervisor. Dùng test hiện có của Root/Manager/Supervisor và thêm regression cho seal, một bản staging, xác thực CMS inline, sai CA/hết hạn/sai layout/slot/hash, sai quyền hoặc đường dẫn, ảnh slot bị đổi, reader cũ, đầy quota và ngắt giữa ghi FIT/rootfs hoặc trước publish. Ca lỗi phải chặn ghi trái scope, chặn arm và giữ được nguồn boot ổn định. |
| CP2, boot và RAM | Build `update.img` thật, unpack RKFW, đối chiếu GPT chính/dự phòng, SHA-256, mode/UID/GID, CA `0600` và dung lượng. Trong VMware chạy QEMU ARM64 `-m 256`, kernel guest có GPT, virtio-blk, ext4 và SquashFS XZ. Mount rootfs từ đúng partition trên đĩa, dùng initramfs bootstrap nhỏ nếu cần. Chạy Manager/Runtime/Connector, polling và Supervisor trong các pha boot, stage, prepare, install, confirm, rollback và B8. Ghi `MemTotal`, `MemAvailable` thấp nhất, PSS đỉnh, tmpfs, swap, OOM và usage flash. Điều kiện RAM là không swap/OOM và `MemAvailable` thấp nhất ít nhất 25% `MemTotal`, theo profile hiện hành. |
| CP2, B1 rollback | Dùng một bản sao sạch của đĩa compact, stage/prepare B1, ghi và đọc lại B, lưu reference rồi arm hai lượt. Dùng boot selector của lab tiêu ticket từ `misc` bền vững để chọn rootfs qua mỗi reboot. Chặn health/NTP xác nhận, quan sát B trial hai lượt rồi A stable. So hash slot A, journal, receipt và dữ liệu/registry trước/sau. Kiểm nhả source hold sau fallback. |
| CP2, A2 và B8 | Dùng bản sao sạch thứ hai của cùng ảnh, cài B1, cho confirm, boot lạnh B và nhả hold. Stage/reserve/prepare A2 nhắm A, hủy trước ghi slot và chạy `b8-close`. Ghi nhận lần đóng đầu và dấu hủy bền vững. Replay sau khi mở lại store và sau reboot. So SHA-256 của FIT/rootfs, `misc` và registry với mốc ngay sau lần đóng đầu, kiểm reserve/prepare lại cùng identity bị chặn. Xác minh số lần install/arm A2 bằng 0 và số lần thay đổi registry do close đúng 1. |

VMware dùng đĩa file và adapter media dành riêng cho harness để chạy
cùng logic Root/Manager và boot journal. Kiểm Root trong ảnh nạp vẫn từ
chối virtio ở cổng eMMC. Dùng boot selector guest để kiểm chuỗi reboot
và lựa chọn slot. FIT RK3562, U-Boot Horus, CID, timing watchdog và mất
nguồn trên eMMC thật cần bằng chứng COM9/HIL riêng. Bộ R4 từng kiểm guest
768 MiB, nên không dùng kết quả đó cho tiêu chí RAM compact.

Sau khi đạt các điều kiện VMware, xuất `update.img`, `B1.raucb`,
`A2.raucb`, manifest, `SHA256SUMS` và báo cáo gồm số byte thực, RAM theo
pha, serial A/B, kết quả replay và các ca còn chờ trên Horus. Cập nhật
`compact-ab.md` và `SESSION.md` cùng đợt triển khai.

## OTA qua Web LAN cho Horus compact

Ưu tiên một trang cập nhật nhỏ trong PL10. Quản trị viên mở IP LAN
của Horus qua HTTPS, chọn một bundle `.raucb`, xem kết quả xác minh,
rồi xác nhận **Cài và khởi động lại**. Khi kết nối lại, Web đọc kết
quả theo cùng job và phân biệt đã nhận gói, đã xác minh, đã cài,
đang thử slot, đã xác nhận và đã rollback.

Đường upload và đọc status của RL10 đã có kết quả LAB. Bản LAN PL10
hiện từ chối cấu hình OTA và ảnh r18 chỉ có chuỗi cài Horus qua công
cụ bench. Đợt này nối hai đường bằng socket xác thực UID. Manager Web
chỉ phục vụ giao diện và yêu cầu của admin trên HTTPS LAN quản trị,
với Origin và IP SAN khớp. Chủ OTA trên Horus giữ một job và một bản
bundle trên p9, tối đa 50 MiB. Job lấy release và slot đích từ gói
đã xác minh và trạng thái boot hiện tại. Chủ OTA yêu cầu maintenance
trước khi Root ghi inactive slot. Root tiếp tục đọc lại, arm, xác
nhận hoặc rollback theo luồng r18. Trạng thái sau reboot lấy từ
receipt bền vững của cùng job.
[HTTPS LAN PL10](../../development/pl10-manager-https.md#truy-cập-bằng-ip-lan-của-board) ·
[Đường upload RL10](../../development/rl10-ota-transfer-interruption-plan.md#đường-nhận-gói-đã-triển-khai).

Phạm vi dự kiến gồm HTML PL10, Manager Web và schema, đường nhận
gói/trạng thái trong update-agent, Supervisor/Root Horus và recipe
ARM64. Giữ mặc định loopback, bật OTA LAN riêng cho profile Horus
thử. Giữ layout, định dạng bundle ký và kiểm tương thích của r18.
Đo footprint Manager Web và receiver trước khi đóng ảnh. Rootfs
r18 hiện còn 1.011.712 byte trong mỗi slot trước padding.

Kiểm trước trên VMware bằng bundle thật của cohort thử. Ca đạt
gồm upload, xác minh, cài và đọc kết quả sau reboot từ Web. Ca âm
kiểm người dùng thường, Origin sai, đường WAN, bundle sai chữ ký
hoặc layout, upload đứt và gửi lặp cùng job. Kiểm một bản staging,
trần 256 MB flash và 256 MiB RAM. Việc đưa bản đầu tiên có Web OTA
lên Horus thật là mốc nạp riêng sau khi ảnh thử đạt.
