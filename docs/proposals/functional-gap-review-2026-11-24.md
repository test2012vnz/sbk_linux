# Đề xuất: review chức năng và khoảng trống

Ngày 24/11/2026. Trạng thái: **Đề xuất**, chưa được duyệt vào kế hoạch.

Cập nhật yêu cầu cùng ngày: người dùng chọn cấu hình persistent bằng file để dễ quản lý và chỉ cần một hàm factory reset, gắn nút giữ 10 giây khi có board. Yêu cầu file config đã đồng bộ mục 8.1/19 của kế hoạch tổng; các phương án storage/reset chi tiết dưới đây vẫn là thiết kế cần chốt, chưa duyệt source.

## Phạm vi và giới hạn

Review dựa trên tài liệu: [kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) (mục 1–19, backlog PL/DV/CT/NT/VP/NB/OP/RL/MX, GAP01–GAP15, DEC01–DEC08) và [SESSION.md](../../SESSION.md), cộng tìm từ khóa trong kế hoạch. Chưa đối chiếu từng dòng source. Chưa có ước lượng SP chính thức; các item dưới đây cần phân rã và estimate riêng trước khi vào sprint.

Kết luận chung: kế hoạch đã bao phủ đa board, WAN/LAN, IPsec, OTA, Modbus/IEC104, điều khiển, alarm, fleet và commissioning. Khoảng trống nằm ở các chức năng được nhắc tên nhưng chưa có owner hoặc item backlog.

## P0: cần có trước khi vào G2/G3 (mục 1–5 và 10)

### 1 Time service

- **Vấn đề**: lịch/TOU, timestamp history, chứng thư IPsec/TLS đều phụ thuộc giờ UTC. Kế hoạch chỉ nhắc ở mục 5.3 (kiểm RTC/NTP trước chứng thư), 7.3 (kiểm nhảy giờ) và ma trận kiểm thử 12.1 (RTC mất pin, NTP jump, đổi múi giờ).
- **Hiện trạng**: bảng dịch vụ mục 3.1 không có owner cho thời gian hệ thống; không có item PL/NT/OP.
- **Đề xuất**: chốt owner của `CLOCK_REALTIME` và việc ghi RTC; NTP/chrony theo backend board; đặt giờ thủ công khi công trình không có Internet; trạng thái `time_valid` phát qua IPC; chính sách tác động của `time_valid=false` lên lịch, điều khiển theo TOU, xác thực chứng thư và ghi history. Deadline vẫn dùng monotonic.
- **Item dự kiến**: spike thiết kế (owner, contract, trạng thái), sau đó story back-end và test nhảy giờ.
- **Quyết định cần chốt**: owner (net-agent, Manager hay agent riêng), nguồn thời gian mặc định, hành vi điều khiển khi giờ không hợp lệ.

### 2 IPC dữ liệu Point/site, config và control

- **Vấn đề**: contract G0.3 chỉ mang health của resource ([ipc-contract.md](../architecture/ipc-contract.md) §6: không có Point telemetry). Chưa có đường chuyển PointId, giá trị, quality, snapshot site hay control intent; đây là đường găng đến G2/G3.
- **Hiện trạng**: PL05 chỉ ghi "IPC có version, deadline, queue bounded".
- **Đề xuất**: tách thành ba contract riêng:
  - PL05b: Point/site snapshot (PointId ổn định, đơn vị, quality, sampled time, age, sequence, identity generation).
  - PL05c: Manager→Runtime phân phối cấu hình (revision, applied state, CAS).
  - PL05d: control intent (command ID, nguồn, TTL, config revision, identity generation; tách desired/accepted/dispatched/readback/effect).
- **Điều kiện**: control intent cần DEC02 (bảng arbitration) đã chốt. Giữ nguyên ownership: IPC adapter không mở transport thiết bị.
- **Quyết định cần chốt**: schema Point và quy ước quality; kênh riêng cho control so với kênh status; auth/role cho nguồn lệnh khác nhau.

### 3 Tài khoản và Web hardening

