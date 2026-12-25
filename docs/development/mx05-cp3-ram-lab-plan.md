# MX05 CP3 · Chốt LAB cảnh báo trong RAM

Ngày 10/12/2026. **CP3 LAB cảnh báo trong RAM đã đạt trên Ubuntu VMware.**
CP3 xác nhận snapshot ghép MX05 với PL10 đã vá Trantor, bao gồm các ca
đồng thời ở đường ACK. CP0–CP2b giữ bằng chứng theo từng snapshot đã pin.
Giữ **MX05** mở trên roadmap. Database, lưu bền, board thật và OP01 để sau.

## Bằng chứng đã đối chiếu

Đã tính lại SHA-256 của ba archive và **77 tệp** trong manifest, đọc JUnit,
exit status và trace process. Kiểm lại mã/fixture liên quan ở worktree.
Số liệu dưới đây thuộc đúng snapshot của mỗi checkpoint.

| Tiêu chí | Bằng chứng đã có | Phạm vi CP3 cần xác nhận |
| --- | --- | --- |
| Ngưỡng, hysteresis, delay và clear | CP1 10/10 ca MX05. CP2a nhận SG33CX qua PTY và telemetry IPC thật. CP2b kiểm chuỗi 65 → 80 → 72 → 65 kW qua API và clear trên Firefox. Rule LAB mở từ 75 kW đủ 1 giây, hết từ 70 kW đủ 2 giây. | Giữ nguyên oracle. Dùng lại bằng chứng lõi khi source, fixture và flags liên quan còn khớp. |
| Maintenance và chất lượng nguồn | CP1 kiểm quality, giá trị 0 hợp lệ, mẫu cũ hoặc trùng, đổi scope và maintenance. CP2a kiểm sentinel hủy delay, maintenance giữ occurrence/ACK và chỉ mẫu mới tiếp tục được. CP2b API báo unavailable khi mất dữ liệu, giữ occurrence hiện tại. | Maintenance cơ bản của MX05 đã có ca tích hợp CP2a. Suppression theo lịch thuộc GAP05 P1. |
| Quyền ACK và ba restart | CP2b API, Firefox 130 có xác minh CA và trace PID/epoch. Viewer/restricted bị từ chối, operator/admin có ca dương, hai request song song ghi một ACK. Firefox đọc lại sau khi fixture bỏ phản hồi POST. Runtime giữ ACK, Manager xóa RAM và từ chối token epoch cũ `409`, Web xóa phiên và từ chối cookie cũ `401`. | Xác nhận lại đường Web trên snapshot với Trantor đã vá. Bổ sung ca ACK còn chờ lúc stop và thu reply, phân biệt lệnh đã bàn giao với lệnh bị chặn. |
| Event storm và giới hạn tài nguyên | CP1 xử lý **262.144 mẫu, 65.536 occurrence, 16 rule** trong lõi. CP2a/CP2b có kiểm giới hạn hàng đợi 8 và deadline ở worker/adapter. | Gắn bằng chứng burst cho **lõi**. Kiểm hẹp qua IPC/Web rằng tải ACK bị chặn theo quota, request không được nhận không làm đổi state và service phục hồi khi tải giảm. |
| Hồi quy và công cụ | CP1 còn 5/5 ca AlarmFilter OP02 trong bộ nhớ. CP2b Manager IPC 110/110, PL10 5/5 khi bật và 1/1 khi tắt, smoke tối ưu theo phạm vi và ASan/UBSan worker/adapter đạt. GCC TSan chưa chạy hợp lệ, probe tối giản lỗi runtime mapping trước `main`. | Dùng toolchain Clang 19 đã chạy được ở PL10 để kiểm đường MX05. Bằng chứng PL10 riêng chứng minh môi trường TSan dùng được. |

