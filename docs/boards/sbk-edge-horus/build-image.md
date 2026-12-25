# Build image nền Forlinx OK3562-C R2

Target trong repository đã đổi sang **SBK Edge Horus** (`sbk-edge-horus`);
xem [quy ước tên](naming.md). Phần bên dưới mô tả BSP R2 và các lượt build
đã chạy. Tên share `sbk_ok3562_*` và thư mục artifact cũ là môi trường R2
lịch sử. Viewer mặc định đọc `build/boards/sbk-edge-horus/artifacts/`;
các build mới cần output/share tương ứng với namespace mới.

Đợt B0–B1 dựng firmware nền của Forlinx cho bench. Profile ứng dụng,
dịch vụ SBK và backend OTA thuộc đợt tích hợp sau. Firmware dùng layout
R2 và không bổ sung migration dữ liệu.

[Checkpoint B1](b1-checkpoint.md) ghi image đã build, checksum, bằng chứng
kiểm gói và phần còn cần thử trên board.

Các tệp và cách sửa cấu hình được mô tả trong [SDK và cấu hình](sdk-config.md).

## Nguồn và môi trường

- Windows giữ source chuẩn của `sbk_linux`, recipe B0–B1 và bộ cài Forlinx.
  Giữ BSP gốc bên ngoài Git. [Lock BSP R2](../../../tools/boards/sbk-edge-horus/bsp-r2.json)
  ghi checksum SHA-256, kích thước, thứ tự năm phần source, image recovery
  gốc, SDK dành cho app và commit tham chiếu do hãng cung cấp.
- Ubuntu VMware chạy build x86_64. Forlinx dùng Ubuntu 22.04 trong mục 4.1.1
  của *OK3562-C Linux 5.10.198 User's Compilation Manual V1.1*. Kiểm
  `/etc/os-release`, `uname -m` và dung lượng trống trước khi build. Manifest
  ghi OS thực tế. Khi dựng VM mới, cài
  `openssh-server` để chạy từ Windows và `open-vm-tools` cho VMware Shared
  Folders. Xác minh lại địa chỉ và khóa SSH của guest sau khi cài hệ điều
  hành.
- VMware có hai share chỉ đọc cho thư mục recipe và BSP, cùng một share
  ghi được trỏ riêng vào `build/boards/ok3562-c/artifacts` trên Windows.
  Source vendor được giải nén cho từng lần chạy trên filesystem Linux của
  VM để build script của hãng ghi được symlink, mode và đầu ra trung gian.
  Build từ tài khoản thường. Thiết lập công cụ build theo mục 3.1.4 của
  manual hãng, sau đó kiểm lỗi thiếu tool hoặc package trong log.

VM Ubuntu 20.04.6 được khảo sát ở B0 có 74 GiB trống tại thời điểm đo và
thiếu bộ công cụ build. Người dùng chọn cài Ubuntu 22.04 trước khi chạy B1.
Các kết quả preflight của VM cũ chỉ dùng để đối chiếu. Kiểm lại OS, dung
lượng, công cụ và trạng thái các share trên VM sau khi cài.

## Chạy build

Trên Windows, chạy qua Python 3. `$BspRoot` trỏ tới thư mục chứa
`Tools` và `OS image and source code`.

```powershell
python tools/boards/sbk-edge-horus/build_bsp.py --bsp "$BspRoot" verify
git rev-parse HEAD
```

Trên Ubuntu, xác minh ba share đã mount và scratch còn đủ chỗ. Tên share
dưới đây là tên dùng cho đợt này. Chạy Python qua share recipe. Truyền SHA
baseline của Windows và dùng một đường dẫn output mới cho mỗi lượt.

```bash
# Một lần trên VM Ubuntu 22.04 mới, từ phiên có quyền quản trị.
sudo bash /mnt/hgfs/sbk_ok3562_recipe/install-jammy-deps.sh
```

```bash
df -h /var/tmp
findmnt /mnt/hgfs
python3 /mnt/hgfs/sbk_ok3562_recipe/build_bsp.py \
  --bsp /mnt/hgfs/sbk_ok3562_bsp build \
  --scratch-root /var/tmp/sbk \
  --output /mnt/hgfs/sbk_ok3562_artifacts/b1-attempt1 \
  --repo-commit "$SBK_REPO_COMMIT"
```

Runner kiểm lại các archive và nối năm phần source theo đúng thứ tự vào
`tar` bằng pipe. Runner gọi `./build.sh` của hãng với các đối số
`defconfig:forlinx_ok3562_linux_defconfig`, `all` và `updateimg`. Lệnh đóng
gói được gọi riêng ở cuối để đo firmware vừa tạo và tránh lấy image còn
sót sau một lần build thành phần. Đọc `build.log` để biết phần đang chạy
hoặc lỗi cụ thể. Nếu một bước thất bại, giữ log và dùng thư mục output mới
khi thử lại.

Kernel BSP gọi `/usr/bin/env python` trong `gcc-wrapper.py`. Runner dùng
Python 3 đã chạy chính recipe và đưa alias `python` vào PATH riêng của lệnh
vendor. Toolchain R2 đã được kiểm với wrapper qua Python 3. Script loader
của đúng BSP R2 sử dụng ảnh U-Boot/SPL do Forlinx cung cấp trong
`u-boot/imgs`. Lượt build dùng những ảnh nền đó khi đóng gói.

Đặt scratch trên filesystem Linux với đường dẫn ngắn. QtWebEngine đưa
đường dẫn tuyệt đối của toolchain vào một số tên `.rsp`. Lượt
`b1-jammy-03` dừng vì tên vượt giới hạn 255 byte của ext4. Lượt
`b1-jammy-04` dùng đường dẫn `/b` trong namespace build để rút ngắn tên,
giữ đường dẫn cũ trong namespace để các phụ thuộc đã biên dịch còn truy
cập được. Thư mục QtWebEngine của lượt lỗi được giữ riêng để build lại gói
này với đường dẫn mới.