- **Vấn đề**: OP04 chỉ ghi "account/session/role và HTTPS"; gateway nằm trong LAN công trình.
- **Đề xuất bổ sung tiêu chí**: không có mật khẩu mặc định dùng chung, bắt buộc đổi ở lần đăng nhập đầu, khóa tạm và rate limit khi đăng nhập sai, chính sách mật khẩu, tạo chứng thư HTTPS riêng từng gateway ở first-boot, audit đăng nhập/đổi quyền.
- **Hình thức**: mở rộng OP04 hoặc tách item riêng.

### 4 Chuyển đổi từ Aster ESP32

- **Vấn đề**: đã có thiết bị Aster ngoài hiện trường và Cloud giữ UUID. Mục 8.3 nói giữ UUID/field name nhưng không có công cụ hay quy trình chuyển.
- **Đề xuất**: spike ở G0/G2 để ánh xạ cấu hình Aster sang `hardware.json` và cấu hình site, danh sách profile/UUID tương ứng, và quy trình thay thiết bị tại công trình (chạy song song/shadow rồi cutover, rollback về Aster). Không sao chép credential Cloud mặc định.
- **Quyết định cần chốt**: phạm vi Aster đời nào cần hỗ trợ; có cần chạy song song cùng RS485 hay không (bất biến 3.3 cho một owner mỗi bus nên mặc định là không).

### 5 Factory reset

**Yêu cầu người dùng ngày 24/11/2026**: phạm vi này chỉ cần một hàm factory reset; khi tích hợp board thật, gắn hàm vào một nút cứng, giữ liên tục **10 giây** để kích hoạt. Không bổ sung các chế độ reset mạng/site riêng hoặc một dịch vụ recovery mới trong hạng mục này. Đây là yêu cầu chức năng; chưa là duyệt triển khai source.

- **Điểm vào đề xuất**: `factory_reset()` do Manager điều phối, không phụ thuộc Web. Chưa chốt chữ ký C++ trước khi có contract Config owner. Hàm trả trạng thái có thể phân biệt accepted/in-progress/completed/failed; accepted không có nghĩa đã xóa xong.
- **Owner**: Manager reset file cấu hình/tài khoản và history; Connector xóa outbox qua owner của nó; net-agent áp dụng cấu hình mạng nhà máy. Không để hàm reset sửa persistent store của service khác hoặc trực tiếp ghi thiết bị điều khiển.
- **Nút cứng triển khai sau**: adapter lấy ánh xạ nút từ profile board, debounce, đo thời gian bằng monotonic; nhả trước 10 giây thì hủy, đủ 10 giây gọi hàm một lần. Giữ nút lâu hơn không tạo thêm reset; phải nhả và nhấn lại mới rearm. Không thêm GPIO/số cổng cố định vào core.

**Phạm vi giữ/xóa đề xuất cần duyệt khi triển khai**

| Giữ lại | Xóa hoặc vô hiệu hóa |
| --- | --- |
| Firmware/slot hiện tại, update-platform và hardware profile đã provision | Cấu hình công trình, thiết bị, mapping và lịch do người dùng tạo |
| Board identity/serial, trust anchor OTA và credential danh tính nhà máy | Tài khoản/mật khẩu/session vận hành, credential Wi-Fi/4G/VPN/Cloud do công trình cấu hình |
| Cấu hình nhà máy tương thích board, cơ chế onboarding riêng của gateway | History, outbox, cache, lệnh chờ và liên kết công trình lưu cục bộ |
| Một record reset tối thiểu, không chứa secret, để phục hồi và chẩn đoán | Quyền điều khiển và lease của phiên vận hành cũ |

Credential danh tính nhà máy không bao gồm credential của công trình. Factory reset trả về trạng thái chưa commissioning, không dùng mật khẩu chung, không tự mở quản trị WAN hoặc replay control. Xóa dữ liệu ở đây là reset logic; không cam kết secure erase trên eMMC. Việc bỏ liên kết trên Cloud cần contract riêng, không coi reset offline là đã xóa phía server.

