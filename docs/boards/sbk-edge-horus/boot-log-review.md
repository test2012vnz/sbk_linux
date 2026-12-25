# Rà log boot OK3562-C — 07/12/2026

Đây là review lịch sử bản trước sửa. Log mới08/12 của b2-sbk-net-02 đã boot/
SSH được và hai Ethernet nhận DHCP; xem [review mới và kết quả sau RESET](lab-network-ssh.md#rà-log1156-và-kiểm-hai-cáp-sau-reset--08122026).

Phạm vi: khảo sát log và config/source hiện tại, đề xuất sửa; chưa sửa code,
build hoặc nạp lại. File người dùng cung cấp có tên thực tế
[log.txt.txt](../../../log.txt.txt), 147376 byte, SHA256
`e427eefb8fd93d6489f712b9443b38994111dbce1f342ca1375267d48e60c466`.

## Kết luận

Board nạp được kernel/rootfs và cuối cùng có getty `sbk-edge login:`, nhưng
**boot chưa đạt**. Có lỗi dependency trong pre-init dẫn vào Emergency Mode.
Đánh giá trước đây chỉ dựa trên prompt login chưa phản ánh lỗi này. Vấn đề
không chỉ là thiếu mật khẩu tài khoản lab.

Log chứa lượt recovery và lượt normal, xen cả output kernel được in lại.
Không coi mọi dòng liên tiếp là tiến trình kernel đơn tuyến. Hash kernel
`e86275fb5ca06f877b4dab88a9d4a51544a16296a0bcd7d84459de25956eb3d3`
và DTB `bb6cc48c68ccaf4afad59e7059d5706307edb44ec142c9082e94039ce74a4dfe`
in trong FIT khớp output build R2/SBK còn lưu ở VM.

## Các mục phải xử lý

| Ưu tiên | Bằng chứng | Đối chiếu và đề xuất |
| --- | --- | --- |
| P0: thiếu stat | Log 1745–1747: stat command not found, SBK pre-init failed: OS state permissions | BusyBox thực tế tắt CONFIG_STAT và CONFIG_FEATURE_STAT_FORMAT, target không có binary stat. Bật cả hai trong busybox.fragment, audit mọi utility script boot gọi và kiểm bằng rootfs ARM thực. Không bỏ kiểm owner/mode để lách lỗi. |
| P0: boot tiếp sau pre-init lỗi | Log 2130–2132 vào Emergency Mode; 2152 sulogin bad salt; 2158 Starting default target rồi 2293 login | fail() hiện exec systemd emergency.target. Source systemd 250 bỏ qua status fork_wait(sulogin), rồi gọi default target. Cần gate ngăn normal boot/service phụ thuộc nếu pre-init chưa thành công, đồng thời có đường maintenance hợp lệ. Log không xác định thao tác phím nào của người dùng trước khi thoát emergency. |
| P1: thiếu truy cập lab | sbk-maint có password *, root login khóa; chưa provision public key | Cần console provisioning được duyệt cho lab, giữ credential ngoài source/log/export và kiểm cả trường hợp mật khẩu đúng/sai. Không suy sulogin bad salt thành mật khẩu người dùng đã nhập sai. |
| P1: mode config sai | Log 2116, 2122–2127, 2196: unit/conf marked executable | Target xác nhận các file này mode 0755. Chuẩn hóa config/unit/fstab thành 0644 và script cần chạy thành 0755 ở hook Linux, kiểm mode trong image. Không dựa vào mode NTFS/HGFS. Đây là warning không trực tiếp gây pre-init fail. |

Pre-init dừng trước bước tạo/xác nhận machine-id, seed `/var` và bind state
systemd. Log 2121 cho thấy systemd tự khởi tạo machine ID; chưa chứng minh
identity bền vững, quota `/var` hoặc OS state lifecycle đúng thiết kế.
`prepare-data.sh` cũng dùng stat nên cần kiểm lại NetworkManager/chrony/SSH
sau khi sửa. Log có nftables finished, chưa đủ để kết luận toàn bộ network/
time/SSH service hoạt động đúng.

## Các điều chỉnh theo capability và inventory

| Mục | Nhận xét và việc cần làm |
| --- | --- |
| BPF và sandbox | Log 2189 báo systemd-journald không có BPF/cgroup firewalling; kernel tắt BPF_SYSCALL. Theo README systemd 250, policy IP BPF cần BPF/SYSCALL/JIT/CGROUP_BPF tương ứng. Banner systemd còn -SECCOMP dù kernel có SECCOMP_FILTER; phải chọn userspace libseccomp nếu dùng SystemCallFilter. Chốt các policy thật sự cần rồi đồng bộ kernel/userspace, không coi warning này là bằng chứng nftables thất bại. |
| RTC | pcf8563@51 lỗi I2C, trong khi rx8010@32 đăng ký rtc0 và đặt giờ thành công (1784–1788). DTS R2 bật cả hai; xác minh chip của revision board, tắt node RTC không hiện diện, giữ RX8010. Chưa có test giữ giờ qua mất nguồn. |
| Camera/touch/display/media | Nhiều sensor không đáp ứng và graph camera chưa có endpoint. Với profile SBK headless không dùng chúng, đề nghị disable đúng các node sau khi xác nhận inventory; giữ các provider/shared clock/power/pinmux cần thiết. Không xóa hàng loạt driver theo chữ failed trong log. |
| PCIe | Log link timeout đến khoảng 12,4 s. Đáng chú ý, PCIe trong DTB build đã disabled nhưng runtime vẫn probe; cần đối chiếu live DT và fixup của U-Boot blob R2 trước khi đề xuất patch. Không coi đổi một status trong DTS nguồn chắc chắn có hiệu lực trên board. |
| Wi-Fi | Thiếu regulatory.db; nếu dùng Wi-Fi phải đóng gói database và chốt country policy đúng deployment. Nếu capability không dùng, loại phần tương ứng sau inventory. Không tắt kiểm regulatory để che lỗi. |

## Chưa có lý do sửa theo các dòng sau

- Invalid GPT xuất hiện khi SPL thử MMC2; sau đó U-Boot nhận eMMC mmc0,
  PartType EFI, Linux thấy mmcblk0 p1..p9 và mount root mmcblk0p6 readonly.
  Log cũng có thẻ SD/FAT riêng. Chưa đủ bằng chứng GPT eMMC hỏng; không
  đề nghị erase/repartition từ các dòng này.
- Android image load failed được theo sau bởi FIT sha256 OK và boot Linux;
  đây là nhánh fallback, chưa là lỗi chặn boot SBK.
- Missing plymouth là lệnh optional của emergency.service, không là nguyên
  nhân chính. EFI/DMI không có trong đường boot này cũng không tự là lỗi.
- Ethernet đã probe hai MAC, nhưng chưa có bằng chứng link/traffic. Chưa
  chỉnh PHY/clock/regulator chỉ từ warning và chưa gán WAN/LAN theo eth0/1.

Thông tin inventory sơ bộ từ log: RAM LPDDR4 1024 MB; eMMC 7,28 GiB; SD
7,44 GiB đang hiện diện; kernel 5.10.198, model Forlinx OK3562 Board. Đây
không thay kiểm inventory/capacity/IO thực tế cho sản phẩm.

## Phạm vi sửa đề nghị để duyệt tiếp

1. Mục tiêu đầu tiên: boot thẳng qua pre-init, có truy cập lab và mode file
   đúng. Sửa `packaging/buildroot/board/sbk-edge-horus/busybox.fragment`, các hook/
   overlay pre-init/auth/getty, cùng runner/verifier/test trong
   `tools/boards/sbk-edge-horus/`. Rootfs initrd/recovery giữ vai trò riêng.
2. Kiểm target utility trong rootfs ARM, owner/mode thật của image, đường
   boot thành công/lỗi thiếu utility hoặc data, việc emergency không tự
   mở normal target, login lab và policy SSH. Các phép CP1/file/SDK cũ chỉ
   được dùng lại trong phạm vi dependency/flags không đổi.
3. Giữ ABI, UID, GPT và userdata; không migration/xóa dữ liệu. Xuất rootfs
   riêng kèm checksum để người dùng nạp partition sau khi xác nhận mapping.
   Xác minh lại trên board, thu serial và trạng thái unit/mount/identity.
4. BPF/seccomp và DTS headless là scope kernel/capability riêng sau khi
   chốt policy/inventory; sửa DTS cần kiểm live DT và boot lại. Không tự
   kèm thay bootloader, A/B, IO control hoặc flash vào lượt chỉ rà log này.

Người dùng đã duyệt các lỗi bắt buộc/quyền file/console lab, build rootfs
riêng giữ userdata. [Triển khai và kết quả rootfs](console-lab-rootfs.md)
ghi trạng thái sau rà log; báo cáo này giữ bằng chứng của bản 11. Các mục
kernel/capability vẫn là đề xuất riêng. Source/config/script ở Windows;
VM chỉ chứa build mirror/cache và chạy kiểm.
