# B8 · Thu hồi job OTA đã hết tham chiếu trong branch registry

Ngày 12/12/2026. Phạm vi CP0–CP2 native trên Ubuntu VMware đã được duyệt.
Phần triển khai hiện tại dùng Root và Manager cùng một composition native
có bật riêng. Xem [hành vi và giới hạn triển khai](config-branch-manager.md#b8--thu-hồi-job-ota-chưa-phát-effect).

## Hiện trạng và bằng chứng

- `begin()` và `hold_source()` cùng trả `capacity` khi registry có bốn
  job. Cả hai tính cả job thiếu `prepared` và job thuộc reset cũ. Registry
  chỉ coi job đủ điều kiện khi không có reset barrier và cặp
  `reset_epoch/reset_generation` còn khớp. `complete_reset()` đổi cặp
  này và giữ các job cũ. [Registry](../../libs/storage/src/config_branch_registry.cpp#L447).
- Manager commit job trong registry trước khi mở thư mục đích. Khi dừng
  ở giữa, job có thể chưa tạo thư mục, có một phần dữ liệu, hoặc đã ghi
  đủ đích nhưng chưa commit receipt `prepared`. Đường `recover()` hiện
  kiểm đích trước khi phát receipt. [Prepare và recover](../../apps/manager/config_branch_prepare.cpp#L103).
- Rollover hiện yêu cầu job có receipt `prepared`, đúng reset hiện hành
  và đủ điều kiện trong checkpoint. Nó lưu danh sách thư mục `pending`
  theo inode và giữ chặn cấp job mới trong lúc thu hồi. Giữ đường này cho
  job đã cài. [Rollover](../../libs/storage/src/config_branch_registry.cpp#L541).
- B1/A2 là hai job **đã được thu hồi trong cohort LAB RL09**. Báo cáo quota
  R40 ghi registry revision 17 và Root chưa reserve job 5. R42 reserve B5
  ở revision 19 sau rollover, giữ B3/A4 tại thời điểm đó. R44 cold đọc
  lại B5 trên slot B, registry revision 23, hai slot còn khớp và effect
  dispatch bằng 0. Các báo cáo này mô tả cohort đã lưu. Danh sách job
  dở trên một hệ thống đang chạy cần inventory riêng. Việc B5 thay slot B
  tự nó chưa đủ chứng cứ để thu hồi B3.
  [R40 quota](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b5-quota.tar) ·
  [R42 install](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-install.tar) ·
  [R44 cold](../../build/evidence/rl09-vmware-release-proof-20261207/r44-cp2-b5-cold.tar).

## Job nào có thể thu hồi

| Tình trạng job | Quyết định |
| --- | --- |
| Thiếu `prepared`, thư mục đích chưa tồn tại | Ứng viên ưu tiên. Root phải xác nhận thao tác gốc đã kết thúc trước khi có effect, chặn replay bền vững và chứng minh không còn tham chiếu qua inventory đầy đủ. Manager xác minh đích vắng mặt dưới khóa container. |
| Thiếu `prepared`, còn thư mục đích dở | Cùng điều kiện trên, cộng bằng chứng chính xác thư mục thuộc job, root và khóa theo inode, định danh store/epoch và layout đã được kiểm. Đích hoàn chỉnh mà thiếu receipt hoặc đích cũ không chứng minh được nguồn gốc đi qua reconcile trước. |
| Có receipt `prepared`, Root xác nhận chưa cài và chưa chọn | Có thể thu hồi sau khi đối chiếu receipt với chính thư mục đích và đạt toàn bộ điều kiện của nhánh hủy trước effect. Kiểm khả năng recover trước khi chốt hủy. |
| Thuộc reset cũ | Dùng reset mới để xác minh job cũ đã bị loại khỏi admission. Giữ job nếu còn tham chiếu của cặp boot, journal, archive, lease hoặc lineage. Đích chưa từng dùng đi theo nhánh hủy trước effect. Đích từng cài cần chứng nhận retirement tương ứng. |
| Đã cài, confirmed, rolled back hoặc từng được chọn | Đường rollover đã duyệt nếu checkpoint chính thức ghi rõ job đó và các tham chiếu đang giữ đã chuyển hết. Trạng thái terminal chỉ là một đầu vào của quyết định. |
| Có hold/lease còn hiệu lực, effect chưa rõ, inventory thiếu, job là nguồn của branch khác | Giữ job và tính vào quota. Trả lý do cụ thể để phục hồi đúng owner. |

Root đối chiếu theo registry ID/revision, job ID, operation ID, digest
plan, source/target branch, store/epoch, reset epoch/generation và release
digest. Các nơi bảo vệ tham chiếu gồm:

1. **Manager** — source đang mở, lineage anchors, active/fallback startup
   branch, source của job khác còn giữ, source hold, reset barrier và
   rollover đang dở. Một job con còn giữ tham chiếu tới branch cha thì
   giữ cả cha.
2. **Root và boot** — context/selection đã commit của cả hai slot, slot
   thực đang chạy, fallback/trial và last-good. Kiểm cả publish context
   dở dang, reservation ledger/record, install/activation/health intent
   và marker recovery. Trạng thái `reserved`, `context_published` hoặc
   journal chưa reconcile giữ job.
3. **Dữ liệu OTA** — installed reference, archive và draft đang đọc/ghi,
   staged bundle hoặc reservation còn liên kết job. Các receipt đã đóng
   phải tiếp tục dùng được theo contract status OTA. B8 chỉ thao tác lên
   entry registry và thư mục branch xác định, dưới quyền Manager.

## Thiết kế đề xuất

1. **Root chốt hủy trước effect.** Thêm bằng chứng hủy bền vững, có version,
   riêng cho đúng job/plan/reset. Root xác minh không có install/activation
   đã dispatch hoặc chưa biết kết quả, không còn writer/lease, và các
   nguồn nêu trên không còn tham chiếu. Stop, deadline, lỗi gửi hoặc mất
   ACK kích hoạt kiểm lại kết quả thực tế. Bằng chứng chỉ lưu sau khi
   admission đã khóa re-entry cho cùng job/operation; retry cùng yêu cầu
   trả kết quả đã chốt. Nếu còn source hold, Root phải chứng minh và
   hoàn tất đường release có thẩm quyền trước khi vào pha thu hồi. B8
   giữ policy release sau confirm hiện hành. Trường hợp chưa có bằng
   chứng release phù hợp giữ job.
2. **Ghi tiến độ trước khi xóa.** Manager nhận bằng chứng qua owner Root
   được xác thực và kiểm lại registry revision, selection/checkpoint
   digest, source/target identity, quyền đọc của cả hai bản boot và tình
   trạng reset. Lưu intent thu hồi xác định đích vắng mặt hoặc exact
   container, root và owner-lock inode. Giữ job tính vào quota tới khi
   hoàn tất. Hai owner dùng cùng thứ tự lấy khóa như đường rollover và
   cùng deadline gốc của thao tác thu hồi. Kiểm lại stop, lease và nguồn
   ngay trước mỗi thay đổi có hiệu lực.
3. **Thu hồi và đối chiếu sau lỗi.** Tái dùng bước xác minh/đổi tên/cô lập
   cây thư mục của `BranchFilesFactory` cho đích đã ghim. Đồng bộ thư mục
   cha và kiểm đích đã vắng mặt trước khi commit bỏ entry bằng CAS.
   Nếu lỗi sau rename, unlink hoặc fsync, reopen từ trạng thái đã commit
   và tiếp tục đúng inode. Inode thay thế, path không rõ chủ, entry mới
   hoặc evidence đổi thì chặn. Sau commit kiểm job cũ giữ trạng thái
   terminal, job mới dùng identity mới, và quota tính đúng trên cả
   registry lẫn thư mục.
4. **Tương thích và giới hạn.** Đề xuất giữ codec registry v1–v3 và đặt
   record hủy/tiến độ ở kho bằng chứng riêng có owner, schema và quota
   rõ ràng. Root và Manager phải kiểm record này tại hold/begin,
   prepare/recover và trước effect. Chỉ bật khi cả cặp reader đủ hiểu
   quy tắc chặn replay qua restart/rollback. Job cũ thiếu bằng chứng
   đủ điều kiện chỉ được báo lại. Record đang thu hồi giới hạn theo
   cap bốn job. Receipt hủy chỉ được dọn khi có cutoff bền vững chặn
   replay tương ứng. Giữ cap bốn và báo riêng trường hợp đầy registry,
   thiếu dung lượng filesystem và hết quota reservation/archive ở Root.

File dự kiến gồm `libs/storage/src/config_branch_registry.cpp` và header
tương ứng, `apps/manager/config_branch_prepare.cpp`,
`apps/manager/config_branch_files.cpp` và các header owner liên quan.
Phía Root dùng kho và guard từ `apps/update-agent/root_job_records.cpp`
và `config_branch_publication.cpp`. `config_branch_abandonment.cpp` nối
quyền Root → Manager trực tiếp trong composition native. Broker IPC và
reader đang triển khai vẫn dùng đường cũ. API `BranchAbandonmentSources`
yêu cầu lease cùng bằng chứng của boot, archive và effect owner. Native
fixture dùng dữ liệu thử cho các đầu vào đó. Selection, install context,
ledger Root, Root job record, registry và thư mục branch dùng mã owner thật.

## Kiểm thử native trên Ubuntu VMware

| Checkpoint | Ca kiểm và tiêu chí đạt |
| --- | --- |
| **CP0 · Inventory và tái hiện** | Dùng filesystem tạm thật, tạo bốn job dừng ở các điểm trước tạo thư mục, giữa prepare, trước ghi receipt và reset cũ. Xác nhận job số 5 trả `capacity`. Đối chiếu blocker theo từng owner, full inventory chặn thao tác nếu thiếu selection/record/lock. Giữ fixture R40/R42/R44 làm đối chứng cho đường rollover đã có. |
| **CP1 · Điều kiện và crash cut** | Ca dương xóa đúng entry có đích vắng, rồi đích dở có receipt sở hữu. Ca âm cho active/fallback/trial/last-good, parent của branch con, hold/lease còn sống, pending Root context, archive/draft còn giữ, reset đang dở, registry/selection revision lệch, reader cũ, inode thay thế và symlink. Fault trước/sau commit hủy, ghi intent, đổi tên thư mục, unlink, fsync và bỏ entry. Reopen xác minh chỉ tiếp tục đúng job. Request cũ bị từ chối sau restart. |
| **CP2 · Root → Manager và quota** | Một job hết tham chiếu được thu hồi, job số 5 reserve/prepare qua chính owner với ID mới khi Root còn quota. Giữ một ca đối chứng Root đầy riêng để phân biệt quota. Bốn job còn tham chiếu vẫn trả `capacity`. Chạy thêm reset cũ và prepared chưa từng có effect khi đủ chứng cứ, cùng nhánh rollover hiện hành. Kiểm digest của selection, boot/NOR fixture, cặp active/fallback, journal/last-good, archive và các job còn giữ. B8 đạt khi kết quả âm không phát effect hay xóa dữ liệu được bảo vệ, và kết quả dương sống qua crash/reopen. |

Target dự kiến là `sbk-edge-config-branch-registry-tests`,
`sbk-edge-config-branch-selection-tests`, `sbk-edge-config-owner-tests`
với các ca branch, `sbk-edge-root-job-record-tests`,
`sbk-edge-config-branch-publication-tests` và regression
`sbk-edge-rauc-health-retention-tests` nếu dùng chung helper. Bài tích
hợp chạy bằng fixture Root/Manager với file/disk image tạm, không cần
QEMU hay block device thật. Sau mỗi checkpoint lưu kết quả, SHA nguồn/
fixture, inventory trước/sau và biên nhận dọn tệp tạm.

## Kết quả ngày 12/12/2026

| Checkpoint | Kết quả đã kiểm |
| --- | --- |
| CP0 | 2/2 ca baseline. `begin` và `hold_source` trả `capacity` khi đủ bốn job. Reset cũ và việc dùng lại epoch qua reset mới không làm job cũ hợp lệ trở lại. |
| CP1 | 9/9 ca B8 trong bộ native. Tiến trình bị dừng ở các điểm ghi pin, ghi file tạm và commit dấu hủy, rename, unlink, fsync và commit registry. Reopen đúng đích tiếp tục được, đích đổi inode bị giữ, mất lease dừng trước unlink. Tham chiếu fallback, Root job record và các nguồn OTA thiếu bằng chứng đều chặn thu hồi. |
| CP2 | Root và Manager native giải phóng quota cho job thứ năm với ID mới, chặn job cũ sau restart và giữ nguyên install context cùng selection. Ca reset thật ở config store cho thấy reset đang dở chặn thu hồi, còn job thuộc reset cũ đã hết tham chiếu được thu hồi. Có kiểm regression rollover. Tổng 318/318 ca khác nhau qua năm bộ test, gồm 13 ca IPC chạy riêng trong namespace UID/GID 0. |

Chụp SHA-256 của 16 đầu vào sửa. Golden fixture trên Linux lấy lại byte LF
đúng Git index sau khi phát hiện bản Windows dùng CRLF. Log, XML,
toolchain, nguồn và checksum có trong
[bằng chứng native](../../build/evidence/review-b8-20261212/native-evidence.tar.gz).
SHA-256 archive là `dcbdb847f08bfa91cac01541a158dd5d50c05d49e5c6aa5f145171519a5d9d85`.
Đã lưu về Windows và dọn 1.619.554.304 byte của thư mục kiểm tạm trên VM
sau khi xác nhận không còn process sử dụng.

Kết quả chốt phần native cho composition bật riêng. Phần đưa vào OTA đang
triển khai còn cần adapter production cho bằng chứng boot/effect/archive
và xác minh cặp reader đã ký qua rollback.

[Kế hoạch CP3 trên Ubuntu VMware](b8-ota-branch-abandonment-cp3-plan.md).

## Kết quả ngày 14/12/2026

B8 CP3 đã chốt trên Ubuntu VMware. QEMU ARM64 với ảnh ký xác minh khả năng
từ chối close khi slot dự phòng có reader cũ, nhả quota đúng một job, mở
chỗ cho identity mới, và giữ dấu hủy qua crash, fallback và cold boot.
Chính sách phát hành production, board thật và HIL có phạm vi riêng.
[Báo cáo CP3](b8-ota-branch-abandonment-cp3-plan.md#chốt-b8-cp3-trên-ubuntu-vmware-ngày-14122026).