**Flow tối thiểu**: kiểm tra bộ cấu hình nhà máy hợp lệ và không có OTA install/boot trial đang chiếm maintenance → khóa nhận thao tác mới, đưa Runtime về trạng thái an toàn đã chốt → ghi reset intent bền vững → các owner dừng writer, vô hiệu hóa generation cũ, reset dữ liệu thuộc quyền sở hữu → commit cấu hình nhà máy/generation mới → khởi động lại các service hoặc reboot có điều phối → xác nhận trạng thái chưa commissioning. Không reset hardware topology về một mẫu board mặc định.

Reset file cấu hình và nhiều DB không phải một transaction SQLite duy nhất. Reset intent là file có phase/generation, commit bền vững và cho phép chạy lại an toàn sau mất nguồn; bootstrap hoàn tất reset trước khi mở điều khiển hoặc phát lại outbox. Nếu lưu trữ lỗi, không báo completed hoặc tự format toàn bộ data. Recovery khi kernel/cả hai slot không boot vẫn thuộc DEC06 hiện có, ngoài phạm vi hàm này.

**Kiểm thử khi được duyệt source**: reset lặp/idempotent, dữ liệu giữ/xóa, không replay lệnh/outbox, conflict với OTA, lỗi I/O/full disk và restart ở từng phase. Trước khi có board, chỉ dùng thư mục/disk image thử cách ly; sau đó kiểm nút nhả sớm/đủ 10 giây/giữ lâu/chống dội trên HIL.

### 10 Chính sách storage và tuổi thọ eMMC

**Phương án khuyến nghị ngày 24/11/2026**: rootfs A/B chỉ đọc + ext4 cho dữ liệu persistent + cấu hình bằng file JSON commit nguyên tử + SQLite WAL/FULL cho history/event/audit/outbox, ghi theo batch theo mức quan trọng + history có chọn lọc/aggregate + quota độc lập. Mục tiêu là giảm dữ liệu cần lưu và số transaction đồng bộ, đồng thời biết rõ dữ liệu nào đã bền vững. Các giá trị bên dưới là cấu hình tham chiếu để benchmark, chưa là tính năng hoặc số đo production.

**Layout và ownership**

| Vùng | Chính sách | Nội dung |
| --- | --- | --- |
| Bootloader và boot metadata | Chỉ owner boot/update được ghi | Binary bootloader, trial counter, xác nhận slot; metadata có thể ghi khi boot, không chỉ OTA |
| rootfs A / B | Slot đang chạy `ro` | Binary, thư viện, Web, schema và profile đóng gói; updater ghi inactive slot |
| Vùng factory/provisioning | Quyền ghi riêng, mặc định chỉ đọc khi có thể | Board identity, hardware/update-platform profile, trust anchor, credential nhà máy |
| Persistent critical, ví dụ `/persist` | Filesystem ext4 riêng, `noatime`, dự trữ dung lượng | Config/tài khoản, revision/journal, reset intent và bản cấu hình tốt đã xác nhận |
| Persistent hot data, ví dụ `/data` | ext4 `noatime`, quota riêng từng workload | History, event/audit, outbox; staging OTA có quota và dự trữ riêng nếu cùng filesystem |
| `/run`, `/tmp`, debug log | RAM/tmpfs có trần theo RAM board | Snapshot, cache, socket, buffer ghi và log vòng |

Tên mount và kích thước vùng nằm trong update-platform/image recipe theo board, không rẽ nhánh model hoặc hard-code vào business logic. Tách filesystem critical/hot ngăn history chiếm hết dung lượng config; các vùng vẫn cùng thiết bị eMMC nên không cô lập hỏng phần cứng. Chưa chốt kích thước rootfs/staging khi chưa biết image thực và quy trình RAUC.

Manager giữ owner file config/history, Connector giữ owner outbox; mỗi DB có một writer/checkpoint owner. Thư viện storage cung cấp cơ chế chung cho file/SQLite, không thêm một service ghi mọi store. Runtime không chờ lưu history để quyết định điều khiển.

**Cấu hình bằng file: yêu cầu đã chọn, cơ chế commit đề xuất**

