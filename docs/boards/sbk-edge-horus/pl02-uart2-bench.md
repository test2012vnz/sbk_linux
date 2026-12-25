# Kiểm Modbus RTU trên UART2 của Horus R1

Gói bench dùng `mbpoll` bản `v1.5.4` (in `1.5-4` với `-V`) và
`libmodbus` 3.1.10. Cross-build trên Ubuntu 22.04 VMware bằng SDK R1
GCC 12.4.0, cùng ABI với rootfs trích từ firmware `full-gpt-r2`. Gói
chứa executable, thư viện và thông tin truy vết. Staging trong tmpfs
giữ nguyên firmware, layout và dịch vụ boot.

Archive `horus-r1-mbpoll-arm64-r1.tar.gz` dài 65.472 byte. SHA-256 là
`9a64bbbde466fbdb995df36dd201a168242b7e074da9123e19884e2a520442a4`.
Nguồn `mbpoll` tại commit `d541211d0e2451888de11c82fb1604c3d6285b1a`.
Archive, log gốc và source tarball được lưu cùng gói bàn giao trong
thư mục `build/` của máy bench.
[Gói ARM64](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/horus-r1-mbpoll-arm64-r1.tar.gz) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/horus-r1-mbpoll-arm64-r1.tar.gz.sha256) ·
[Phiên bản và nguồn](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/evidence/provenance.txt).

| Ca qua PTY trên VMware | Native | Gói ARM64 qua QEMU user-mode |
| --- | --- | --- |
| Đọc input register của slave ID 7 | PASS, giá trị `1234` | PASS, giá trị `1234` |
| Peer nhận request và im lặng, timeout cấu hình 0,5 s | PASS, exit `1`, 0,523 s | PASS, exit `1`, 0,541 s |
| Đọc lại sau khi peer trả lời | PASS, giá trị mới `5678` | PASS, giá trị mới `5678` |

QEMU dùng rootfs đã xác minh từ ảnh đang chạy trên Horus. Phiên sau
khi giải nén lại gói đã kiểm đúng frame đọc FC04, CRC và mã thoát.
Phần truyền điện qua UART2 và phục hồi trên bus thật chờ lượt COM9.
[Native](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/evidence/native-modbus-rtu.log) ·
[ARM64 đóng gói](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/evidence/arm64-packaged-modbus-rtu.log) ·
[Loader](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/evidence/loaded-libraries.log).

## 1. Chép gói lên Horus

