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

## PL03 — Ma trận baseline P0

Nhóm thiết bị ưu tiên cho G0 gồm công tơ PCC, inverter PV và PCS/BESS. Các
profile P0 dưới đây là bộ golden phần mềm của ba vai trò đó. Phiên bản
firmware và phần cứng vật lý được ghi từ bench ở bước HIL. Với PCS/BESS,
`eh12.emu` là profile đối chứng của simulator; dùng thiết bị hoặc peer có
register map tương ứng khi kết nối bench.

| Vai trò và profile | Nguồn Aster đã ghi nhận | Golden và quy ước giữ trên Linux | Ca HIL cần làm |
| --- | --- | --- | --- |
| PCC · Schneider PM5300, `schneider.pm5300` rev1/schema v1 | `schneider_pm5300.cpp` tại `e7dd23d1fc6d`, SHA-256 `905667fecdee5fafdf2e9bde8e33ade320d04d8a4aabcfbb43f238b03c2db62c`. [Đối chiếu DV04](dv04-device-profile-plan.md#kết-quả-pm5300-30112026). | RTU FC03, IEEE-754 MSW-first, W/Wh, dấu PCC, zero, NaN/Inf và block ngắn. Profile LF SHA-256 `c06cc706aec75a2f7880d238e36a6452080895d6e229a7e98ebbd9b3ee8ea5a9`. [Fixture](../../tests/fixtures/profiles/pm5300_golden.hpp). | Ghi model/firmware, Unit ID, CT/PT, chiều import/export. Đối chiếu số đọc khi nhập, phát và gần 0 với công tơ. Ngắt cáp để kiểm stale và phục hồi trên bus thật. |
| PV · Sungrow SG33CX, `sungrow.string-inverter` rev1/schema v2 | `sungrow_string_inverter.cpp` tại `e7dd23d1fc6d`, SHA-256 `80ceb46b461049193dd551ed4b990eea56fdace77b20534ca0ab78465ce10ec7`. [Đối chiếu DV04](dv04-device-profile-plan.md#kết-quả-sg33cx-và-chạy-cùng-pm5300-30112026). | RTU FC04, identity `0x2c00`, LSW-first, sentinel hai độ rộng, W/Wh và zero hợp lệ. Profile LF SHA-256 `102dedf5b875b605612b4b36342dc27b3c79e5adc95f71c5c40fc0f6d2f68641`. [Fixture](../../tests/fixtures/profiles/sg33cx_golden.hpp). | Ghi firmware và device code. So công suất/điện năng ngày/tổng với thiết bị; kiểm sai identity và timeout/reconnect. Đo DE/RE và turnaround riêng trên RS485. |
| PCS/BESS · `eh12.emu` rev1/schema v3 | `eh12_emu.cpp` tại `e7dd23d1fc6d`, SHA-256 `6d38f7c86df76f82f484aaeb3bbc77582d4351433e7be83ada7a50d90b969bea`. [Đối chiếu DV05](dv05-pcs-bess-plan.md). | TCP FC04, signed MSW-first, âm sạc/dương xả, SOC/SOH, giới hạn và block fault thiếu. Profile LF SHA-256 `e1f6c40b8dacfde013d08924b619b885bbd09a01d2b714e237ac512d806e1d61`. [Fixture](../../tests/fixtures/profiles/eh12_golden.hpp). | Chốt model/firmware/peer và register map trước khi mở bench. So SOC, W và dấu khi sạc/0/xả, giới hạn/fault, ngắt và phục hồi TCP. Ca ghi cần readback và bằng chứng effect tại mốc điều khiển. |

Đã tính lại hash theo LF cho ba profile. Cả ba khớp nội dung đã ghi ở
DV04/DV05. Đường dẫn Aster cũ hiện thiếu trong workspace. Baseline dùng
các revision/hash đã báo cáo, profile đã port và golden độc lập của repo.
SHA-256 byte thực của checkout Windows/VM được lưu theo snapshot build.

| Mapping northbound kế thừa | Bằng chứng và ca HIL |
| --- | --- |
| `solarbk.legacy-v1` Modbus TCP | Golden header, device slots, word order và vùng đọc/ghi theo baseline Aster. Trên bench đối chiếu master, Unit ID, boundary slot và scale/word order. [SolarBK NB03](nb03-solarbk-legacy-plan.md). |
| `evn.legacy-v1` và `evn.2026-v1` Modbus TCP | Hai map golden tách riêng. Trên bench đối chiếu master từng phiên bản, signed/unsigned, scale, dấu và đơn vị W/kW/% theo map. [EVN NB03](nb03-northbound-projection-plan.md). |
| EVN legacy và EVN 2026 IEC104 | Golden IOA/CA/type/QDS/thời gian và điều khiển kW/% theo phiên bản. Trên bench kiểm GI, thông báo tự phát, quyền và xác nhận đơn vị bằng master trước khi bật ghi. [IEC104 NB03](nb03-northbound-projection-plan.md#tiến-độ-iec1041). |

IEC 62056-21 và các profile công tơ bổ sung được theo dõi riêng theo lựa
chọn thiết bị công trình ở [ma trận southbound](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#64-ma-trận-protocol-southbound-cần-chốt).
Phần nghiệm thu trên bench giữ control thật ngoài phạm vi PL03. Các ca
HIL ghi serial/model/firmware, binding, profile hash, peer, số đo oracle
và đường dẫn log trong DV04/DV05/NB03 tương ứng.

Nghiệm thu PL03 ngày 11/12/2026. Native và QEMU ARM64 trên Ubuntu VMware
đều qua 61 ca trong các nhóm profile reader, gói Modbus, EVN projection,
EVN control, SolarBK legacy và IEC104 monitoring/control. Các map trên giữ
phiên bản riêng. Golden ARM64 dùng SDK R1 và rootfs đã pin, build riêng
với `-O2 -DNDEBUG` và warnings-as-errors. Lượt tối ưu kích thước mặc định
từng dừng ở cảnh báo GCC 12 trong `site_policy_owner.cpp` khi thử build
thêm target kiểm tra điều khiển. Preset bốn ứng dụng đã kiểm ở cấu hình
mặc định. [Hash golden](../../build/evidence/horus-r1-cp3-20261210-r1/pl03-golden-hashes.tsv) ·
[Bằng chứng CP3](../../build/evidence/horus-r1-cp3-20261210-r1/).