- Cấu hình persistent dùng JSON UTF-8 dễ đọc, schema/version và revision. `hardware.json`, device profile, cấu hình công trình và update-platform config giữ các lớp/owner riêng. Không đưa cấu hình vào DB rồi chỉ export JSON để quản lý; file là nguồn chính.
- Với cấu hình công trình, đề xuất chia nhóm site/devices/network/VPN/schedules/time/storage thành file trong một generation, có metadata/manifest. Tên và ranh giới file phải chốt ở PL06.1, không tạo hoặc sửa schema/runtime config trong đợt tài liệu này. Account policy/hash được bảo vệ theo ACL; không lưu password plaintext trong JSON thông thường.
- Secret/private key nằm trong file riêng có quyền hạn chế, config dùng secret reference. Không đưa secret vào manifest public, export hoặc audit diff. Backend OS có thể cần file định dạng riêng; đó là kết quả apply do owner tương ứng tạo, không phải nguồn desired cạnh tranh với JSON.
- Manager đọc active pointer một lần, kiểm generation và validate toàn bộ schema/semantic/binding trước publish snapshot immutable. Chỉ Manager được commit site config; consumer dùng IPC snapshot, không tự đọc/ghi nhiều file rồi ghép revision khác nhau.
- Khi commit: stage generation mới ở cùng filesystem → ghi/sync từng file và metadata → sync các directory chứa file, publish generation và sync parent → ghi/sync active pointer tạm → rename thay active pointer → sync directory chứa pointer → mới báo saved/publish revision. Rename là atomic publication, chưa đủ durability nếu thiếu sync directory [S7][S8]. Không giả định rename nhiều file riêng rẽ là atomic cả nhóm.
- Khởi động chỉ nhận generation được commit tham chiếu hợp lệ; không tự lấy generation có số lớn nhất hoặc candidate bỏ dở. Giữ bản tốt đã xác nhận và cleanup có giới hạn, không xóa generation/secret đang được active, last-good hoặc OTA rollback tham chiếu. Migration giữ software/config-schema pair tương thích.
- Nếu rename đã thành công nhưng sync cuối lỗi, có thể chưa biết chắc durability: trả lỗi có trạng thái commit chưa xác định và reconcile trước khi nhận lần ghi tiếp theo; không mù quáng rollback/ghi lại bằng revision cũ. Quy tắc CAS và recovery chính xác thuộc contract PL06.
- Có thể mở/backup file để quản lý và sửa candidate qua import/reload được validate hoặc maintenance dừng writer. Không chỉnh trực tiếp generation active khi Manager chạy, không tự apply khi file watcher báo thay đổi. File lỗi không bị ghi đè bằng default.
- Chỉ ghi config khi nội dung/revision đổi; heartbeat/last-seen không rewrite file. Config journal/reset intent cũng là file nguyên tử. Nếu cần audit DB, dùng commit ID để reconcile từ metadata đã loại secret; không coi ghi JSON và SQLite là cùng một transaction.

**Độ bền và chu kỳ ghi ban đầu**

| Dữ liệu | Chính sách ghi đề xuất | Khi mất nguồn |
| --- | --- | --- |
| Config, quyền/tài khoản, journal cấu hình, reset intent | File JSON/generation nguyên tử; sync file/directory, commit ngay khi thay đổi trước ACK/publish revision | Commit đã xác nhận phải tồn tại với storage đáp ứng sync; vẫn nghiệm thu power-cut |
| Alarm/audit quan trọng | WAL + FULL; sự kiện quan trọng commit sớm, nhóm sự kiện thường có thể batch tối đa 1 giây | Công bố rõ event đã nhận hay đã lưu; không báo bền vững trước commit |
| History telemetry | WAL + FULL; batch tối đa 60 giây hoặc 4 MiB, tùy điều kiện nào đến trước | Có thể mất buffer RAM chưa commit; mục tiêu cửa sổ khoảng 60 giây cộng độ trễ I/O khi hệ thống khỏe |
| Chỉ số điện năng/counter quan trọng | Giữ counter gốc, quality, rollover/reset; ghi theo policy riêng, ban đầu 30–60 giây | Không thay bằng trung bình công suất rồi coi là counter gốc |
| Outbox cần bền | WAL + FULL; batch 1–5 giây, chỉ publish/ACK durable-enqueue sau commit | Batch chưa commit chưa được nhận là bền; ACK cursor có thể gom ghi, restart có thể gửi trùng |
| Debug log, last-seen, cache/snapshot | RAM có giới hạn; ghi bản lỗi quan trọng có rate limit | Chấp nhận mất phần volatile; trạng thái phục hồi bắt buộc không được chỉ giữ RAM |

