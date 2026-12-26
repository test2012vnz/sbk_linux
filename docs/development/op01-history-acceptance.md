# OP01 · History retention, quota/full-disk recovery, reboot và benchmark storage

Tài liệu kỹ thuật cho phần **phần mềm** của `OP01` (`8 SP`, Story back-end) trong `libs/history/` (`sbk::edge::history`). Đã xác minh 4 biến thể trên Ubuntu VMware ngày 26/12/2026. **Rút/cắm thẻ SD vật lý và power-cut eMMC/SD thật trên Horus thuộc HIL/`RL03`** và chưa chạy, nên roadmap không gạch ngang `OP01`.

## 1. API mới

Toàn bộ tương thích ngược: `append`, `read`, `prune`, `committed_through`, schema v1 và 3 ca cũ `op01-history-{aggregate,lifecycle,wal_limits}` không đổi; `apps/manager/history_ingest.cpp` và `tests/storage_cp2` (`storage-feed`) vẫn đạt.

| API | Tệp | Hành vi |
| --- | --- | --- |
| `HistoryStore::stats()` | `history_store.{hpp,cpp}` | Trả `StorageStats`: kích thước thực của `.db`, `-wal`, `-shm` (`total_bytes` là tổng ba tệp), `page_size`, `page_count`, `freelist_count`, số dòng minute và gap, `oldest/newest_minute_utc_ms`. Dùng được trên connection `read_only`. Số dòng là dòng vật lý, gồm cả dòng đã bị `retired_before` che nhưng chưa bị xóa. |
| `HistoryStore::checkpoint()` | `history_store.{hpp,cpp}` | `sqlite3_wal_checkpoint_v2(TRUNCATE)`. Chỉ connection writer: reader trả `Error::invalid`; reader đang giữ WAL trả `Error::busy`; sau `commit_unknown` trả `commit_unknown`. |
| `RetentionPolicy`, `valid(policy)` | `retention.hpp` | `retention_window_ms > 0`, `max_prune_batch` trong `1..max_batch_rows`, `max_prune_rounds >= 1`, `quota_prune_step_ms >= minute_ms`. Policy sai trả `Error::invalid` trước khi chạm DB. |
| `enforce_age_retention(store, now, policy)` | `retention.cpp` | Cắt dòng cũ hơn `now - retention_window_ms` (làm tròn xuống phút) theo tối đa `max_prune_rounds` batch `max_prune_batch` dòng, rồi checkpoint nếu có cắt. Phần còn lại để lần gọi sau. |
| `append_with_retention(store, minutes, gaps, now, policy)` | `retention.cpp` | Thử `append`; chỉ khi `Error::full` mới cắt dần theo bước `quota_prune_step_ms` (tối đa `max_prune_rounds` bước), checkpoint, thử lại. Hết vòng mà vẫn đầy trả `Error::full`. |

`RetentionOutcome` mang `error`, `pruned_by_age`, `pruned_by_quota` (đếm cả dòng gap), `recovered_from_full`, `checkpoint_ran`.

## 2. Quyết định thiết kế