QtWebEngine của lượt `b1-jammy-04` đã biên dịch xong, nhưng bước cài target
gặp prefix sysroot gốc được QMake lưu từ trước khi đổi mount. Lượt
`b1-jammy-05` dùng lại prefix gốc để cài gói đã biên dịch, đồng thời giữ
alias `/b` cho các Makefile được sinh ở lượt trước. Khi dựng mới từ đầu,
dùng một đường dẫn ngắn và ổn định cho toàn bộ BSP, host tools và sysroot.

Có thể kiểm và giải nén trước khi hoàn tất cài công cụ build. Đặt
`BSP_ROOT` và `RECIPE` theo hai share chỉ đọc ở trên.

```bash
python3 "$RECIPE" --bsp "$BSP_ROOT" prepare \
  --scratch-root /var/tmp/sbk
```

Lấy đường dẫn ở dòng `Prepared:` và thêm `--prepared-work "$BSP_WORK"`
vào lệnh `build`. Runner chỉ nhận thư mục đã giải nén xong do chính nó
tạo dưới `--scratch-root`, có checksum khớp lock R2. Dùng một thư mục đã
prepare cho tối đa một tiến trình build tại một thời điểm. Giữ source BSP
gốc chỉ đọc và lưu `extract.log` cùng `build.log`.

## Xem log build

Xem log trực tiếp từ Windows bằng PowerShell. Thay tên thư mục bằng lượt
đang chạy. `Ctrl+C` dừng theo dõi file, build trên VM tiếp tục chạy.

```powershell
Get-Content -LiteralPath .\build\boards\ok3562-c\artifacts\b1-jammy-05\build.log -Tail 40 -Wait
```

Trong lượt `b1-jammy-05`, log từng tác vụ Buildroot/Ninja được đưa từ VM
về Windows tại `b1-jammy-05/buildroot-live.log`. Tiến trình chuyển log
bắt đầu từ 100 dòng gần nhất tại thời điểm mở và dừng theo tiến trình build.

### Xem log qua cổng cố định

Mở [viewer](http://127.0.0.1:8765/) trên Windows. Viewer lấy dữ liệu
từ thư mục artifact. VM ghi log qua share hiện có. UI chọn lượt mới nhất
và có thể đổi sang các lượt trước để xem lỗi. Mỗi lượt hiển thị giai đoạn,
giờ cập nhật và trạng thái đang chạy, hoàn tất hoặc lỗi dựa trên kết quả
của runner. Log tổng và log chi tiết có nút chọn riêng.

Khởi động lại viewer từ root repo bằng Python 3 nếu tiến trình đã dừng.
Tham số `--port` cho phép chọn cổng khác khi cổng mặc định đã được dùng.
Trong terminal khởi động viewer, `Ctrl+C` dừng viewer. Quá trình build
trên VM tiếp tục độc lập.

```powershell
python tools/boards/sbk-edge-horus/view_logs.py
```

[Script viewer](../../../tools/boards/sbk-edge-horus/view_logs.py) chỉ đọc
`build.log` và `buildroot-live.log` của lượt được chọn. Trình duyệt cập
nhật khoảng 1,5 giây một lần và hiển thị giờ cập nhật của log. Trạng
thái được suy ra từ `build_exit` trong launch log hoặc từ manifest và
image đã có. Khi có launch log nhưng chưa có kết quả, viewer hiển thị
`Đã khởi động · chờ kết quả`. Viewer tự cuộn khi đang ở cuối. Cuộn lên
để giữ vị trí đọc. Bật lại **Cuộn theo log** để nhảy về cuối và theo dõi
dòng mới.

## Kiểm và bàn giao

Runner yêu cầu image vừa tạo có header Rockchip `RKFW` và ghi hash của
`boot.img`, `rootfs.img`, `parameter.txt` và `uboot.img` nếu có. Các hash
này đo file rời sau build. Dùng [verify-image.sh](../../../tools/boards/sbk-edge-horus/verify-image.sh)
để mở `update.img` bằng công cụ hãng, so từng thành phần với file rời,
so partition với bản R2 gốc, kiểm DTB trong FIT và chạy `e2fsck -fn` trên
rootfs. Truyền cây BSP đã build, image đã nhận trên Windows, file
`parameter.txt` trích từ image gốc và scratch ext4 của VM.

```bash
bash /mnt/hgfs/sbk_ok3562_recipe/verify-image.sh \
  "$BSP_WORK/OK3562-linux-source" "$OUTPUT/update.img" \
  /mnt/hgfs/sbk_ok3562_artifacts/factory-r2-parameter.txt \
  /var/tmp/sbk
```

Sau khi thành công, đọc `build-manifest.json` và kiểm
`SHA256SUMS` trên Windows. Manifest ghi commit baseline, hash recipe chạy
thực tế, đầu vào BSP, môi trường build và checksum image đã sao chép.

Recovery dùng firmware gốc của đúng OK3562-C R2. Manual Forlinx mục 6 mô tả
RKDevTool qua USB OTG và đường Loader/Maskrom. Nạp board thật là bước có
ủy quyền riêng. Đường TF của hãng là quy trình ghi firmware lên eMMC.
Boot, driver, RS485 thật và recovery cần bằng chứng trực tiếp trên board.

Ghi checkpoint trong [SESSION.md](../../../SESSION.md). Sau khi lưu log và
bằng chứng, dọn đầu ra tạm của lượt chạy đã xác minh theo
[quy tắc checkpoint](../../development/testing-checkpoints.md).
