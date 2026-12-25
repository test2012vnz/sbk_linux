# Diagnostics tools

## OP02: báo cáo từ bản chụp Runtime lab

`diagnostic_bundle.py` chạy trên Linux host với Python 3.10 trở lên và `/proc`.
Đọc file [Runtime lab JSON Lines v1](../../docs/development/runtime-lab-cli.md#3-json-lines-format_version-1)
đã ghi xong. Dùng fixture để xem ví dụ:

```sh
python3 tools/diagnostics/diagnostic_bundle.py tools/diagnostics/fixtures/runtime-lab.jsonl
python3 -B -m unittest discover -s tools/diagnostics -p 'test_diagnostic_bundle.py' -v
```

Để dùng bản chụp từ một binary Runtime lab có sẵn, lấy stdout của `--run-lab`
ra một file riêng. Truyền file đó cho công cụ sau khi Runtime kết thúc. Một dòng
event hợp lệ cũng đủ làm đầu vào. Có thể lưu báo cáo bằng cách chuyển stdout sang
file đầu ra khác với input. Không cần quyền root, kết nối IPC hoặc kết nối mạng.

### Báo cáo v1

Định dạng `sbk.edge.diagnostic-bundle`, `version: 1`, nguồn `runtime_lab_jsonl_v1`.
`events` giữ thứ tự từng event có mặt trong bản chụp. `health` cho biết lifecycle,
mã lỗi chính, trạng thái và mã lỗi cleanup, exit code của producer nếu có. `view`
chứa lifecycle của registry, generation, profile revision, status revision, số
lượng cổng theo loại và tổng lỗi resolution nếu có. Khi gặp trường `ports` tùy
chọn, `port_status` đếm theo tổ hợp loại cổng, required, availability và health.
Các số đếm trong `ports` phải khớp `port_counts` và mỗi ID có thể xuất hiện một lần
trong từng loại. JSONL v1 cũ thiếu `ports` vẫn dùng được.

`view: null` nghĩa là nguồn không cung cấp view. `port_status: null` nghĩa là
nguồn không cung cấp trạng thái theo cổng. Khi nguồn có khai báo cổng nhưng chưa
quan sát được, nhóm vẫn giữ `health` hoặc `availability` là `null`. Trạng thái
`unavailable` và mã `heartbeat_expired` được giữ nguyên. `freshness: not_evaluated`
cho biết đây là bản chụp offline, và báo cáo không cấp chứng nhận readiness.
`health` và `view` là hai quan sát theo contract nguồn, có thể khác lifecycle.

Báo cáo tạo mới từ mã enum và số đếm/revision đã kiểm kiểu. Không chép ID,
epoch, hash, selector, path, thông báo lỗi, cấu hình, log thô hay credential từ
input. Trường mở rộng không dùng tới được bỏ qua. Báo cáo không xác thực người
tạo bản chụp. Việc đọc log trực tiếp, ghi journal và phát cảnh báo thuộc phạm vi
riêng.

### Giới hạn và mã thoát

Input phải là file thường, tối đa 3 dòng và 64 KiB mỗi dòng tính cả newline.
FIFO, device và symlink ở tên file input bị từ chối. Công cụ từ chối JSON hỏng,
key trùng, record sai loại/thứ tự và dữ liệu vượt giới hạn. Báo cáo tối đa 64 KiB
và chỉ ghi sau khi đọc, kiểm tra toàn bộ capture thành công. Nếu stdout gặp lỗi
giữa chừng, dùng mã thoát để loại bỏ file kết quả chưa ghi xong.

| Mã | Kết quả |
| --- | --- |
| 0 | Đã xuất báo cáo |
| 2 | Sai cách gọi |
| 3 | Không đọc được input hoặc input không phải file thường |
| 4 | Bản chụp sai định dạng, hoặc input/báo cáo vượt giới hạn |
| 5 | Lỗi ghi báo cáo |

Stderr chỉ ghi mã lỗi cố định và không lặp đường dẫn hoặc nội dung input.