- **Con trỏ cắt không vượt qua dữ liệu cần giữ.** Khi phục hồi `full`, `cutoff = min(oldest + quota_prune_step_ms, dòng minute sớm nhất của batch mới, start sớm nhất của gap trong batch, newest đang lưu, now)`. Vì `retired_before` là mốc toàn store (ghi vào cũ hơn mốc trả `conflict`), cắt quá mốc này sẽ làm chính batch mới bị từ chối. Nếu `cutoff <= oldest` thì không còn gì để cắt và trả `Error::full`.
- **Cửa sổ mới nhất luôn được giữ.** Phục hồi không bao giờ xóa cửa sổ mới nhất đang có, và không xóa dữ liệu mới hơn `now`.
- **Cắt khi phục hồi là mất dữ liệu có chủ đích, kể cả khi thất bại.** Nếu trần quá nhỏ cho batch, các cửa sổ cũ đã bị cắt trước khi biết batch không vừa. DB vẫn nhất quán (`quick_check = ok`) và vẫn ghi tiếp được, nhưng dữ liệu cũ không quay lại.
- **`prune` đã cắt cả gap.** `HistoryStore::prune` xóa minute rồi xóa gap có `end_utc_ms <= retired_before` trong cùng giới hạn `limit` và trả tổng số dòng đã xóa, nên `pruned_by_*` đếm cả hai. Không cần thay `prune`.
- **Mỗi batch xóa là một transaction.** Writer không bị chặn lâu và retention có trần công việc mỗi lần gọi (`max_prune_batch × max_prune_rounds` với tuổi). Với quota, mỗi bước 1 giờ được xả hết trước khi thử append lại.
- **Checkpoint là best-effort trong retention.** Reader đang giữ WAL chỉ làm `checkpoint_ran = false`, không phải lỗi retention.
- **Không tự sửa DB hỏng.** `damaged`/`foreign_store` từ `open`/`read` được trả nguyên; SHA-256 của tệp trước và sau lần mở đều khớp (không format đè).
- **Phân quota cấu hình/history bằng tệp và trần trang.** `Limits.max_database_pages` chỉ giới hạn tệp history; tệp cấu hình đặt cạnh nó vẫn ghi được khi history đầy (test thay thế tệp bằng temp + `rename` lúc đầy và đối chiếu SHA-256).

## 3. Bảng đối chiếu tiêu chí

| Tiêu chí `OP01` / mục 8.2 | Bằng chứng (`ctest -L op01`) |
| --- | --- |
| aggregate `min/max/last/mean/delta`, quality/stale | `op01-acceptance-quality_and_gaps`: chỉ mẫu GOOD hữu hạn vào aggregate; stale/lỗi/unknown/NaN/Inf không thành giá trị; cửa sổ toàn xấu là null (không phải 0); counter reset là `discontinuity` không có `delta`; gap đọc/ghi đủ, lặp lại idempotent, sai `lost_samples` là `conflict`. |
| Retention 7 ngày | `retention_age_pruning`: 11 ngày dữ liệu, `enforce_age_retention` tại ngày 10 cắt đúng 3 ngày đầu và gap của chúng (`3×6×5+3` dòng), giữ 7 ngày gần nhất và dữ liệu ở `now`; cửa sổ đúng tại mốc được giữ; chạy bounded nhiều lần; lùi đồng hồ không xóa dữ liệu mới; policy sai không đụng DB. |
| Quota/full disk, tự phục hồi | `quota_full_and_recovery` (`max_database_pages=64`): chạm `Error::full` fail-closed, không có dòng nửa vời, `quick_check = ok`; 5 chu kỳ đầy → `append_with_retention` phục hồi (`recovered_from_full`, `pruned_by_quota > 0`, dữ liệu mới đọc lại chính xác); tệp cấu hình bên cạnh giữ SHA-256 và vẫn ghi được; trần quá nhỏ trả `Error::full` sạch, DB còn nhất quán và dùng tiếp được. |
| Reboot/WAL recovery | `reboot_wal_and_concurrent_readers`: tiến trình con commit 24 batch rồi `_exit` không đóng; WAL còn trên đĩa, mở lại thấy đủ dòng, `committed_through` khớp, ghi tiếp được, `quick_check = ok`, mở lại lần hai sau khi đóng sạch cũng khớp. |
| Reader song song | Cùng ca: tiến trình reader riêng đọc trong lúc writer ghi + cắt (chỉ nhận `none`/`busy`, thứ tự và giá trị đúng), và hai thread reader `read_only` cạnh writer + `enforce_age_retention` (xem mục 5 về TSan). |
| Fail-closed | `foreign_and_corrupt_fail_closed`: sai `store_id`, `application_id`, `user_version`, tệp không phải DB, hỏng header, hỏng thân, hỏng trang `aggregate_1m`; `create_new` không ghi đè; mọi tệp hỏng giữ nguyên SHA-256. |
| Benchmark storage | `storage_benchmark` (mục 4). |

## 4. Benchmark storage (Release, VMware)

