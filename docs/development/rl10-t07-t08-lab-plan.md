# RL10 T07 và T08 trên Ubuntu VMware

Người dùng đã duyệt fixture LAB ngày 10/12/2026.

## Hiện trạng

Runner A/B hiện tại đã kiểm fallback sau ba lần slot B lỗi trước khi khởi động
dịch vụ. Fixture native có thể dùng `SIGSTOP` với Manager và Runtime thật để kiểm
health invalid trong lúc PID còn sống. Các ca này cần được nối với nhau trong
cùng một chuỗi boot A/B để nghiệm thu T07 service treo của RL10. Ca QEMU cũ đã
ghép Runtime treo với fallback dùng contract Root 500 ms của đợt U3D. Bằng chứng
đó không thay thế phép kiểm RL10 dùng deadline Root 1.000 ms.

T08 đã có bằng chứng QEMU cho ca mất WAN ở boot thử. Ảnh B1 dùng cho bằng chứng
này chưa có fixture A/B để ngắt riêng VPN, đầu nhận Cloud LAB và thiết bị
Modbus. Runtime và Connector dùng chất lượng PCC (`active_out_kw`) làm điều kiện
local health. Khi mất chính nguồn PCC bắt buộc, trạng thái trial phải bị chặn.
Ca mất thiết bị ngoài cần fixture riêng cho thiết bị không cung cấp PCC để kiểm
ảnh hưởng của đúng một phụ thuộc mà vẫn giữ đủ dữ liệu bắt buộc.

## Phạm vi đề nghị

| Ca | File và fixture dự kiến | Kết quả phải quan sát |
|---|---|---|
| **T07** | `tools/qemu/run-rl09-cow-lab.py`, `tools/qemu/run-ota-signed-install-lab.py`, `tests/integration/gateway_cow_rl09.py`, `tests/integration/gateway_cow_health.py` và module guest mới `tests/integration/gateway_ota_trial_faults.py`. Tiếp tục dùng fixture `gateway_health.py` ở native. | Từ bản fork đã xác minh, boot B thật và cho Runtime thật chạy đến mốc nhận diện PID trước khi gửi `SIGSTOP` trong guest. Tại thời điểm fault, vẫn chưa mở quyền xác nhận. Quan sát PID dừng, health unavailable và candidate bị thu hồi hoặc giữ false. Giữ fault cho tới khi thu đủ bằng chứng và dừng sạch. Dùng counter có sẵn, do bootloader giảm, để kiểm các lượt lỗi B và trở về A; kiểm fresh Root receipt nếu A khỏe. |
| **T08** | Các runner và module guest ở trên, `tools/qemu/rl10_ota_fault.py`, `tests/integration/gateway_boot_test.py` và `tools/qemu/rl10_ota_reporting_lab.py` nếu cần dùng đầu nhận T15. Tận dụng tooling VP02 cho đối chứng tunnel/peer. | Giữ kết quả WAN đã lưu nếu provenance còn phù hợp. Fork độc lập cùng ảnh ký cho từng ca VPN, Cloud và thiết bị. Xác nhận phụ thuộc hoạt động ở đối chứng rồi ngắt riêng nó trước xác nhận B. VPN cần quan sát tunnel down trong khi WAN và LAN local còn hoạt động. Cloud cần tắt riêng receiver LAB và quan sát gửi thất bại trong khi mạng vẫn hoạt động. Modbus cần dừng riêng peer phụ, đọc quality không GOOD của điểm thuộc peer đó và giữ PCC bắt buộc hợp lệ. B phải xác nhận qua Root khi local health đủ. |
| **Hồi quy** | `tests/unit/update/rl09_cow_runner_test.py` và test native mới `tests/unit/update/rl10_trial_faults_test.py` nếu cần kiểm logic của fixture. | Từ chối mode không hợp lệ, PID sai, phụ thuộc chưa từng sẵn sàng và báo cáo fault thiếu dấu hiệu độc lập. Kiểm lần lượt trường hợp mất peer Modbus tùy chọn và mất PCC bắt buộc. Thiếu PCC phải chặn trial, không công bố giá trị GOOD giả. |

Giới hạn fault ở tiến trình do fixture tạo trong guest hoặc endpoint LAB cách
ly. Runner phải xác minh chính xác boot, slot, job, PID và mốc bắt đầu fault.
Nếu provenance hoặc profile không có tunnel hay peer phù hợp, ca đó giữ trạng
thái chưa kiểm. Cần xác minh gói, driver và kernel capability của VPN trước khi
chạy. Nếu phải thêm vào ảnh, đo closure và ký lại ảnh LAB trước CP2. Nếu cần
thay hành vi sản phẩm ngoài phạm vi fixture, trình kế hoạch riêng.

Fixture mặc định tắt với các runner hiện có. Không thay code sản phẩm, wire,
schema, NOR layout hoặc migration. Root deadline 1.000 ms và mọi kiểm tra trước
khi ghi NOR giữ nguyên. Fault không có quyền ghi NOR, sửa journal, cấp lại counter
hay kích hoạt rollback bằng tay. Backend phát hành, board và lỗi driver theo
board để sau.

## Checkpoint

1. CP1 chạy native ca tiến trình thực và hồi quy fixture, ghi SHA của source,
   helper và profile. Đối chiếu source native/ARM64 nếu cần build hay ký lại.