[CP0–CP1](mx05-alarm-lifecycle-plan.md#kết-quả-cp0cp1-native-ngày-10122026) ·
[CP2a](mx05-cp2a-runtime-manager-plan.md#kết-quả-native) ·
[CP2b](mx05-cp2b-pl10-web-plan.md#kết-quả-trên-ubuntu-vmware) ·
[TSan PL10](pl10-tsan-closeout.md#cp3--tsan-và-phần-mềm-labnative-đã-chốt).

CP1 có 17 tệp, CP2a có 20 và CP2b có 40. Tại lần rà này, source/header và
fixture lõi CP1 còn khớp hash. `dependencies.lock.json` và CMake module
đã đổi, nên kết quả CP1 gắn với build ban đầu. CP2a có sáu input đã đổi qua
CP2b, ca process CP2a đã được chạy lại trong CP2b. CP2b có 55 input khớp
Windows sau chuẩn hóa LF, một file test shutdown của PL10 khác bản pin,
cộng với các tệp ghép hunk và hai input dependency PL10 giữ baseline cũ.
Hai biên bản MX05 và PL10 TSan đang chứng minh hai snapshot khác nhau.

## Trình tự CP3 trên Ubuntu VMware

1. **Pin snapshot tích hợp và đối chiếu contract.** Dùng phần MX05 đang có
   với bản vá Trantor PL10 đã nghiệm thu. Pin source, generated descriptor,
   profile, dependency/patch, compiler/flags và binary hash, xác minh nguồn
   thực dùng bằng build graph hoặc depfile. Không dùng HEAD thay cho
   manifest. Giữ IPC feature opt-in, tương thích peer cũ, quyền và deadline
   trước/sau handoff. Chuẩn hóa mô tả RAM và HTTPS loopback trong contract
   [Manager](../architecture/mx05-ram-alarm-lab.md) và
   [Web](../architecture/mx05-pl10-web-lab.md).
2. **Chạy nhóm kiểm native tập trung.** Gom một lượt Debug cho CP2a, CP2b
   API/Firefox, schema và hồi quy PL10 liên quan. Kiểm peer không có feature
   và cấu hình MX05 tắt. Dùng lại kết quả khi toàn bộ input liên quan khớp.
   Chạy smoke tối ưu trên snapshot cuối. Thêm ca có điểm chờ xác định cho
   logout/thay phiên trước bàn giao, ACK hết deadline hoặc còn pending khi
   stop, và ACK lặp sau clear. Kiểm dưới tải ACK/GET có giới hạn rằng
   backend trả đúng mã quá tải, không ghi ACK ngoài quyền/deadline và luồng
   đọc hồi phục. Dùng oracle view/đếm ACK của Manager.
3. **Kiểm sanitizer và chốt.** Dùng cấu hình Clang 19 TSan đã xác nhận ở
   PL10, giữ runtime probe và positive control. Chạy worker/adapter
   ACK–poll–stop và process API qua HTTPS với instrumentation của các
   thành phần chạy đồng thời liên quan. ASan/UBSan tập trung vào parser,
   queue và lifetime bị ảnh hưởng. Ghi rõ mức kiểm theo artifact. Kết quả
   lỗi runtime hoặc dependency closure chưa khớp vẫn ghi là chưa xác minh.
   Nếu tất cả ca thuộc phạm vi đạt, ghi **CP3 LAB trong RAM đạt** trong
   checkpoint và `SESSION.md`. Lưu log, JUnit, trace, manifest, checksum và
   biên nhận cleanup. Xác minh archive trên Windows rồi dọn fixture, key/CA,
   profile Firefox và tệp chuyển sau khi process dừng. Giữ cache dùng lại.

Phạm vi dự kiến là test hiện có tại `apps/manager/observability/tests/`,
`tests/integration/mx05_runtime_manager_test.py` và `tests/pl10/`, đăng ký
CTest tương ứng nếu cần, tài liệu contract/evidence và `SESSION.md`.
Snapshot sử dụng `apps/manager/`, `apps/manager/web/`, Manager IPC, schema
và UI hiện có. Thay đổi hành vi nếu phát hiện lỗi cần khoanh riêng theo
AGENTS.md. CP3 LAB dùng hợp đồng hiện hành, không có migration dữ liệu.
Native trên Ubuntu VMware là gate của kế hoạch này.

## Điều kiện gạch MX05 trong roadmap

- [Hàng MX05](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#175-backlog-bổ-sung-từ-nghiên-cứu)
  là story full-stack mở rộng OP02. Các tiêu chí hành vi ghi trong hàng
  gồm hysteresis, delay, ACK, clear, maintenance, data quality và event
  storm. Hàng này không quy định engine database, board hay OP01.
- [Ma trận nghiệm thu của dự án](dv01-mx02-mx05-closure-checkpoints.md#mx05--vòng-đời-cảnh-báo)
  hiện yêu cầu full-stack có thêm lưu bền và bằng chứng phục hồi. Để gạch
  MX05 theo phạm vi này, cần chốt contract lưu bền, tích hợp với Manager
  và kiểm hành vi sau restart, tương thích phiên bản và hồi quy OP02 ở
  đúng ranh giới bị chạm. Chọn schema/kho và chính sách phục hồi ở đợt
  được người dùng giao sau.
- Có thể ghi **LAB trong RAM đạt** ngay khi CP3 qua. Nếu người dùng muốn
  đóng MX05 theo phạm vi P0 RAM trên roadmap, cần chốt rõ điều kiện nghiệm
  thu đó và theo dõi lưu bền riêng. Escalation, suppression nâng cao và
  notification connector thuộc GAP05 P1. Board thật và OP01 để sau theo
  chỉ đạo hiện tại.

## Kết quả nghiệm thu trên Ubuntu VMware

Người dùng duyệt CP3 cho LAB trong RAM ngày 10/12/2026. Snapshot native
x86_64 ghép phần CP2b vào baseline VMware, thêm bản vá Trantor đã nghiệm
thu của PL10 và các ca kiểm CP3. Kiểm hash hai tệp Trantor sau vá trong cả
Debug và TSan. Dùng lại đúng delta khởi tạo FIEMAP của PL10 trên bản sao
VM để Clang biên dịch. Worktree Windows chỉ đổi test và tài liệu trong
lượt này. Manifest ghi source/descriptor/profile/dependency, ELF và flags.

| Kiểm | Kết quả |
| --- | --- |
| Debug native và Firefox | 7/7 CTest khi bật, 1/1 HTTPS khi tắt với route cảnh báo trả 404, 110/110 Manager IPC. Hồi quy CP2a process, Manager config process và descriptor v1 đạt. Firefox 130 có CA LAB, giữ xác minh chứng chỉ, kiểm hiển thị, ACK và đủ ba restart. |
| ACK đang chờ và quá tải | Đặt điểm chờ trong worker cho đúng occurrence đang mở. Hết hạn trả `deadline_expired`, stop trả `stopped`, cả hai giữ nguyên ACK. Fixture executor kiểm logout và đổi phiên trước bàn giao. API trả 409 với ACK sau clear, 429 khi quá quota, đọc lại thành công và bộ đếm ACK giữ nguyên. Peer thiếu feature nhận 503. |
| Clang 19 TSan | Probe sạch 3/3, positive control phát hiện race. Worker trực tiếp và 3/3 CTest đạt, gồm API HTTPS với Runtime/Manager/PL10 thật. Không có report TSan từ ứng dụng. Audit xác nhận 568 đơn vị biên dịch của tập target và transport, gồm Trantor đã vá, cùng symbol sanitizer trong các binary. libmodbus và thư viện hệ thống lấy từ SDK native. |
| Smoke tối ưu và ASan/UBSan | API đạt với các đơn vị liên quan build lại `-O2 -DNDEBUG`, liên kết dependency Debug đã pin. ASan/UBSan tập trung ở Web/session/parser, worker và adapter Manager đạt ca API và worker. |

Các kết quả ở bảng áp dụng cho LAB native đã pin, giữ nguyên giới hạn
500 ms ở Web và một owner cảnh báo trong Manager. Không gạch MX05
full-stack ở lượt này. Backlog lưu bền, database, board thật và OP01 giữ
theo phạm vi đã thống nhất.

Đã so checksum archive giữa VM và Windows, đối chiếu 44 tệp evidence và
60 đầu vào Windows sau chuẩn hóa LF. Đã dọn khoảng 4,94 GiB scratch và
profile Firefox trên VMware cùng hai tệp chuyển Windows. Cache gốc được
giữ. [Summary](../../build/evidence/mx05-cp3-20261210/summary.json) ·
[Archive](../../build/evidence/mx05-cp3-20261210/mx05-cp3-native.tar.gz) ·
[Biên nhận cleanup](../../build/evidence/mx05-cp3-20261210/cleanup.json).