Mô hình: 10.000 thiết bị × 3 điểm (`active_power_total`, `internal_temperature`, `total_energy_generated`) = **30.000 series**, mỗi series một dòng aggregate phút, batch 512 dòng, schema thật (`aggregate_1m` WITHOUT ROWID + index `aggregate_expiry`). `--scale N` nhân số cửa sổ phút (mặc định 3). `elapsed_ms` chỉ tính thời gian `append`.

| Chỉ số | `--scale 1` (ctest, 90.000 dòng) | `--scale 10` (900.000 dòng) |
| --- | --- | --- |
| `throughput_rows_per_sec` | 349.930 | 259.691 |
| `elapsed_ms` | 257,19 | 3.465,65 |
| `db_bytes` / `wal_bytes` / `total_bytes` | 9.281.536 / 1.186.592 / 10.500.896 | 68.395.008 / 1.755.152 / 70.182.928 |
| `bytes_per_minute_row` (DB+WAL+SHM) | 116,68 | 77,98 |
| `marginal_bytes_per_minute_row` (sau checkpoint, bỏ phần bảng series) | 73,66 | 73,05 |
| `estimated_mb_per_day_30k_series` | 3.182,1 | 3.155,8 |
| `estimated_mb_7days_30k_series` | 22.274,7 | 22.090,3 |
| `compression_ratio_vs_raw_6_22gb_day` | 1,95 | 1,97 |
| `days_within_4gib_store_cap_30k_series` | 1,35 | 1,36 |

Số `--scale 10` là số chuẩn vì chi phí bảng `series`/`series_segments` được chia đều trên nhiều cửa sổ; `marginal_bytes_per_minute_row` là chi phí ổn định mỗi dòng phút. Cùng bộ số ở Debug/ASan/TSan chỉ khác `elapsed_ms` (742 ms / 3.212 ms / 20.920 ms).

**Phát hiện cần quyết định tiếp (không sửa trong lượt này):**
- Với 30.000 series, một dòng phút mỗi series tốn ≈ 73 B (≈ 3,1 GB/ngày), tức chỉ giảm ≈ 2× so với ước tính thô 6,22 GB/ngày. Mô hình thô là 300 thiết bị × 100 điểm lấy mẫu mỗi 10 s, nên hai con số là hai tải khác nhau; aggregate phút chỉ có lợi lớn khi số series nhỏ hơn.
- **7 ngày cho 30.000 series (≈ 22 GB) không vừa trần mở store hiện tại**: `Limits::max_database_pages` tối đa 1.000.000 trang × 4 KiB ≈ 4 GiB, tức ≈ 1,36 ngày. Muốn giữ 7 ngày ở quy mô này phải giảm số series lưu/độ phân giải, nâng trần có kế hoạch hoặc chia store, kèm quyết định về dung lượng thẻ. Khi lưu đầy, `append_with_retention` sẽ cắt dần theo FIFO thay vì từ chối ghi.
- Số trên là tải ghi từ một writer trên tmpfs của VM; tốc độ và độ bền trên thẻ SD/eMMC Horus cần đo lại ở HIL.

## 5. TSan và WAL index của SQLite

SQLite đọc WAL index trong bộ nhớ chia sẻ (`-shm`) không khóa theo giao thức riêng (`walIndexTryHdr` so với `walIndexWriteHdr`). ThreadSanitizer không hiểu giao thức này và báo data race **bên trong `sqlite3.c`** khi writer và reader cùng một tiến trình chạy chồng nhau (lần chạy đầu: 10 báo cáo, không có khung first-party nào ngoài điểm gọi). Dự án cấm suppression, nên:

- Ở Debug/ASan/UBSan/Release, hai thread reader chạy **chồng thật** với writer.
- Dưới TSan (`__SANITIZE_THREAD__`/`__has_feature(thread_sanitizer)`), các thread cùng tiến trình luân phiên qua một mutex; TSan kiểm trạng thái first-party (mỗi connection thuộc một thread, bộ đếm atomic, kết quả trả về).
- Mọi biến thể đều chạy thêm một **tiến trình reader riêng** đọc trong lúc writer ghi và cắt. Hai tiến trình chỉ chia sẻ tệp DB, đúng như Manager đọc cạnh writer, và TSan không đi qua ranh giới tiến trình.

