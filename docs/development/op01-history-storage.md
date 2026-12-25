# OP01.1 · History SQLite và cấu hình volume

## Cấu hình thuộc Manager

`storage.json` là nhóm v1 tùy chọn trong cùng generation với `site.json`
và `network.json`. Manager kiểm theo [schema v1](../../schemas/storage.schema.json),
chuẩn hóa JSON và commit cùng manifest của generation. File đã commit nằm
ở `<config-root>/generations/<generation-id>/storage.json`. Bootstrap cung
cấp `<config-root>` và binding chỉ ra generation đang chạy. Thay đổi đi
qua ConfigOwner với revision dự kiến.

```json
{
  "schema_version": 1,
  "stores": {
    "history": { "volume": "sd_data" },
    "outbox": { "volume": "sd_data" },
    "journal": { "volume": "emmc_userdata" }
  }
}
```

Khi file hoặc một mục trong `stores` vắng mặt, view của Manager dùng mặc
định ở ví dụ trên. Một mục `outbox` áp dụng cho mọi đích. Loader nhận
hai ID volume logic `sd_data` và `emmc_userdata`, giới hạn file 4 KiB
và từ chối đường dẫn, trường lạ, khóa trùng hoặc schema version chưa hỗ
trợ. Journal trong policy là kho event/audit. File commit journal của
ConfigOwner vẫn thuộc config store.

Generation cũ hai file đọc được với các mặc định, giữ nguyên revision
và hash khi mở. Khi đã lưu `storage.json`, một yêu cầu save mới phải
mang cả file này để tránh vô tình mất policy. Có thể lưu `"stores": {}`
để dùng lại toàn bộ mặc định. WAN workflow và recovery mạng giữ policy
hiện có. Retry của operation đã được ghi nhận vẫn đối chiếu payload gốc.
Factory reset lấy cấu hình từ bộ factory legacy, với policy mặc định.
Chỉ đưa generation ba file lên target sau khi mọi firmware đủ điều kiện
boot và rollback đều đọc được schema này.

CP1 nhập và kiểm policy trên VMware. Việc resolve SD theo thiết bị đã
mount, mở kho history thật trong Manager, cấp đường dẫn cho outbox/journal
và chuyển dữ liệu hiện có thuộc đợt tích hợp sau. Đợt đó cần hạ tính năng
phụ thuộc nếu thiếu volume đã chọn và giữ ConfigOwner/Runtime hoạt động.

## Hợp đồng component history

`libs/history` build standalone, dùng SQLite được khóa trong
`dependencies.lock.json`. `observe()` nhận `DeviceSnapshot` và loại
binding khác device, identity generation, Runtime epoch hoặc revision.
Caller cung cấp UTC của mẫu đã xác minh. `summarize_minute()` nhận tối đa
3.602 mẫu đã sắp thứ tự theo UTC và sequence, gồm một baseline tùy chọn
trước cửa sổ và một mẫu ở biên cuối nếu có. Caller quyết định thời điểm
chốt cửa sổ. Bản ghi đã chốt giữ nguyên qua lần gửi lại. Một gap
`late_samples` có thể mang số mẫu đến sau khi chốt.

- Gauge lấy min/max/last và trung bình có trọng số thời gian tới mẫu kế
  tiếp, hết TTL hoặc hết cửa sổ. Số đo 0 còn hiệu lực giữ nguyên. Khoảng
  khuyết là 60.000 ms trừ `covered_ms`, thống kê để NULL nếu không có
  thời lượng hợp lệ.
- Công tơ Wh, varh, VAh chỉ công bố delta khi cặp mẫu GOOD liên tục phủ
  trọn phút, cùng binding, trong TTL và giá trị không giảm. Phần thiếu,
  reset hoặc giá trị tràn giữ cờ gián đoạn và delta NULL. Đổi Runtime epoch
  hoặc revision tạo đoạn mới. Giá trị cùng thời điểm qua hai đoạn có hai
  khóa riêng.

| Bảng SQLite v1 | Contract CP1 |
| --- | --- |
| `store_meta` | Kiểm ID kho, phiên bản qua `application_id/user_version`, mốc kết thúc lớn nhất đã commit và mốc cutoff retention. Mốc commit có thể gồm khoảng trống. |
| `series` | Khóa thiết bị/thế hệ/PointId/kênh/revision định nghĩa, đơn vị lấy từ catalog domain. |
| `series_segments` | Một đoạn cho mỗi chuỗi, Runtime epoch và config revision. |
| `aggregate_1m` | Khóa theo chuỗi, UTC phút và đoạn. Đọc theo khoảng UTC nửa mở, cursor UTC và ID đoạn, tối đa 512 dòng một page. |
| `history_gaps` | Khoảng gián đoạn theo kho hoặc chuỗi, mã nguyên nhân và số đếm. Append cùng batch và có đối soát khi gửi lại. |

Mỗi connection có một owner thread. Writer giao dịch tối đa 512 dòng gồm
minute và gap. Gửi lại khóa và nội dung giống nhau thành công. Khác nội
dung thì cả batch rollback. Với `commit_unknown`, đóng và mở lại kho rồi
gửi lại đúng batch để đối soát. Reader có connection chỉ đọc. Một lần
retention ghi cutoff và xóa tối đa 512 dòng, ưu tiên minute cũ, sau đó
gap đã kết thúc trước hoặc tại cutoff. Dòng cũ hơn cutoff ẩn ngay và bị
từ chối khi ghi lại. SQLite tái dùng trang đã giải phóng.

Fixture đặt giới hạn page cho DB, cache SQLite 1 MiB/connection và mốc
yêu cầu checkpoint WAL mặc định 8 MiB. Đây là mốc trước lần ghi sau,
có thể cao hơn một batch trước checkpoint. Reader giữ snapshot làm
checkpoint bận thì writer trả `busy` để caller xử lý. `SQLITE_FULL` trả
`full`. CP1 dùng WAL với `synchronous=NORMAL` cho history, kiểm dừng tiến
trình giữa giao dịch. Độ bền khi mất điện và quota tổng DB/WAL/SHM trên
board cần kiểm ở checkpoint tích hợp. Dọn metadata đoạn cũ thuộc đợt
sau, dung lượng metadata vẫn chịu cùng giới hạn page DB.

## Chạy CP1

```sh
cmake -S libs/history -B build/history -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/history
ctest --test-dir build/history --output-on-failure
build/history/op01_history_test benchmark /duong/dan/ext4
build/history/op01_history_test benchmark_30d /duong/dan/fixture-co-du-cho
build/history/op01_history_test input_rate /duong/dan/ext4
```

Chỉ định `SBK_EDGE_SQLITE_ARCHIVE_DIR` khi dùng thư mục archive offline
riêng. Kiểm Manager với các target `sbk-edge-site-config-tests` và
`sbk-edge-config-owner-tests`. Bài đo native không dùng kết quả để suy
ra dung lượng SD, độ bền hoặc ngân sách RAM của firmware Horus.