WAL/FULL được chọn làm baseline cho history/event/audit/outbox, không áp dụng cho file cấu hình. FULL đồng bộ WAL sau commit; NORMAL cho phép transaction gần nhất mất sau power loss và không đưa ra giới hạn "vài giây" [S1]. Giảm tần suất commit bằng batch vẫn cần chốt yêu cầu mất dữ liệu của từng workload. Các mốc thời gian trên là target khi I/O khỏe; queue/backpressure phải báo degraded/drop khi không đạt, không hứa RPO cố định khi storage lỗi. Không tắt fsync/barrier để đạt benchmark.

Outbox batch chỉ áp dụng telemetry/event theo contract; không đưa control command vào replay. Chốt message ID/dedup với backend, không suy ra exactly-once từ MQTT ACK. Không ghi cùng một config xuống nhiều nguồn persistent; metadata như cấu hình tốt đã xác nhận hoặc generation phục hồi vẫn phải được lưu khi thay đổi.

**Giảm lượng history trước khi tối ưu SQL**

- Tốc độ poll, publish Cloud và ghi history là ba policy riêng. Không mặc định lưu tất cả point ở mỗi lượt poll. Profile phân loại point: không archive, sự kiện khi thay đổi, counter, telemetry theo phút hoặc raw chẩn đoán được bật rõ ràng.
- Telemetry lưu theo cửa sổ, có thể gồm last/min/max/avg, số mẫu hợp lệ, coverage và quality. Không biến mẫu lỗi/stale thành 0; không dùng min/max/avg thay dữ liệu billing hoặc counter gốc. Deadband có heartbeat và vẫn ghi chuyển trạng thái quality quan trọng.
- Mục tiêu retention khởi đầu cho point được chọn: theo phút tối đa 24 giờ, 15 phút tối đa 30 ngày, năng lượng ngày tối đa 24 tháng. Raw chỉ cho danh sách chọn lọc, quota/retention ngắn và có thời hạn bật. Đây là mục tiêu chịu ràng buộc dung lượng, không bảo đảm đủ số ngày trên mọi board/fleet.
- Tại 30.000 point, một hàng/point/phút vẫn là 43,2 triệu hàng/ngày. Baseline benchmark history dùng block nhị phân có version theo thiết bị/cửa sổ, chia block khi chạm giới hạn, index metadata phục vụ truy vấn; so sánh với hàng/point để kiểm CPU/query/write thực tế trước khi chốt format. Không dùng trực tiếp wire DTO IPC làm schema lưu trữ.
- Giữ PointId, đơn vị, quality, clock generation và timestamp/age trong dữ liệu; định danh segment không chỉ dựa vào UTC để bước nhảy giờ không ghi đè file hoặc làm sai retention. Format history có version/migration độc lập với firmware và IPC.

Ví dụ 300 thiết bị × 100 point × 24 byte/mẫu mỗi 10 giây tạo khoảng 6,22 GB/ngày dữ liệu thô, khoảng 22,7 TB/10 năm chưa có index/WAL/filesystem/OTA. Đổi từ 10 giây sang một phút giảm số cửa sổ 6 lần, **không đồng nghĩa giảm tổng byte 6 lần** khi lưu thêm aggregate. Lợi ích cuối cùng phải đo với payload và danh sách archive thực.

**SQLite, checkpoint và retention**

