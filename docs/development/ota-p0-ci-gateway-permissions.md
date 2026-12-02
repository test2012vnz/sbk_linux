# CI P0 — quyền truy cập fixture khi chạy dưới UID dịch vụ

[Run 46907407122](https://github.com/test2012vnz/sbk_linux/actions/runs/46907407122/job/143553262112)
của `5a8a3f4` build gateway thành công và đạt 17 ca polling. Hai bài test
`gateway-service-permissions-process` và `gateway-service-health-process` dừng
trước khi Manager sẵn sàng. Supervisor ghi `service_start_failed` và exit 126.
Bước time/update phía sau chưa chạy trong job đó.

## Kế hoạch kiểm tra và sửa

Tái hiện bằng cách đưa executable, hardware config và thư viện Modbus của fixture
vào một cây thư mục test chỉ root truy cập được. Root phải đọc được đầu vào khi
chuẩn bị, còn sau bước giảm quyền, Manager sẽ cần executable và dữ liệu trên
đường dẫn mà UID của nó có thể đi qua. Confirm bằng đúng hai bài test đang lỗi.

Nếu tái hiện được, sửa entrypoint native `tests/integration/gateway_boot_test.py`
và helper `tests/integration/gateway_permissions.py`. Stage binary và fixture
được chỉ định vào thư mục test ngắn hạn dưới `/tmp`, thuộc root và chỉ cho UID
dịch vụ đọc hoặc thực thi. Stage đúng `libmodbus.so.5` từ dependency path của
CTest khi cung cấp. Root tiếp tục sở hữu và cấp quyền cho vault/endpoint/store theo
contract. Entry point host của `gateway_image_boot.py` dùng chung staging nếu cần.
Kiểm tra source và staging dùng cùng byte. QEMU đi qua đường dẫn image riêng.
Thay đổi thuộc test harness nên không yêu cầu migration schema hoặc dữ liệu.

Chạy lại fixture có thư mục private, bốn bài test gateway permissions/health/time/
update và image startup native nếu ảnh hưởng. Kiểm trạng thái từng job CI còn
lại của `5a8a3f4` để gom sửa nếu có lỗi khác. Sau check local, commit/push bản sửa
CI và theo dõi đúng SHA. RL09 bắt đầu sau khi CI chốt.

## Lỗi biên dịch ở job Release

[Job Release](https://github.com/test2012vnz/sbk_linux/actions/runs/46907407122/job/143553262337)
dừng khi biên dịch `rauc_confirmation_scope_test.cpp`. GCC ở chế độ Release
`-O3 -DNDEBUG -Werror` báo lỗi vì fixture bỏ kết quả `write()` của pipe báo
tiến trình con đã sẵn sàng. Sửa fixture để kiểm byte báo sẵn sàng ở hai đầu và
chỉ thử lại `write()` khi bị ngắt bởi signal. Tiến trình con kết thúc nếu báo
sẵn sàng thất bại. Phạm vi chỉ gồm test, không thay contract, schema hoặc dữ liệu.
Biên dịch lại riêng translation unit với cờ Release của CI và chạy suite
`RaucConfirmationScope` trên host Linux.

## Kế hoạch sửa test ELF trong job ASan

[Job ASan](https://github.com/test2012vnz/sbk_linux/actions/runs/46907407122/job/143553262092)
build thành công và báo hai lỗi ở `ota-rauc-health-owner-contract` và
`ota-root-limited-reader-contract`. Cả hai dừng ở kiểm tra `MAX_ELF` (128 MiB)
khi test nạp toàn bộ ELF native đã strip. Binary host có sanitizer có thể lớn
hơn artifact dùng cho QEMU, kể cả sau khi strip.

Sửa `tests/integration/rauc_health_owner_contract_test.py` để so output của
`--reader-support` với note đọc từ hai ELF, trước và sau strip, bằng chính
parser `PT_NOTE` bounded. Dùng `measure` để tiếp tục kiểm SHA-256 của note với file trong
trần và kiểm từ chối nếu file host vượt trần. Giữ nguyên cap, parser/tool đo và
contract QEMU. Cả hai ca ASan tiếp tục thực thi CLI và so nội dung JSON. Chạy
hai ca trên cache Debug và ASan nếu có target. Dùng bản copy ELF test được mở
rộng bằng sparse tail để kiểm nhánh vượt trần khi artifact local nhỏ hơn GitHub.

## Kết quả kiểm tra trên WSL

- Hai fixture `gateway-service-permissions-process` và
  `gateway-service-health-process` tái hiện exit 126 khi executable, config và
  thư viện Modbus nằm trong cây đầu vào mode `0700`. Với staging, cả hai pass
  và cây đầu vào vẫn giữ mode `0700`. Log hosted gốc cho biết Manager không
  khởi động ở bước giảm quyền. Log đó không chỉ ra thư mục nguồn bị chặn.
- `ctest -L '^service_permissions$'` đạt 4/4 trong 115,43 s.
- Nhóm `gateway-time-service-process`, `gateway-ota-health-process`,
  `gateway-update-process` và `gateway-image-startup-process` đạt 4/4 trong
  280,58 s. Ca image startup đối chiếu hash executable gốc với byte đã stage.
- File test RAUC biên dịch riêng với `-O3 -DNDEBUG -D_FORTIFY_SOURCE=3` và cờ
  cảnh báo giữ nguyên. Target Debug build tăng dần và chạy **8/8**, gồm ca
  kiểm child readiness dưới UID dịch vụ.
- Hai ca test ELF đạt **2/2** trên Debug và **2/2** trên ASan/UBSan. Hai ELF
  ASan sau strip đều là 159.428.592 byte, vượt trần 134.217.728 byte. Ca Debug
  với sparse tail tới `MAX_ELF + 1` vẫn so CLI với ELF note và xác minh
  `measure` từ chối artifact.

Log tại `build/evidence/p0-ota-publication/`, các thư mục `gateway-private-red`,
`gateway-private-green`, `gateway-ci-local`, `release-fixture-local` và
`reader-fixture-local`.
Staging chạy ở entrypoint native. Lượt QEMU R9 trước đó vẫn là bằng chứng của
image đã đo ở checkpoint C3C2B.

## Lỗi timing của test áp lực Runtime IPC

[Run 46915434373](https://github.com/test2012vnz/sbk_linux/actions/runs/46915434373)
của `ba3ac5b` xác nhận Gateway, Debug, ASan/UBSan, TSan và IPsec LAB đạt.
Release biên dịch xong và chỉ trượt `IpcQuery.ThirtyTwoPendingContextsAndPrincipalAdmission`.
Test đã gửi đủ request nhưng `pending_peak` đo được 29/32. Lỗi tương tự với
25/32 đã được ghi ở [checkpoint PL06](../releases/pl06-github.md#checkpoint-sau-bản-sửa-trên-main).
Callback `diagnostics` chặn cùng thread đang nhận RPC. DEALER `send()` chỉ
xác nhận đã xếp hàng phía gửi. Việc chờ 30 ms rồi mở callback không xác nhận
ROUTER đã có đủ request để làm đầy hàng đợi ở lượt nhận kế tiếp.

Kế hoạch thay riêng ca test trong `tests/unit/ipc/query_test.cpp`. Dùng các
peer CURVE hiện có, giới hạn receive queue của reader và dừng đọc reply. Gửi
theo batch bounded, dựa trên metric do server publish để xác minh đạt 4 pending
với một principal và 32 với tám principal, có backpressure và trần byte.
Giới hạn thời gian test. Vẫn kiểm encoded credit được thu hồi khi stop.
Giữ nguyên QueryServer, IPC contract, deadline, schema và dependency. Chạy lại
ca áp lực nhiều lượt trên WSL và nhóm query liên quan theo checkpoint. Sau
kiểm tra local, push riêng bản sửa test và xác minh đúng commit trên CI.

Trên WSL, test giữ các socket đọc chậm ở HWM 1, gửi batch nonblocking và kiểm
pressure từ `QueryMetrics`. Khi chạy dưới UID thường, ca áp lực đạt **30/30**
lượt Debug và **30/30** với translation unit của fixture được biên dịch bằng
`-O3 -DNDEBUG -D_FORTIFY_SOURCE=3`, link thư viện Debug có sẵn. Nhóm Debug
`IpcQuery.*` đạt **26/26**. Lượt Debug lặp mất 90–122 ms mỗi ca. Log ở
`build/evidence/p0-ota-publication/ipc-pressure-local/`.
