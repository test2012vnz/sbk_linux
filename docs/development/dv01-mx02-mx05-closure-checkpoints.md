# Checkpoint chốt DV01, MX02, MX05 và OP01

Ngày 10/12/2026. Phạm vi là nhóm ID vừa được chọn cho luồng dữ liệu Gateway Solar. OP01 có lộ trình để tiếp tục sau khi người dùng rà thiết kế bảng. DV06 và OP02 là các baseline dùng lại. Tài liệu này là kế hoạch nghiệm thu. Phạm vi sửa source hoặc fixture vẫn cần được duyệt theo AGENTS.md.

## Trạng thái và mốc đóng

| ID | Bằng chứng hoặc trạng thái hiện có | Đóng được khi |
| --- | --- | --- |
| DV01 · RS485 theo inventory | Native 3/3 cấu hình bus và QEMU 1/1 baseline. [CP1 adapter 60 Unit ID đạt native](dv01-rs485-60-inverter-lab-plan.md#kết-quả-cp1-native-trên-ubuntu-vmware). [CP2 LAB đạt native và QEMU 3/3 boot](dv01-rs485-60-cp2-plan.md#kết-quả-trên-ubuntu-vmware). | Đóng toàn DV01 sau nghiệm thu các gate RS485 trên board mục tiêu. |
| ~~MX02~~ · Thiết kế gói profile đọc | [CP3 đạt, đã đóng spike](mx02-read-profile-package-plan.md#biên-bản-chốt-cp3). Tương thích v1–v3 và hai ca rollback đạt native/ARM64 QEMU. | GAP02 P1 là phần triển khai sản phẩm, ước lượng 9–14 ngày công. |
| MX05 · Vòng đời cảnh báo | [CP3 LAB trong RAM đã đạt](mx05-cp3-ram-lab-plan.md#kết-quả-nghiệm-thu-trên-ubuntu-vmware), gồm API, Firefox và Clang 19 TSan trên bản ghép PL10 đã vá Trantor. | Toàn ID còn cổng nghiệm thu lưu bền và phục hồi theo phạm vi người dùng sẽ chốt. |
| OP01 · Lịch sử | Người dùng đang rà thiết kế bảng và quan hệ. | Sau khi chốt schema, có luồng ghi/đọc tích hợp, phục hồi, quota và benchmark theo tiêu chí roadmap. |
| DV06 · Tải fleet TCP | Đã gạch với bằng chứng native và ARM/QEMU cho các mức 60/100/200/300 TCP. | Dùng lại phương pháp đo khi tương ứng. Gate RTU 60 có bằng chứng riêng theo DV01. |
| OP02 · Journal và chẩn đoán | Đã gạch baseline backend, có native và ARM/QEMU. | Dùng regression OP02 ở những ranh giới MX05 chạm tới. Evidence vòng đời cảnh báo nâng cao thuộc MX05. |

## DV01 · RS485 theo inventory

| CP | Việc thực hiện | Điều kiện đạt và đầu ra |
| --- | --- | --- |
| CP0 · Kiểm đường hiện tại | Kiểm manifest binary/profile/lab, chạy lại `check` của DV01 nếu evidence liên quan không còn khớp. Đối chiếu polling schema, validator, Runtime và giới hạn doc/IPC. | Xác định đúng giới hạn 32 ở polling v1, đường RTU sẽ kiểm và hành vi timeout/quarantine. Có báo cáo đối chứng 1/2/3 bus theo phạm vi đang dùng. |
| CP1 · Adapter native | Thực hiện [lát 60 inverter PTY trên Ubuntu VMware](dv01-rs485-60-inverter-lab-plan.md). Dùng một bus và nhiều Unit ID, giữ profile và adapter hiện có. | 1/32/33/60 Unit ID có dữ liệu đúng từng thiết bị. Exception một ID cho phép đọc tiếp. Silent/late frame dẫn tới quarantine theo contract, rồi release và reopen đọc lại được. Có phân bố thời gian vòng quét, tuổi mẫu, kết quả từng ID và bộ nhớ từ các vòng đo. |
| CP2 · Manager → Runtime | [Đạt ngày 10/12/2026](dv01-rs485-60-cp2-plan.md#kết-quả-trên-ubuntu-vmware). Native và 3 boot ARM64 QEMU kiểm v1 và v2 LAB ở mức 33/60. | Runtime đọc đúng từng ID. Hai ca rollback đạt gồm last-good khi apply lỗi và cặp binary v1 cũ trên cùng đĩa. |
| CP3 · Chốt DV01 | Nghiệm thu driver RS485 và tài nguyên inventory trên board đã chọn. Đo parity, DE/RE, 1/2/3 bus theo profile mục tiêu, rút/cắm lại và phục hồi. Dùng topology tải đã thống nhất nếu công bố mức 60 thiết bị. | Có biên bản host/QEMU/board riêng, đúng BSP/hardware/profile, số liệu timing so với ngân sách đã thống nhất và không còn lỗi chặn trong các gate của DV01. |

CP1 dùng fixture DV01 và golden SG33CX. CP2 bổ sung polling v2 opt-in trong LAB và xác minh tương thích v1. Mốc board chờ phần cứng và phép thử được giao.

## MX02 · Thiết kế gói profile chỉ đọc

[Kế hoạch và kết quả CP0–CP2 trên Ubuntu VMware](mx02-read-profile-package-plan.md) lưu ma trận tương thích v1–v3 và hai ca rollback qua native và ARM64 QEMU.

| CP | Việc thực hiện | Điều kiện đạt và đầu ra |
| --- | --- | --- |
| CP0 · Contract gói | Đối chiếu loader hiện tại, schema Modbus v1–v3 và golden DV04. Chốt manifest, ID/phiên bản, tập function đọc, mapping register → điểm chuẩn, kiểu/scale/đơn vị, giới hạn tài nguyên và quy tắc đổi profile. | Có đặc tả có thể review, định nghĩa rõ PointId, quality và dữ liệu nguồn. Chốt đường tương thích với profile đang dùng và cách rollback về artifact đã kiểm. |
| CP1 · PoC decoder native | Dùng lại PM5300 và SG33CX cùng golden độc lập. Kiểm scale, word order, dấu, 0 hợp lệ, sentinel, thiếu block, cấu hình sai và giới hạn parser. Thử thay một định nghĩa mapping trên bản profile đề xuất. | Hai baseline đọc đúng giá trị/kênh. Thay mapping hợp lệ có kết quả theo oracle, profile hỏng hoặc yêu cầu chức năng ghi bị từ chối. Có log PoC và registry/profile artifact gắn hash. |
| CP2 · Thử vòng đời package LAB | Trong harness PoC, thực hiện validate → preview mapping → apply profile thử → đọc lại dữ liệu từ simulator → rollback về bản đã kiểm. Kiểm kích hoạt lỗi và restart bằng trạng thái fixture. | Profile lỗi không được chọn làm active, rollback đọc lại đúng mapping cũ. Phiên bản và hash được truy vết. Đủ căn cứ đánh giá cách nối Manager khi triển khai. |
| CP3 · Chốt MX02 | [Đạt ngày 10/12/2026](mx02-read-profile-package-plan.md#biên-bản-chốt-cp3). Rà contract, xác minh archive và đầu vào, đối chiếu serial và hai ca rollback. | Đã gạch MX02 ở phạm vi spike. Có report, artifact để tái chạy và ước lượng theo hạng mục GAP02 P1. |

Scope ứng viên cho PoC gồm `libs/profiles/`, schema/profile fixture và test chuyên biệt được duyệt. Gói production, UI nhập profile và việc mở rộng registry runtime cần scope triển khai riêng sau kết luận nghiên cứu.

## MX05 · Vòng đời cảnh báo

[Kế hoạch CP0–CP2](mx05-alarm-lifecycle-plan.md) · [CP2a Runtime → Manager trong bộ nhớ](mx05-cp2a-runtime-manager-plan.md) · [CP2b API/Web qua PL10](mx05-cp2b-pl10-web-plan.md) · [Kế hoạch CP3 LAB trong RAM](mx05-cp3-ram-lab-plan.md).

| CP | Việc thực hiện | Điều kiện đạt và đầu ra |
| --- | --- | --- |
| CP0 · Contract cảnh báo | Đã chốt lõi trong bộ nhớ, ngưỡng/delay, ID, ACK, rule revision, maintenance và ngữ nghĩa dữ liệu mất/hết tuổi. | Có bảng chuyển trạng thái, oracle và trần 16 rule. Chọn schema và hành vi phục hồi sau restart ở đợt lưu bền. |
| CP1 · Lõi native | Đạt 10/10 ca MX05 và 5/5 ca AlarmFilter OP02 trong bộ nhớ trên Ubuntu VMware. | Đúng biên và delay. ACK giữ actor đầu tiên, lần phát cũ bị từ chối. Burst 262.144 mẫu qua 16 rule đạt. |
| CP2 · Tích hợp | CP2a đạt native Ubuntu VMware cho Runtime và Manager. CP2b đạt API và Firefox qua PL10, kiểm quyền ACK và restart riêng Runtime, Manager, Web. | Kho SQLite giữ ID, actor và thời điểm ACK sau khi mở lại. Kho đầy trả HTTP 503 và giữ checkpoint cũ. |
| CP3 · Chốt LAB trong RAM | Đạt Ubuntu VMware trên snapshot ghép PL10 đã vá Trantor. API/Firefox, ACK pending, quota và Clang 19 TSan đạt. | Báo cáo và bằng chứng gắn với snapshot đã pin. |
| Đóng MX05 full-stack | Đã đạt trên Ubuntu VMware. Lưu bền schema 1 là opt-in. Profile cũ giữ hành vi hiện tại và API giữ nguyên. Hồi quy native MX05/OP02 đạt 25/25. Launcher production với EVN fixture giữ đúng ACK qua SIGTERM và SIGKILL. | [Biên nhận lưu bền và hồi quy](../../build/evidence/mx05-durable-web-vmware/final/receipt.md) · [Biên nhận launcher production](../../build/evidence/mx05-production-vmware/report.md). |

Lát native có thể chuẩn bị với `libs/observability/` và fixture riêng. Manager integration và `apps/manager/web/` thuộc lát CP2 khi scope tương ứng đã duyệt. Escalation và notification là lát P1 của GAP05. Nếu chọn suppression maintenance nâng cao, chốt scope theo GAP05 trước khi thêm.

## OP01 · Lịch sử, đang chờ rà schema

| CP | Việc thực hiện | Điều kiện đạt và đầu ra |
| --- | --- | --- |
| CP0 · Chốt mô hình | Người dùng rà quan hệ và chọn bộ bảng/kiểu lưu. Chốt khóa, cửa sổ, đếm điện năng, quality, cursor, quota/retention và compatibility của reader. Đối chiếu với kế hoạch OP01.1 hiện có. | Schema và mẫu đối chứng được đồng ý. Có rule ghi/đọc và budget kiểm thử. Tải đại diện lấy từ bài đo DV01 hoặc fixture có giả định ghi rõ. |
| CP1 · Writer/reader native | Kiểm số 0 hợp lệ, mẫu thiếu, đoạn bị reset, đổi nguồn, ghi lặp, UTC thiếu tin cậy, commit/reopen và đọc đồng thời với writer. Đo dung lượng DB/WAL/SHM và latency từ fixture. | Dữ liệu truy vấn khớp oracle. Phần thiếu đọc được đúng. Có số đo size/latency và kết quả phục hồi, đủ để chốt quota của phạm vi tích hợp. |
| CP2 · Luồng tích hợp | Runtime → Manager History → reader được quyền truy cập. Kiểm hết chỗ ext4, retention, IPC gián đoạn, kill/reboot, cursor paging và mở lại dữ liệu đã commit. Chạy native trước, ARM/QEMU theo build scope. | Có log fault/recovery, đọc đúng bản ghi đã commit, không tái tạo bản ghi đã dọn và không chặn vòng polling khi writer quá tải. |
| CP3 · Chốt OP01 | Chốt benchmark theo workload/policy đã chọn, quota và khôi phục. Kiểm reader/migration/rollback tương ứng nếu schema thay đổi giữa các cặp phần mềm. | Đủ tiêu chí storage, full disk, quota và reboot trong roadmap. Thiết bị/board/eMMC được nghiệm thu riêng khi công bố thông số target. |

OP01 dùng [kế hoạch history writer](op01-history-writer-plan.md) làm đầu vào và cập nhật theo quyết định schema. Trong thời gian rà schema, phần có thể chuẩn bị là dữ liệu đối chứng đầu vào và kịch bản tải độc lập. NB02 có gate riêng theo [thiết kế Delivery](../architecture/telemetry-record-schema-proposal.md#5-bảng-trong-delivery).

## Thứ tự và quản lý bằng chứng

1. DV01 đã đạt CP1 native và CP2 LAB. CP3 chờ nghiệm thu RS485 trên board mục tiêu.
2. MX02 đã đóng qua CP3. GAP02 P1 giữ phần tích hợp sản phẩm.
3. MX05 đã đóng phần mềm full-stack trên Ubuntu VMware. [Runtime Modbus TCP → EVN và HTTPS LAN](../../build/evidence/mx05-evn-arm64-vmware/report.md) đã kiểm ARM64. Nguồn dữ liệu, firmware và độ bền lưu trữ Horus theo mốc thiết bị riêng.
4. OP01 trở lại CP0 sau rà schema. Giữ kết quả live polling và profile để tái dùng fixture.

Mỗi checkpoint lưu source/commit hoặc hash, công cụ và môi trường, lệnh, số ca, evidence và phần đang mở. Chạy incremental native trước. Gom build và regression theo mốc, dùng lại kết quả khi đầu vào liên quan còn khớp. Vòng CP3 cho spike MX02 là review và tái lập PoC theo phạm vi spike. Với các story tích hợp, áp dụng full regression và sanitizer theo [quy tắc checkpoint](testing-checkpoints.md) ở mốc milestone, không lặp chỉ vì ghi thêm tài liệu. Sau khi lưu bằng chứng và hết process, dọn tệp tạm đã xác minh trên Windows/Ubuntu, giữ artifact đang dùng và cache incremental. Ghi trạng thái tại [SESSION.md](../../SESSION.md).

### Tài liệu đối chiếu

- [Roadmap DV01, DV06, OP01, OP02, MX02 và MX05](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md)
- [Transport và kết quả baseline DV01](dv01-rs485-transport-plan.md) · [Bài đo tải DV06](dv06-fleet-capacity-plan.md)
- [Profile DV04 và golden](dv04-device-profile-plan.md) · [Loader đọc Modbus](../../libs/profiles/README.md)
- [EventJournal và AlarmFilter OP02](../../libs/observability/README.md) · [Trạng thái PL10](pl10-https-pause.md)