- Giữ pin SQLite đã vá theo kế hoạch mục 19.3; prepared statement, transaction batch, ít index; không index mọi field telemetry. `page_size` bắt đầu từ mặc định 4 KiB khi build hỗ trợ rồi benchmark, không suy ra từ erase block vật lý phía sau eMMC FTL.
- Checkpoint do writer owner lên lịch theo byte/thời gian; không tăng `wal_autocheckpoint` vô điều kiện. Reader có deadline/pagination để không giữ WAL vô hạn; đọc lâu có thể chặn checkpoint [S2]. Target tham chiếu cho history: checkpoint khi WAL khoảng 4 MiB, ngừng nhận ghi telemetry mới trước ngưỡng 64 MiB có tính batch tối đa; xử lý reader quá hạn và retry có giới hạn. Ngưỡng thực phải được kiểm áp lực.
- Buffer history tham chiếu tối đa 16 MiB, batch tối đa 4 MiB; các queue khác và tổng process có ngân sách riêng. Không để nhiều queue đều dùng tối đa RAM độc lập rồi gây OOM. Backpressure storage không được giữ state lock hoặc chặn control loop.
- History chia DB segment hữu hạn theo thời gian/dung lượng và tầng retention. Đóng/checkpoint segment, kiểm reader lifetime rồi mới xóa cả bộ file đã hết hạn; không unlink DB/WAL đang hoạt động. Không xóa hàng triệu dòng hoặc VACUUM toàn bộ history định kỳ. Cấu hình dùng file/generation, không có config DB.
- Rollup hoàn tất và lưu metadata trước khi xóa dữ liệu nguồn, không tạo lỗ hổng khi mất nguồn giữa hai bước. Nhiều DB không có atomic transaction toàn cục [S2]; file config cũng không cùng transaction với DB, factory reset dùng intent/generation như mục 5. Backup SQLite qua API/quy trình nhất quán, không copy riêng file `.db` đang WAL; backup config lấy một generation nhất quán và loại secret theo policy.

**Quota và xử lý đầy/lỗi**

- Vùng critical có dự trữ riêng để commit config/reset journal. Hot data có quota độc lập cho history, outbox, event/audit, log và staging; quota tính cả DB/WAL/SHM, temp và phần cần cho checkpoint/rollup, không chỉ kích thước `.db`.
- Giữ khoảng 20% hot filesystem làm mức trống khởi đầu để benchmark; không cấp toàn bộ phần này cho service. Dung lượng recovery/OTA phải được tính thêm theo layout, không coi 20% là quy tắc đủ cho mọi board.
- Khi gần quota: hết hạn debug/raw trước, giảm lưu telemetry ít quan trọng theo policy đã công bố, giữ counter/alarms/audit ưu tiên. Có counter dropped/coalesced và trạng thái degraded. Không âm thầm giảm dữ liệu bắt buộc của hợp đồng; nếu không thể lưu alarm quan trọng phải báo lỗi lưu trữ.
- Outbox offline có giới hạn; loại/coalesce telemetry theo contract và ưu tiên, không trộn policy với replay IEC104. Không giữ dữ liệu vô hạn khi mạng mất nhiều tháng.
- Mất storage hoặc filesystem read-only: không báo lưu config/queued bền vững thành công. Runtime tiếp tục hoặc về fail-safe theo policy input/control, không tự tạo cấu hình trắng rồi điều khiển và không tự format eMMC.

**Filesystem, OTA và đường ghi**

