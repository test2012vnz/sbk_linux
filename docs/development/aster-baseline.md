# Baseline Aster ESP32 cho G0.1

Ngày khảo sát: 23/11/2026. Repository tham chiếu: `D:\Project\codex_aster_v2`, chỉ đọc.

Revision HEAD: `4d4b3d4b53491dc4832737ed5e28c90ff2938316`.

Working tree tham chiếu đang có thay đổi ở `log.txt` và các PDF EVN trong `docs/reference/vendor/evn/`. Không sửa, stage hoặc reset chúng. Bảng hash dưới xác định đúng nội dung file đã đọc; đây không phải snapshot/archive toàn bộ repository hoặc chứng nhận tất cả file đều trùng HEAD.

## Contract cần bảo toàn khi port

| Thành phần | Điều đã xác nhận | Trạng thái trên Linux G0.1 |
| --- | --- | --- |
| Point catalog | `point_catalog.def` là nguồn từ vựng point; ID/group/field, đơn vị, dấu và ý nghĩa không đổi âm thầm | Chưa port catalog hoặc decoder; domain mới chỉ có inventory/diagnostic |
| Ownership | DeviceManager sở hữu transport; profile probe/decode/encode không tự tạo task/socket; consumer dùng snapshot/request có giới hạn | G0.1 chưa mở transport, chưa có polling/control |
| Config | ConfigService là owner persistent; validate và commit trước publish revision; lỗi không ghi default đè dữ liệu | G0.1 chỉ hardware loader/validator, chưa có SQLite/config transaction |
| Command lifecycle | Desired, protocol ACK, register readback và physical effect là các mức khác nhau | Giữ yêu cầu trong thiết kế, chưa tạo executor |
| Grid/storage sign | Wire EVN dương cho phép phát, âm yêu cầu nhập; canonical grid meter có quy ước ngược; storage dương xả về AC, âm sạc | Chưa triển khai conversion/control; phải dùng golden trước khi port |
| Northbound profiles | SolarBK legacy, EVN legacy và EVN 2026 tách registry/version | Chưa triển khai adapter Linux |
| IEC104 | Legacy IOA 12 là %, 13 là kW; EVN 2026 IOA 12 là kW, 13 là %; archive/replay có policy riêng | Chưa tích hợp lib60870-C hoặc chạy master/HIL |
| Modbus | Source ghi rõ PDU zero-based, window/word order và stable device ID; register header/control không được suy từ giới hạn fleet Linux | Chưa tích hợp libmodbus hoặc port register map |

Không kế thừa tùy chọn ép quality GOOD hoặc các điều kiện test của ESP32 làm mặc định production Linux. Những contract trên được đọc từ tài liệu/source dưới đây; chưa chạy lại host test của ESP32 trong đợt này.

## Hash nội dung tham chiếu

SHA-256 của file đã đọc trong working tree:

| File tương đối trong repo ESP32 | SHA-256 |
| --- | --- |
| `components/edge_monitor/include/sbk_edge/monitor/point_catalog.def` | `0e92933e575d7826c8f637a8a02d61e065432a1be0d83ebe211c4d5f92a6690f` |
| `docs/components/edge_control_contract/README.md` | `b9549991bf73e2322674a261ee9f0e9d07831efbdb4b1883fd8df490e69c2f4b` |
| `docs/components/edge_config/README.md` | `452a6e8e577b1c7fa3c4a2367bd3c2b6c463b5f0d065fc162ac10f308f07a1a0` |
| `docs/components/edge_iec104/README.md` | `62daf3d378cb71db086dad6c5ec137a853b45f004da19eecfed04b4a6fecd4f2` |
| `docs/components/edge_modbus_server/README.md` | `3c5149d05910fdee240883f1b108a8872d133daa5f38178ae52f415809762eea` |
| `docs/architecture/README.md` | `9026c8752f6f9f9e06300c0368444e7134b108d39c0a94b4c3a086657214643d` |

## Phần còn lại

Trước từng đợt port protocol/control, đọc implementation/test tương ứng, đóng golden vector theo model/profile/firmware và chọn mẫu HIL. G0.1 không được coi là hoàn tất PL03 hoặc toàn bộ baseline/golden của Aster. Không liên kết source/build Linux trực tiếp với đường dẫn repository ESP32 trên máy phát triển.