2. CP2 chạy QEMU T07 trước, mỗi lần một guest, dùng bản fork của snapshot đã
   dừng. Đọc NOR sau mỗi lượt B: chỉ counter thay đổi, không có intent/receipt
   hoặc grant xác nhận cho boot lỗi. Khi A được chọn, đối chiếu exact Root
   receipt, job/boot/slot, digest hai raw slot và vùng NOR bảo vệ.
3. CP2 chạy T08 từng phụ thuộc trên nhánh riêng. Đối chiếu tín hiệu fault và
   health local với đúng boot nhận receipt. Đọc offline để kiểm deadline,
   dispatch một lần, hai raw slot và SHA NOR tail. Ca PCC bắt buộc phải từ chối
   xác nhận và giữ trạng thái được bảo vệ.
4. Lưu log, report, provenance và SHA archive vào evidence dự án, cập nhật
   [ma trận](rl10-ota-transfer-interruption-plan.md) và
   [SESSION](../../SESSION.md). Khi tiến trình đã dừng và đã kiểm archive,
   dọn scratch của checkpoint và giữ snapshot, bộ ảnh ký cùng cache còn dùng.

## Thực hiện

T07 dùng `--rl10-runtime-stall` cùng `--fallback-probe` trên một fork của
snapshot B1 đã xác nhận và cold reopen. Tại mỗi boot B, supervisor chạy đúng
Runtime của ảnh ký và xuất health đủ điều kiện. Fixture xác minh Runtime là
con của supervisor rồi dùng pidfd gửi `SIGSTOP`. Khi PID vẫn sống và kernel
báo trạng thái dừng, health phải chuyển `unavailable` và `trial_candidate`
phải false. Fixture thu bằng chứng trước khi gửi `SIGCONT` để dừng sạch,
không mở tiến trình Root health ở lượt B. Boot A đi theo đường xác nhận
fallback hiện có. Reader host đối chiếu cả vùng NOR bảo vệ qua bốn boot.

Ca Cloud có một receiver HTTPS LAB và một endpoint TLS riêng làm đối chứng
WAN. Guest gửi đúng thông báo `installed` có receipt trước khi bắt đầu health.
Receiver T15 chủ động bỏ ACK đầu sau khi commit. Guest gửi lại cùng event
một lần để nhận ACK rồi host mới dừng riêng receiver. TLS tới endpoint đối
chứng vẫn hoạt động khi lần gửi sau thất bại. Root chỉ bắt đầu kiểm health
sau khi đã quan sát outage. Các ca T15 mặc định giữ cơ chế cũ.

Native Modbus dùng peer PCS tùy chọn của `gateway_boot_test.py`. Phép thử
`--optional-field-offline` dừng đúng tiến trình mô phỏng TCP do fixture mở,
sau đó đọc IEC104 để kiểm quality của `production_kw` và công suất PCC tại chỗ. Ca native
không phát lệnh Root hay khởi động A/B. Profile B1 đang dùng cho CP2 chỉ
khai báo nguồn PCC trong polling factory. Ca QEMU cần seed profile có PCS
tùy chọn qua Manager trước OTA và giữ cùng profile tới lúc xác nhận.

## Bộ ảnh ký cho VPN và Modbus

Người dùng duyệt bổ sung IPsec và peer PCS vào bộ ảnh ARM64 LAB. Runner opt-in
đóng gói `iproute2` ARM64 cùng closure ELF và module `veth`, `xfrm_user`,
`xfrm_algo`, `esp4` từ bộ kernel đã khóa. Manifest trong ảnh ghi SHA của
tool, thư viện, module và profile. Release bundle ký toàn ảnh rootfs. Profile
polling giống nhau ở A0 và B1. Manager khởi tạo polling store ngay ở factory boot.
Ứng dụng Runtime đọc cấu hình này qua IPC như đường bình thường.

Ca IPsec dùng ESP transport với Security Association tĩnh và khóa ngẫu nhiên
chỉ tồn tại trong LAB. Hai đầu truyền thật qua veth. Trước fault, bộ đếm ESP
cả hai chiều phải tăng. Fixture gỡ hai SA phía peer và giữ policy bắt buộc
ESP. Đường đã bảo vệ phải mất kết nối, đường đối chứng trên veth và WAN guest
vẫn hoạt động. Fixture giữ trạng thái này xuyên qua xác nhận B. Phạm vi phép
thử là data plane của Linux XFRM và OTA local health. IKE/strongSwan theo
profile phát hành vẫn thuộc mốc IPsec tích hợp riêng.

Ca PCS kiểm IEC104 khi peer còn hoạt động, dừng đúng tiến trình mô phỏng,
kiểm quality `0x80`, rồi khởi động lại composition trên cùng boot với peer
vẫn tắt. Lượt khởi động lại dùng cùng deployment đã cấp để khóa catalog chỉ
được tạo một lần. Khi tiến trình health Root đã trả receipt, hook inspect đọc lại IEC104
từ các service đang sống. PCC phải là 2,5 kW và quality `0x00`. Hai ca nhận
cùng parent dừng sau signed install và activation. Host đối chiếu boot,
job, slot, profile, deadline Root 1.000 ms và một lần effect với receipt,
last-good, raw A/B và vùng NOR bảo vệ đọc từ ảnh sau khi QEMU dừng.