- Chọn ext4 `noatime`, giữ journal metadata và flush/barrier của stack làm baseline đầu tiên [S3]. F2FS/lazytime chỉ thay sau benchmark và power-cut có lợi thực tế trên kernel/board đích. Không coi format filesystem là biện pháp bảo đảm tuổi thọ.
- Rootfs đang chạy không remount `rw` trong vận hành/bảo trì thông thường; update qua inactive slot hoặc quy trình recovery đã có. Verified boot/dm-verity là gate bảo mật riêng. Migration persistent phải giữ cặp software/data hợp lệ khi rollback.
- Lập allowlist đường ghi của machine-id, network/IPsec backend, chứng thư, DHCP, random seed và service state; đặt ở vùng persistent hoặc RAM phù hợp. Dùng canonical path/bind mount đáp ứng quyền của từng component; không symlink private IPC key vì host adapter hiện kiểm `O_NOFOLLOW`.
- Boot metadata, factory identity, critical config và hot data có vòng đời độc lập qua OTA/reset. Bảo toàn identity không đồng nghĩa giữ credential công trình sau factory reset.
- `fstrim` là tác vụ maintenance có điều kiện nếu thiết bị/kernel hỗ trợ và đã đo ảnh hưởng; không bật discard liên tục làm mặc định. pSLC/enhanced area là quyết định provisioning theo mã eMMC, có thể giảm dung lượng và có thao tác không đảo ngược; không phải tùy chọn runtime [S5].

**Ngân sách tuổi thọ và quan sát**

- Chốt tuổi thọ mục tiêu tham chiếu 10 năm, xác nhận theo sản phẩm. Nếu nhà cung cấp công bố TBW theo host writes: ngân sách host write/ngày = TBW × phần dành cho workload / số ngày thiết kế. Ví dụ TBW giả định 20 TB, dành 70% cho vận hành trong 10 năm → khoảng 3,84 GB/ngày; đây không phải rating của board mẫu. Nếu rating theo NAND program bytes phải tính write amplification phù hợp, không nhân hai lần.
- Đo host writes bằng counter thiết bị/phân vùng và xử lý reset counter; `/proc/diskstats` không cung cấp bytes theo từng DB [S4]. Writer ghi metric logical bytes/transaction/checkpoint/drop; tracing theo file/VFS bổ sung khi benchmark. Không cộng thống kê whole-device với partition vì sẽ đếm trùng.
- Đo thêm p95/p99 commit latency, WAL peak, dung lượng/quota, reader age, RAM/queue peak và tác động lên control deadline. Không hứa phần trăm giảm ghi hoặc số năm tuổi thọ khi chưa có benchmark/mã eMMC.
- Đọc EXT_CSD life-time/pre-EOL nếu phần cứng hỗ trợ; đó là ước lượng hao mòn thô, không quy đổi trực tiếp thành số năm còn lại [S6]. Chốt eMMC công nghiệp/pSLC, nhiệt độ và retention theo datasheet, chi phí, tải ghi và thử target.

**Triển khai và kiểm chứng đề xuất**

1. Chốt contract file config/durability/quota/reset cùng Config owner trước source; giữ ownership mục 19.3, chưa đổi schema/IPC hay dependency trong đợt tài liệu này. PL06 ưu tiên file backend/Config owner; chưa cần đưa SQLite dependency vào chỉ để lưu cấu hình.
2. Host CP1: test transaction/ACK, queue/quota/backpressure, disk-full/IO-failure, reader chặn checkpoint, segment/rollup/retention, reset lặp và process crash tại từng phase. Benchmark scan/history/outbox với fleet tham chiếu, đo write/CPU/RAM/query trước khi chốt block format và các ngưỡng.
3. QEMU CP2: image rootfs `ro`, allowlist đường ghi, layout/migration/OTA rollback và reboot giữa chừng. Không coi kill process hoặc QEMU reset là bằng chứng power-cut eMMC.
4. Board/HIL gate riêng: mất điện vật lý ở các điểm ghi quan trọng, đầy data vẫn lưu config, kernel/flush/discard, nhiệt và workload kéo dài. Stress ghi rút ngắn chỉ hỗ trợ đánh giá, không được gọi là đã chứng minh 10 năm độ bền.

**Phạm vi source tương lai cần trình duyệt riêng**: `libs/config` (schema/semantic config), `libs/storage` và platform file adapter (atomic file/generation/recovery; SQLite/migration/quota/segment ở đợt dữ liệu), `apps/manager` (file Config owner/history và `factory_reset()`), `apps/connector` (outbox), `apps/net-agent` (apply mặc định), platform/image recipe và `apps/update-agent` (layout/maintenance khi tích hợp), test component/integration cùng technical docs. Không tự triển khai toàn bộ phạm vi này từ đề xuất; phân rã từng kế hoạch có file/component, tương thích và checkpoint trước khi người dùng “duyệt”.