Kết luận đúng phạm vi: 0 báo cáo TSan trên mã first-party, không suppression; chưa có chứng minh TSan cho giao thức WAL index của SQLite chạy chồng trong một tiến trình.

## 6. Build và chạy

Chạy độc lập (không cần GTest, cần `dependencies.lock.json` và archive SQLite trong `.cache/dependencies`):

```bash
cmake -S libs/history -B build/history -G Ninja -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/history --target op01_history_test op01_acceptance_test
ctest --test-dir build/history -L op01 --output-on-failure
build/history/op01_acceptance_test storage_benchmark /tmp/scratch --scale 10   # số đo đầy đủ
```

Trong cây chính, bật `-DSBK_EDGE_ENABLE_HISTORY_STORAGE=ON` và dùng cùng nhãn `op01`. TSan: bọc `setarch x86_64 -R` trên kernel 6.8. Hồi quy tích hợp: `tests/storage_cp2` (`storage-feed`).

## 7. Ngoài phạm vi

- Rút/cắm thẻ SD vật lý, power-cut eMMC/SD thật, độ mòn và tốc độ trên Horus: HIL/`RL03`.
- Nối retention vào `HistoryIngest` đã xong ở mục 8; còn lại: chưa có cấu hình hiện trường nào đổi `retention`/`database_limits` (production dùng mặc định).
- Chưa có `VACUUM`/thu hồi dung lượng tệp: tệp giữ kích thước sau khi cắt, trang trống tái dùng qua `freelist_count`.
- `stats()` dùng `count(*)` toàn bảng; ở hàng trăm triệu dòng nên gọi thưa hoặc thay bằng bộ đếm duy trì.

## 8. Nối vào Manager `HistoryIngest` (Chặng 2A)

`apps/manager/history_ingest.{hpp,cpp}` nay dùng `history::append_with_retention` và `history::enforce_age_retention`:

- `HistoryIngestOptions` thêm ở cuối `database_limits{30'208, 4 MiB}`, `retention{}` và `prune_interval{1 min}` (mặc định đúng production trước đây, nên các caller cũ như `storage_cp2.cpp` và `config_ipc_lab.cpp` không đổi). `retention` không hợp lệ hoặc `prune_interval <= 0` làm constructor ném `std::invalid_argument("history_retention_policy")` trước khi mở socket hay tạo thread.
- `HistoryIngestStatus` thêm `pruned_by_age`, `pruned_by_quota`, `quota_recoveries` ở cuối (không có chỗ nào trong repo dùng structured binding của struct này).
- `Worker::flush` gọi `append_with_retention` (`Error::full` được tự phục hồi bằng cách cắt dữ liệu cũ nhất theo `quota_prune_step_ms`); nhánh giải quyết `commit_unknown` (`retry_gap`) vẫn gọi `writer->append` trực tiếp để không cắt dữ liệu khi đang xác minh commit.
- `Worker::run` gọi `enforce_age_retention` mỗi `prune_interval`; còn backlog (xóa đủ `max_prune_batch * max_prune_rounds`) thì lặp lại sau 100 ms.
- Bốn ca tích hợp `tests/storage_cp2/op01_ingest_retention_test.cpp` (target `sbk-edge-op01-ingest-tests`, nhãn `op01_ingest;op01`): `invalid_policy_rejected`, `quota_full_automatic_recovery_via_ingest`, `scheduled_age_retention_via_ingest`, `concurrent_status_and_shutdown_tsan`. Chạy `HistoryIngest`, `FeedPublisher` qua Unix datagram socket, `HistoryStore` và `EventJournal` thật; chỉ cổng `MountedStore` là test double. Đồng hồ giả chỉ nhảy khi mọi cửa sổ đã seal, còn lại tăng tối đa 400 ms mỗi lần gọi để worker không coi là nhảy giờ. Reader chỉ mở sau khi `HistoryIngest` đã dừng.
- Kết quả 4 biến thể và cây chính: [bằng chứng](../../build/evidence/op01-ingest-retention-vmware/report.md).