Trên Horus đã cắm mạng bench, dùng `ip -br -4 addr` qua COM9 để lấy IP
hiện tại. Trên Windows, mở PowerShell tại thư mục chứa archive. Nếu
đã cấp khóa SSH `sbk-maint` và xác minh host key của board, chạy lệnh
dưới đây với IP thực. IP ví dụ là `192.168.3.103`.

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath .\horus-r1-mbpoll-arm64-r1.tar.gz
sftp sbk-maint@192.168.3.103
```

Tại dấu nhắc `sftp>`, nhập từng dòng:

```text
cd /data/maintenance
put horus-r1-mbpoll-arm64-r1.tar.gz
bye
```

Nếu đang dùng kênh chuyển file bench khác, chỉ cần đặt archive ở một
đường dẫn đọc được từ COM9 và sửa `RTU_ARCHIVE` cho đúng ở bước sau.

### Trở ngại SSH của ảnh `full-gpt-r2`

COM9 xác nhận fingerprint của khóa bench khớp `lab-authorized_keys`.
`sshd` từ chối đường dẫn chứa khóa với thông báo `Authentication refused:
bad ownership or modes for directory /`. Đã trích và đối chiếu SHA-256
rootfs từ chính ảnh `full-gpt-r2`. Inode gốc của SquashFS mang owner
`0:0`, mode `0775`, tức group có quyền ghi theo metadata. Firmware
mount SquashFS chỉ đọc. Có thể chuyển riêng archive qua kênh bench hoặc
USB rồi kiểm SHA-256 từ COM9.

Với USB, chép archive vào USB từ Windows. Trên Horus, dùng `lsblk -p`
để nhận diện phân vùng USB rồi mount phân vùng đó chỉ đọc. Đặt
`RTU_ARCHIVE` theo đường dẫn trên USB và làm bước xác minh, giải nén ở
mục 2. Sau khi giải nén và kiểm checksum các tệp bên trong, unmount USB.

Đề xuất cho lần build sau: chuẩn hóa root directory trong recipe
`tools/boards/sbk-edge-horus/build_linux61_compact.py` thành `0:0 0755`
và kiểm trực tiếp inode `/` sau đóng SquashFS. Hai ảnh mẫu trên VMware
dưới umask `0002` đã tái hiện `0:0 0775` theo mặc định và cho ra
`0:0 0755` khi đặt mode trước `mksquashfs`. Bước kiểm tiếp theo là
đóng lại ảnh bằng recipe đã sửa và thử đăng nhập key-only với
`StrictModes` đang bật. Bản sửa recipe và nạp ảnh lên board là các bước
riêng, chờ duyệt phạm vi. [Quy tắc StrictModes của OpenSSH](https://man.openbsd.org/sshd_config#StrictModes).

## 2. Chạy tạm từ `/run`

Dùng phiên root bench trên COM9. Xác nhận `fuser /dev/ttyS2` không in PID.
Nếu bus đang có tiến trình sở hữu, dừng tại bước này để xác định owner.
Cắm một thiết bị đối chứng vào đầu nối RS485 của UART2 theo tài liệu
của carrier và thiết bị. Có thể dùng một slave Modbus RTU thật hoặc
USB–RS485 nối máy tính đang chạy mô phỏng Modbus RTU slave. Giữ đúng
một master trên bus. UART2 của carrier Forlinx dùng transceiver tự đổi
chiều, nên lượt đầu giữ tùy chọn RTS mặc định và giữ nguyên switch S4
của UART9. [Tài liệu carrier](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_User_Hardware_Manual.html#rs485).

```sh
RTU_ARCHIVE=/data/maintenance/horus-r1-mbpoll-arm64-r1.tar.gz
sha256sum "$RTU_ARCHIVE"
```

So SHA-256 với file `.sha256` ở đầu tài liệu rồi tạo staging:

```sh
RTU_STAGE=$(mktemp -d /run/horus-rtu.XXXXXX) &&
mount -t tmpfs -o size=4M,mode=0700,exec,nosuid,nodev tmpfs "$RTU_STAGE" &&
zcat "$RTU_ARCHIVE" > "$RTU_STAGE/payload.tar" &&
tar -xf "$RTU_STAGE/payload.tar" -C "$RTU_STAGE" &&
rm -f -- "$RTU_STAGE/payload.tar" &&
MBPOLL_HOME="$RTU_STAGE/horus-r1-mbpoll-arm64-r1" &&
(cd "$MBPOLL_HOME" && sha256sum -c SHA256SUMS) &&
LD_LIBRARY_PATH="$MBPOLL_HOME/lib" "$MBPOLL_HOME/bin/mbpoll" -V
```

Đã chạy bước xác minh này trên Horus sau khi chép qua COM9. Archive và
6 mục đều khớp SHA-256. `mbpoll -V` trả `1.5-4`. BusyBox tar trên ảnh
này cần giải nén gzip bằng `zcat` trước khi dùng `tar -xf`.
[Bằng chứng COM9](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-mbpoll-arm64-r1/com9-staging.txt).

## 3. Đọc, timeout và phục hồi

Ví dụ dưới đây dùng slave ID `7`, `9600-8N1`, một input register với
địa chỉ PDU `0`, tương ứng `-r 1` theo cách đếm mặc định của `mbpoll`.
Với slave mô phỏng, đặt giá trị ban đầu `1234`. Với thiết bị thật, dùng
Unit ID, baud, parity, stop bit, loại thanh ghi và giá trị theo tài liệu
thiết bị. `-t 3` đọc input register (FC04) và `-t 4` đọc holding register
(FC03). Giữ `-1` để mỗi lệnh chỉ thử một lần, truyền `/dev/ttyS2` ở cuối
và giữ danh sách giá trị ghi trống. [Tài liệu tùy chọn mbpoll](https://github.com/epsilonrt/mbpoll/blob/v1.5.4/doc/mbpoll.1).

```sh
timeout 8 env LD_LIBRARY_PATH="$MBPOLL_HOME/lib" "$MBPOLL_HOME/bin/mbpoll" -1 -m rtu -a 7 -b 9600 -d 8 -s 1 -P none -t 3 -r 1 -c 1 -o 0.5 /dev/ttyS2
echo "rc=$?"
```

1. Lần đầu, kiểm giá trị đã biết và `rc=0`.
2. Tắt slave mô phỏng hoặc ngắt thiết bị đối chứng khỏi bus bench. Chạy
   lại cùng lệnh để nhận `Connection timed out` và `rc=1`.
3. Nối lại thiết bị hoặc bật lại slave. Nếu đang mô phỏng, đổi thanh ghi
   sang `5678`. Chạy lại cùng lệnh để kiểm có phản hồi mới và `rc=0`.

Lưu COM9 với mapping đầu nối, thông số serial, ba kết quả và mã thoát.
Sau khi thu log, dừng tiến trình thử ở hai đầu. Dọn tmpfs của phiên này:

```sh
test -n "$RTU_STAGE" && umount "$RTU_STAGE" && rmdir "$RTU_STAGE"
```

Sau khi lưu bằng chứng và xác nhận archive còn trên máy bench, có thể
xóa riêng bản sao archive đã chuyển vào `/data/maintenance`.