**Nguồn đối chiếu**: [S1 SQLite synchronous](https://www.sqlite.org/pragma.html#pragma_synchronous), [S2 SQLite WAL](https://www.sqlite.org/wal.html), [S3 Linux ext4](https://docs.kernel.org/admin-guide/ext4.html), [S4 Linux I/O statistics](https://docs.kernel.org/admin-guide/iostats.html), [S5 mmc-utils](https://kernel.googlesource.com/pub/scm/utils/mmc/mmc-utils.git/+/f5937b8e1760ce2e98e4c68789e88b680db57115/mmc.1), [S6 congatec eMMC lifetime](https://www.congatec.com/fileadmin/user_upload/Documents/Application_Notes/AN50_eMMC_Lifetime.pdf), [S7 Linux rename](https://man7.org/linux/man-pages/man2/rename.2.html), [S8 Linux fsync](https://man7.org/linux/man-pages/man2/fsync.2.html). Các chu kỳ/quota/layout ở trên là đề xuất của dự án, không phải cấu hình được các nguồn bảo đảm tối ưu.

## P1

| # | Chức năng | Nội dung đề xuất |
| --- | --- | --- |
| 6 | Vòng đời chứng thư tập trung | Inventory chứng thư Web HTTPS, MQTT CA, IPsec; cảnh báo hết hạn; gia hạn có phân quyền. Mở rộng GAP15. |
| 7 | Quota và rotation log | Chính sách spdlog rotation và giới hạn dung lượng để không mòn eMMC; đưa vào diagnostic bundle (OP02); thêm dòng vào bảng quota mục 8.2. |
| 8 | Endpoint metrics | Mục 19.2 đã chọn Prometheus text exposition nhưng chưa có item; cần ACL/zone và danh sách metric. |
| 9 | Xuất CSV/báo cáo năng lượng | API export từ history có giới hạn kích thước/khoảng thời gian, phân quyền; liên kết GAP11 và commissioning report. |

## Chỉ làm khi có yêu cầu khách hàng

OCPP/EV charger, cảm biến bức xạ/thời tiết (GAP07 mới nhắc tới), SNMP, SunSpec auto-discovery (một phần thuộc GAP02). Chưa có nhu cầu nên không đưa vào baseline.

## Quyết định đang chặn

- **DEC02** (ai giữ quyền điều khiển): trước control intent và executor (CT02).
- **DEC01** (IEC 62056-21 có thuộc release đầu hay không): trước adapter northbound và profile công tơ.

## Thứ tự đề xuất

1. Sau khi chốt G0.3.5: viết contract IPC Point/config/control (mục 2) cùng việc chốt DEC02.
2. Thêm time service (mục 1) vào bảng dịch vụ 3.1 và backlog trước G2.
3. Thêm mục 3 vào OP04, mục 4 vào backlog; mục 5 chỉ bổ sung factory reset vào DEC04/DEC05, gắn nút 10 giây khi có board. Không mở rộng các chế độ recovery trong phạm vi này; DEC06 giữ backlog hiện có.
4. Chốt policy mục 10 (storage) cùng Config owner ở G0/G1; phần layout/eMMC theo board vì ảnh hưởng OTA A/B và persistence, benchmark ở OP01.
5. Mục 6–9 để P1; mục 7 (log) nên làm cùng mục 10.

## Việc cần làm để đưa vào kế hoạch

Yêu cầu cấu hình bằng file đã đồng bộ mục 3.4/8.1/19 của kế hoạch tổng và SESSION.md ngày 24/11/2026. Tích hợp đầy đủ các mục gap còn lại vào bảng dịch vụ 3.1, backlog mục 11 hoặc 17.5 và các DEC ở mục 18 vẫn là bước riêng; chưa triển khai source. Phần source phải có kế hoạch cụ thể và được người dùng “duyệt” theo AGENTS.md.
