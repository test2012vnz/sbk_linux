# Control

Thuật toán thuần tính toán, constraint, arbitration và command policy với clock/input được cấp qua contract. Không gọi API HTTP, ghi database hoặc truy cập thiết bị trực tiếp. Runtime sở hữu việc nối evaluator với executor và transport.

CT01 cung cấp `<sbk_edge/control/site_power.hpp>`. Composition truyền binding, vai trò, canonical point, quy ước dấu và cửa sổ thời gian của các nguồn PCC/PV/PCS. `aggregate_site_power` trả subtotal từng vai trò và tải ước lượng khi các mẫu đầy đủ. `evaluate_export_shadow` trả lý do và đề xuất tổng công suất trong giới hạn. [Hợp đồng kỹ thuật CT01](../../docs/architecture/site-power-shadow.md).

CT02 cung cấp `<sbk_edge/control/command_arbitration.hpp>` để Runtime quản lý lease, priority, TTL và bàn giao lệnh theo binding thiết bị. [Hợp đồng kỹ thuật CT02](../../docs/architecture/command-arbitration.md).

CT03 thêm guard chống phát ngược có bước tăng theo mẫu PCC và Solar ceiling theo công suất nhánh thanh cái. [Hợp đồng kỹ thuật CT03](../../docs/architecture/export-limits-shadow.md).

CT04.1 thêm evaluator lịch TOU theo UTC và offset địa phương, với kết quả gắn revision và clock generation. [Hợp đồng lịch TOU](../../docs/architecture/tou-schedule.md).

CT04.2 dùng feedback hiện tại để phân bổ công suất BESS theo SOC, BMS và budget site. Guard riêng mỗi PCS kiểm bằng chứng 0 W trước khi mở chiều mới. [Hợp đồng điều phối BESS](../../docs/architecture/bess-dispatch.md).
