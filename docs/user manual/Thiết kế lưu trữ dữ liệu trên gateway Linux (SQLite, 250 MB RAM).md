# Thiết kế lưu trữ dữ liệu trên gateway Linux (SQLite, 250 MB RAM)

Dec 13, 2026 · @Nam

## Tóm tắt và ràng buộc

Gateway lưu dữ liệu bằng **SQLite 3 ở chế độ WAL, chia thành 4 nhóm file, mỗi nhóm một service ghi duy nhất**. Tổng RAM SQLite dùng không quá 16 MB, ghi eMMC theo lô mỗi phút. Thiết kế này cho dữ liệu trên gateway; database phía server có tài liệu riêng.

| Ràng buộc | Giá trị | Ảnh hưởng tới thiết kế |
| --- | --- | --- |
| RAM toàn board | 250 MB, phải còn ≥ 25% trống khi chạy tải nghiệm thu | Không dùng database server; SQLite nằm trong process, cache giới hạn cứng |
| Lưu trữ | eMMC 8 GB, phân vùng data riêng, có thể mất điện đột ngột | Ghi theo lô, tránh VACUUM, xóa dữ liệu cũ bằng cách xóa nguyên file |
| Quy mô | Tối đa 60 thiết bị (giới hạn hiện tại của sản phẩm) | Số series tối đa vài nghìn, giữ bảng tra trong RAM được |
| Quyền sở hữu | Manager sở hữu history/event/audit; Connector sở hữu outbox | Mỗi file database chỉ một writer; service khác đọc qua API/IPC |
| Cấu hình | File JSON có generation, không lưu bản gốc trong SQLite | SQLite chỉ giữ bản chiếu audit (revision, diff đã loại secret) |
| Điều khiển | Runtime không chờ history | Writer chạy ngoài vòng điều khiển; database lỗi không chặn điều khiển |
| Phiên bản SQLite | ≥ 3.51.3 hoặc bản có vá lỗi WAL-reset | Không dùng mặc định thư viện cũ của BSP |

Các quyết định chính:

1. **Bốn nhóm file:** `history` (số đo và tổng hợp), `journal` (sự kiện, cảnh báo, audit, nhật ký lệnh), `outbox` (gói MQTT chờ gửi), `iec104` (archive EVN). Mỗi nhóm có quota, retention và chế độ đồng bộ riêng, nên history đầy không làm mất outbox hay audit.
2. **Mẫu thô lưu một file mỗi ngày.** Hết hạn thì xóa nguyên file: nhanh, không phân mảnh, không cần VACUUM.
3. **Tổng hợp tính ngay trong RAM khi lấy mẫu**, ghi xuống khi đóng bucket 5 phút. Không quét lại dữ liệu thô để tính.
4. **Dữ liệu theo PointId chuẩn của Runtime**, không theo UUID/field của gói MQTT. UUID chỉ là adapter giao thức (theo `AGENTS.md` mục 6). Catalog, profile và bản đồ giao thức có phiên bản riêng, nên thêm loại thiết bị không cần migration database.
5. **Chỉ lưu khi đồng hồ hợp lệ.** Trước khi có giờ hợp lệ, history không ghi; journal vẫn ghi với cờ `clock_valid = 0` và thời gian monotonic.
6. **SQLite lỗi không làm dừng gateway.** File hỏng được cách ly và tạo file mới; sự cố được ghi vào journal và báo lên server.

## Kiến trúc: dịch vụ nào ghi file nào

*Diagram: Mỗi file SQLite có đúng một dịch vụ ghi, Runtime không mở file nào (quyền ghi · 3 dịch vụ, 5 nhóm file)*

+ Dịch vụ ghi · File trong /data/sbk
+ sbk-edge-runtime · Poll, control · Snapshot trong RAM · Không mở SQLite
+ sbk-edge-manager · Writer duy nhất · của 4 file bên phải · Cổng đọc cho Web/API
+ sbk-edge-connector · Writer duy nhất outbox · Xoá gói khi có PUBACK
+ history/history.db · series, agg\_5m, agg\_1h, energy\_daily
+ history/raw/YYYYMMDD.db · sample theo ngày UTC, xoá cả file
+ journal/journal.db · event, alarm, audit, command\_log
+ iec104/iec104.db · evn\_sample, evn\_cursor, giữ 10 ngày
+ outbox/outbox.db · Gói MQTT chưa có PUBACK, giữ 30 ngày
+ sbk-edge-runtime → sbk-edge-manager
+ sbk-edge-runtime → sbk-edge-connector: IPC
+ sbk-edge-connector → outbox/outbox.db
+ sbk-edge-manager → history/history.db, history/raw/YYYYMMDD.db, journal/journal.db, iec104/iec104.db

Runtime chỉ giữ snapshot trong RAM và gửi mẫu, sự kiện qua IPC (ZeroMQ + Protobuf); nó không bao giờ chờ đĩa. Manager là writer duy nhất của history, raw, journal và iec104, đồng thời là cổng đọc cho Web/API. Connector là writer duy nhất của outbox vì chỉ nó biết khi nào có PUBACK.

- Mỗi file có đúng một connection ghi, trong một thread riêng của dịch vụ sở hữu. Không dịch vụ nào mở file của dịch vụ khác, kể cả để đọc.
- Cấu hình vẫn là file JSON generation do Manager sở hữu, không nằm trong SQLite.
- Tách file theo vòng đời dữ liệu: raw xoá theo ngày, aggregate giữ lâu, journal theo sự kiện, outbox xoá khi gửi xong. Một file hỏng chỉ mất nhóm đó.

## Catalog PointId, profile thiết bị và bản đồ MQTT

Dữ liệu đi qua bốn lớp, mỗi lớp có chủ sở hữu và phiên bản riêng. Thêm loại thiết bị, thêm field hay đổi định dạng MQTT chỉ sửa file catalog/profile/bản đồ trong firmware, **không đổi schema SQLite và không cần migration**.

| Lớp | Trả lời câu hỏi | Nằm ở đâu | Ai sửa | Phiên bản |
| --- | --- | --- | --- | --- |
| Catalog | Đại lượng này là gì: khoá, đơn vị, dấu, kiểu, lớp lưu mặc định | `catalog/points.json`, chỉ đọc trong firmware | Nhóm firmware, review như API | `catalog_version`, chỉ tăng khi thêm điểm |
| Profile thiết bị | Loại thiết bị X: thanh ghi nào ra PointId nào, instance nào, scale và dấu ra sao | `profiles/<profile_id>.json` | Người viết driver thiết bị | `profile_id@rev`, ghi vào `device_ref` |
| Bản đồ giao thức | PointId + instance ra field nào của gói MQTT (`uuid_804.PcsList[].A1`), IOA nào của IEC104 | `maps/mqtt/uuid_<n>.json`, `maps/iec104/...` | Nhóm firmware + server | `schema` theo từng UUID |
| Series | Đại lượng P của thiết bị `inv01`, MPPT 2 | `history.db`, bảng `series` | Manager tự tạo khi gặp lần đầu | Không cần; gỡ thì đặt `retired_utc` |
| Override trạm | Trạm này lưu điểm nào dày hơn hoặc thưa hơn | Cấu hình JSON generation của Manager | Kỹ thuật viên qua Web | Generation cấu hình |

File `sunspec_api_format_solarbk.xlsx` hiện tại là **bản đồ MQTT**, không phải catalog. Runtime chuẩn hoá giá trị về PointId ngay khi đọc thiết bị; history, journal và Web chỉ thấy PointId. Connector dùng bản đồ MQTT để dựng gói, adapter IEC104 dùng bản đồ IEC104.

### Đánh số PointId

PointId là số nguyên 32 bit, chia khoảng theo miền đại lượng, mỗi miền chừa chỗ trống.

| Khoảng | Miền | Ví dụ |
| --- | --- | --- |
| 1–999 | Cấp trạm, gateway tự tính | P tại PCC, tổng P PV, tổng P BESS, SOC trạm |
| 1000–1999 | Phía AC | P, Q, S, PF, f, U/I từng pha |
| 2000–2999 | Phía DC/PV | DC tổng của inverter, MPPT, string |
| 3000–3999 | Pin/BESS | P, U, I, SOC, SoH, công suất sạc/xả khả dụng |
| 4000–4999 | Bộ đếm năng lượng | PV phát, nhập/xuất lưới, sạc/xả, tải |
| 5000–5999 | Môi trường, nhiệt độ | Bức xạ, nhiệt độ module, tủ, tản nhiệt |
| 6000–6999 | Điều khiển | Giới hạn P, setpoint yêu cầu, setpoint đọc lại, giới hạn Q |
| 7000–7999 | Trạng thái, word sự kiện (chỉ vào journal) | Operating state, `St`, `Evt`, `EvtVnd` |
| 8000–8999 | Định mức, ít đổi | P định mức, dung lượng pin định mức |
| 100000 trở lên | Riêng của hãng, mỗi profile một khối 1.000 số | Field vendor chưa chuẩn hoá |

Quy tắc:

1. **Một PointId là một đại lượng với một đơn vị và một quy ước dấu.** Không dùng lại số, không đổi nghĩa. Cần đổi thì cấp số mới và đánh dấu số cũ `deprecated`.
2. **Cùng đại lượng dùng chung PointId**, dù đến từ UUID nào: P AC của 103.A11, 203.W, 803.A2, 804.A1 đều là `AC_P`.
3. **`instance` chỉ mô tả phần tử lặp của thiết bị** (MPPT, string, PCS, rack pin). Pha A/B/C là PointId riêng, vì một PCS vừa có instance vừa có ba pha.
4. **Field hãng chưa chuẩn hoá** lấy số trong khối riêng của profile. Khi có loại thiết bị thứ hai cần cùng đại lượng thì cấp PointId chuẩn và chuyển cả hai profile sang.

### Quy ước đơn vị và dấu

Profile đổi scale và dấu khi đọc; database và Web chỉ thấy giá trị đã chuẩn hoá.

| Đại lượng | Đơn vị lưu | Quy ước |
| --- | --- | --- |
| Công suất tác dụng thiết bị | W | Dương = thiết bị đẩy công suất ra thanh cái AC (inverter phát, BESS xả) |
| Công suất tại PCC | W | Dương = nhập từ lưới |
| Công suất, dòng pin phía DC | W, A | Dương = xả, âm = sạc (giống 803.A7, 803.A11) |
| Công suất phản kháng | var | Theo dấu thiết bị báo, profile chuẩn hoá về một quy ước (cần xác nhận) |
| Hệ số công suất | Tỉ số −1..1 | Không lưu %, 103.A15 chia 100 |
| Năng lượng | Wh, bộ đếm tăng dần | Nhập/xuất, sạc/xả là hai PointId riêng, không dùng bộ đếm có dấu |
| Nhiệt độ | °C | Thiết bị báo °F thì profile đổi |
| SOC, SoH | % (0–100) | — |
| Tần số, bức xạ | Hz, W/m² | — |

### Catalog lõi v1

Catalog lõi gồm khoảng 60 PointId, đủ phủ các UUID 103, 123, 160, 203/210, 306, 401/403, 801–805. Lớp lưu và `trend` dưới đây là mặc định; profile hoặc cấu hình trạm được ghi đè (ví dụ EH12 nâng `AC_P`, `BAT_SOC` của EMU lên `site_fast`). Số PointId là bản nháp, cần chốt trước khi phát hành firmware đầu tiên.

| PointId | Khoá | Đơn vị | Kiểu | Lớp | trend | agg | Nguồn trong file SunSpec SolarBK |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | `SITE_P_PCC` | W | number | site\_fast | 1 | avg | Meter PCC (203.W), dấu theo quy ước PCC |
| 2 | `SITE_P_PV` | W | number | site\_fast | 1 | avg | Tổng `AC_P` các inverter PV |
| 3 | `SITE_P_BESS` | W | number | site\_fast | 1 | avg | Tổng `AC_P` các BESS (803.A2) |
| 4 | `SITE_SOC` | % | number | site\_fast | 1 | last | SOC theo dung lượng các BESS |
| 1001 | `AC_P` | W | number | normal | 1 | avg | 103.A11, 203.W, 210.W, 803.A2, 804.A1 |
| 1002 | `AC_Q` | var | number | normal | 1 | avg | 103.A14, 203.VAR, 803.A3, 804.A2 |
| 1003 | `AC_S` | VA | number | slow | 0 | avg | 103.A13, 203.VA, 803.A4, 804.A20 |
| 1004 | `AC_PF` | — | number | slow | 0 | avg | 103.A15 (÷100), 203.PF, 803.A5, 804.A9 |
| 1005 | `AC_F` | Hz | number | normal | 0 | avg | 103.A12, 203.Freq, 803.A6, 804.A3 |
| 1010 | `AC_I` | A | number | normal | 0 | avg | 103.A1, 203.A |
| 1011–1013 | `AC_I_A/B/C` | A | number | slow | 0 | avg | 103.A2–A4, 203.AphA–C, 804.A13–A15 |
| 1021–1023 | `AC_U_AN/BN/CN` | V | number | normal | 0 | avg | 103.A8–A10, 203.VphA–C |
| 1024–1026 | `AC_U_AB/BC/CA` | V | number | slow | 0 | avg | 103.A5–A7, 203.VphAB–CA, 804.A10–A12 |
| 1031–1033 | `AC_P_A/B/C` | W | number | slow | 0 | avg | 203.WphA–C |
| 2001 | `DC_P` | W | number | normal | 1 | avg | 103.A20 |
| 2002 | `DC_U` | V | number | normal | 0 | avg | 103.A19 |
| 2003 | `DC_I` | A | number | normal | 0 | avg | 103.A18 |
| 2011 | `MPPT_P` | W | number | normal | 1 | avg | 160.A3, instance = ID |
| 2012 | `MPPT_U` | V | number | normal | 0 | avg | 160.A2 |
| 2013 | `MPPT_I` | A | number | normal | 0 | avg | 160.A1 |
| 2021 | `STR_I` | A | number | slow | 0 | avg | 401/403 StringList.InDCA, instance = ID |
| 2022 | `STR_U` | V | number | slow | 0 | avg | 401/403 StringList.InDCV |
| 3001 | `BAT_P` | W | number | normal | 1 | avg | 803.A7, 804.A6, 802.A17 − A14 |
| 3002 | `BAT_U` | V | number | normal | 1 | avg | 802.A11, 803.A10, 804.A4 |
| 3003 | `BAT_I` | A | number | normal | 1 | avg | 802.A10 (đổi dấu nếu cần), 803.A11, 804.A5 |
| 3004 | `BAT_SOC` | % | number | normal | 1 | last | 802.A12, 803.A8 |
| 3005 | `BAT_SOH` | % | number | slow | 0 | last | 803.A9 |
| 3006 | `BAT_P_CHG_AVAIL` | W | number | normal | 0 | avg | 803.A12, 804.A7 |
| 3007 | `BAT_P_DIS_AVAIL` | W | number | normal | 0 | avg | 803.A13, 804.A8 |
| 3008 | `BAT_T` | °C | number | slow | 1 | avg | 802.A13 |
| 4001 | `E_PV_TOTAL` | Wh | counter | slow | 0 | counter | 103.A17, 801.A8 → `energy_daily` kind 1 |
| 4002 | `E_GRID_IMP_TOTAL` | Wh | counter | slow | 0 | counter | 203/210.TotWhImp, 801.A10 → kind 2 |
| 4003 | `E_GRID_EXP_TOTAL` | Wh | counter | slow | 0 | counter | 203/210.TotWhExp, 801.A9 → kind 3 |
| 4004 | `E_BAT_CHG_TOTAL` | Wh | counter | slow | 0 | counter | 802.A16, 803.A16, 804.A17 → kind 4 |
| 4005 | `E_BAT_DIS_TOTAL` | Wh | counter | slow | 0 | counter | 802.A19, 803.A17, 804.A18 → kind 5 |
| 4006 | `E_LOAD_TOTAL` | Wh | counter | slow | 0 | counter | 801.A11 → kind 6 |
| 4101–4106 | `E_*_TODAY` | Wh | number | none | 0 | last | 103.A16, 801.A4–A7, 802.A15/A18, 803.A14/A15, 804.A27/A28; chỉ dùng cho `energy_daily source = 1` |
| 5001 | `T_CABINET` | °C | number | slow | 0 | avg | 103.A21 |
| 5002 | `T_HEATSINK` | °C | number | slow | 1 | avg | 103.A22 |
| 5003 | `T_AMBIENT` | °C | number | slow | 1 | avg | 804.A16 |
| 5101 | `IRR_GHI` | W/m² | number | normal | 1 | avg | 306.A1 |
| 5102 | `T_MODULE` | °C | number | slow | 1 | avg | 306.A4 |
| 6001 | `P_LIMIT_PCT_RB` | % | number | normal | 0 | last | 123.A5 |
| 6002 | `P_LIMIT_W_RB` | W | number | normal | 0 | last | 123.A4 |
| 6003 | `P_SETPOINT_REQ` | W | number | normal | 0 | last | 805.run.req\_w |
| 6004 | `P_SETPOINT_RB` | W | number | normal | 0 | last | 805.run.read\_w |
| 6005 | `P_AUTO_TARGET` | W | number | normal | 0 | last | 805.run.auto\_w |
| 6101–6106 | `PCS_LIM_*` | W, var | number | slow | 0 | last | 804.A21–A26 |
| 7001 | `DEV_STATE` | — | enum | none | — | — | 103.A25, 803.A1 → `state_change` |
| 7002 | `SHUTDOWN_CODE` | — | enum | none | — | — | 804.A29 → `state_change` |
| 7010 | `STATUS_WORDS` | — | words | none | — | — | 203.St, 803.St, 804.St → `state_change` + alarm map |
| 7011 | `EVENT_WORDS` | — | words | none | — | — | 103.A27, 160.Evt, 203.Evt, 803.Evt, 804.Evt |
| 7012 | `VENDOR_EVENT_WORDS` | — | words | none | — | — | 103.A28–A32, 401/403.EvtVnd |
| 8001 | `P_RATED` | W | number | slow | 0 | last | 123.A6 |
| 8002 | `S_RATED` | VA | number | slow | 0 | last | 803.A18 |
| 8003 | `E_RATED` | Wh | number | slow | 0 | last | 803.A19, 802.A5 |

Không vào catalog: uuid\_1 (Mn, Md, Sn, Fw, `internal_id`) vào `device_ref`; 805 `cfg`, `tou` là cấu hình; các UUID test (2, 20) và dòng sản phẩm khác (701–750, 900–903, 64111/64113) chờ quyết định phạm vi.

### Profile thiết bị

Mỗi loại thiết bị có một file profile nối thanh ghi với khoá PointId. Profile dùng khoá (`AC_P`) cho dễ đọc; lúc build, catalog đổi khoá ra số. Ví dụ rút gọn cho EH12 (offset lấy theo ghi chú của UUID 804; kiểu dữ liệu, scale, `base` và `stride` là minh hoạ):

```json
{
  "profile_id": "eh12_emu", "rev": 2,
  "match": {"Mn": "EH12", "Md": "EMU*"},
  "repeat": {"pcs": {"count": "IR200", "max": 36, "id_from": 1, "base": "IR1000", "stride": 300}},
  "points": [
    {"reg": "IR121", "type": "u16", "point": "DEV_STATE"},
    {"reg": "IR100", "type": "u32", "point": "S_RATED"},
    {"reg": "IR218", "len": 10, "type": "words", "point": "STATUS_WORDS", "alarm_map": "eh12_emu_st"},
    {"rep": "pcs", "off": 30, "type": "i16", "scale": 100, "point": "AC_P"},
    {"rep": "pcs", "off": 0, "type": "u16", "scale": 0.1, "point": "AC_U_AB", "class": "slow"},
    {"rep": "pcs", "off": 23, "type": "i16", "scale": 0.1, "point": "T_AMBIENT", "trend": 1},
    {"rep": "pcs", "off": 250, "len": 10, "type": "words", "point": "STATUS_WORDS"}
  ],
  "energy": [{"kind": 4, "point": "E_BAT_CHG_TOTAL"}, {"kind": 5, "point": "E_BAT_DIS_TOTAL"}]
}
```

- **Chọn profile** lúc discovery theo `Mn`/`Md` (và firmware thiết bị nếu cần), ghi `profile_id@rev` vào `device_ref`. Đổi profile hoặc rev thì đóng dòng `device_ref` cũ, mở dòng mới; series không còn trong profile mới được đặt `retired_utc`.
- **Thứ tự ưu tiên lớp lưu:** cấu hình trạm > profile > catalog. Giá trị đang hiệu lực được ghi vào `series.history_class` và `series.trend`; mỗi lần đổi ghi `config_revision`.
- **Repeating block** khai báo một lần (`repeat`); `instance` = ID phần tử. Số phần tử tăng thì series mới tự sinh.
- **Alarm map** (`alarms/<map>.json`): mỗi bit của `St`/`Evt` ra `code`, `severity`, mô tả. `journal.alarm.code` lấy từ đây; word chưa có map vẫn ghi `state_change` nhưng không mở cảnh báo.
- **Rev cũ giữ lại trong firmware** để thiết bị chạy firmware cũ vẫn khớp được; không sửa rev đã phát hành.

### Bản đồ MQTT có phiên bản

Bản đồ MQTT nối PointId + instance với field của từng UUID, có số `schema` riêng cho mỗi UUID. Ví dụ UUID 804:

```json
{"uuid": 804, "schema": 3, "repeat": "PcsList", "instance_field": "ID",
 "count_field": "N",
 "fields": {"A1": "AC_P", "A2": "AC_Q", "A3": "AC_F", "A4": "BAT_U", "A5": "BAT_I", "A6": "BAT_P",
            "A10": "AC_U_AB", "A16": "T_AMBIENT", "A17": "E_BAT_CHG_TOTAL", "A18": "E_BAT_DIS_TOTAL",
            "St": "STATUS_WORDS", "Evt": "EVENT_WORDS"}}
```

- Trong một `schema`, field không bao giờ đổi nghĩa. Ghi chú 803/804 cho thấy firmware 0.5.230 và 0.5.231 dùng A1, A2, A11, A12, A19 với nghĩa khác nhau; trường hợp đó phải là hai `schema` khác nhau.
- Gateway Linux chỉ gửi `schema` mới nhất và gửi kèm số schema trong gói; server giải mã theo số này. Bản đồ cũ chỉ cần ở phía server.
- File xlsx tiếp tục là tài liệu cho server, nhưng sinh ra từ (hoặc được kiểm tra với) các file bản đồ, để hai bên không lệch nhau.
- IEC104 dùng cùng mẫu: `maps/iec104/<profile_trạm>.json` nối PointId + instance với IOA.

### Validator chạy ở mỗi build

Một script kiểm tra catalog, profile, alarm map và bản đồ giao thức trước khi đóng gói firmware. Build hỏng nếu:

- Có PointId hoặc khoá trùng, hoặc PointId đã phát hành bị đổi đơn vị, kiểu, dấu.
- Profile hay bản đồ tham chiếu khoá không có trong catalog, hoặc dùng điểm `deprecated` cho rev mới.
- Một rev profile hoặc `schema` MQTT đã phát hành bị sửa nội dung.
- Tổng series ước tính của một trạm chuẩn (cấu hình mẫu) vượt ngân sách raw/ngày.

Script in thêm số series và MB/ngày ước tính cho từng profile, dùng thay bảng ước lượng viết tay.

### Quy trình thêm loại thiết bị mới

1. Lấy bảng thanh ghi; với mỗi field, tìm PointId có sẵn trong catalog. Chỉ thêm PointId khi đại lượng thật sự mới, đặt vào cuối khoảng của miền và tăng `catalog_version`.
2. Viết `profiles/<id>.json`: thanh ghi, kiểu, scale, dấu, repeating block, lớp lưu nếu khác mặc định, alarm map.
3. Nếu cần gửi lên server: thêm UUID mới hoặc `schema` mới trong bản đồ MQTT, cập nhật file xlsx, thống nhất với nhóm server.
4. Chạy validator, xem số series và dung lượng ước tính.
5. Chạy giả lập Modbus của thiết bị: kiểm tra series tạo đúng, `energy_daily` đúng, alarm mở/đóng đúng.
6. Phát hành trong firmware. Không có migration database.

## Ngân sách RAM, eMMC và dung lượng

### RAM dành cho SQLite: tối đa 16 MB

| Process | Kết nối | Cache mỗi kết nối | Bộ đệm riêng | Trần (`sqlite3_soft_heap_limit64`) |
| --- | --- | --- | --- | --- |
| Manager – history writer | `history.db` + file mẫu ngày hiện tại | 4 MB + 2 MB | Bộ tích lũy tổng hợp \~200 KB, lô 1 phút \~60 KB | 12 MB cho cả Manager |
| Manager – history reader (Web) | 1 kết nối, attach tạm file ngày | 2 MB | Kết quả truy vấn tối đa 2.000 dòng | (trong 12 MB) |
| Manager – journal | 1 writer + 1 reader | 1 MB mỗi kết nối | — | (trong 12 MB) |
| Connector – outbox | 1 writer | 2 MB | Tối đa 2 gói (\~200 KB) | 4 MB cho cả Connector |
| Manager – iec104 | 1 writer | 1 MB | — | (trong 12 MB) |

Ngoài heap SQLite còn page cache của kernel, phần này tự co giãn và được thu hồi khi thiếu RAM. `mmap_size = 0` để file database không bị map thẳng vào bộ nhớ của process.

### Ba lớp lấy mẫu theo PointId

Mỗi PointId trong point catalog có thuộc tính `history_class` và cờ `trend`. Thuộc tính này khai báo trong catalog/profile, không hard-code trong writer.

| Lớp | Chu kỳ mẫu | Áp dụng cho | Ví dụ |
| --- | --- | --- | --- |
| `site_fast` | 10 giây | Đại lượng cấp trạm dùng cho điều khiển, khoảng 20 series | P tại PCC, tổng P PV, tổng P BESS, SOC trạm, setpoint PV/PCS |
| `normal` | 1 phút | Phần lớn điểm số của thiết bị | P, Q, U, I, f, SOC từng thiết bị/PCS |
| `slow` | 5 phút | Đại lượng đổi chậm | Nhiệt độ, bộ đếm năng lượng tích lũy, định mức |
| `none` | Không lưu | Chuỗi định danh, word trạng thái (đi vào journal khi đổi) | `Mn`, `Md`, status/event word |

Cờ `trend` (khoảng 10 điểm mỗi thiết bị cùng các điểm cấp trạm) quyết định điểm nào có tổng hợp 5 phút và 1 giờ để vẽ biểu đồ dài ngày.

### Ước lượng dung lượng

Giả định mỗi thiết bị có 30 điểm `normal`, 30 điểm `slow`, 10 điểm `trend`; mẫu thô \~4 byte/giá trị cộng \~15 byte mỗi dòng thiết bị, tổng hợp \~50 byte/dòng sau overhead SQLite. Theo catalog lõi, inverter 103 kèm 4 MPPT có khoảng 35–45 series số (raw khoảng 1 MB/ngày), meter 203 khoảng 32 series, nên 70 điểm là cận trên cho hai loại này. EH12 tính riêng ở mục dưới; khi có validator, bảng này được thay bằng số tính từ profile. Tất cả là ước lượng, phải đo lại bằng benchmark trên board.

| Phần | Giữ | Trạm 10 thiết bị | Trạm 60 thiết bị | Quota đề xuất |
| --- | --- | --- | --- | --- |
| Mẫu thô (`hist_raw`) | 60 ngày | \~2,5 MB/ngày → \~150 MB | \~15 MB/ngày → \~900 MB | 1 GB |
| Tổng hợp 5 phút | 60 ngày | \~1,6 MB/ngày → \~95 MB | \~9 MB/ngày → \~540 MB | 600 MB |
| Tổng hợp 1 giờ | 1 năm | \~45 MB | \~260 MB | 300 MB |
| Điện năng ngày | 10 năm | < 5 MB | < 20 MB | 30 MB |
| Journal | Theo dung lượng | — | — | 100 MB |
| Outbox MQTT | 60 ngày | \~90 MB | \~500 MB | 600 MB |
| Archive IEC104 | 10 ngày | \~20 MB | \~100 MB | 150 MB |
| **Tổng** |  | **\~0,45 GB** | **\~2,4** **GB** | **2,8** **GB** |

Outbox tính với 720 gói/ngày, nén zstd. Phân vùng data cần tối thiểu 3,5 GB (tổng quota 2,8 GB ≤ 80%) để còn chỗ cho file cấu hình, log, staging OTA; kích thước thật của `mmcblk0p9` là câu hỏi mở.

### Ước lượng riêng cho EH12 8 PCS

Một EH12 có 8 PCS sinh khoảng **242 series số**: 18 từ UUID 803 (A2–A19) và 28 mỗi PCS từ UUID 804 (A1–A28). Với phân lớp dưới đây, raw tốn khoảng **0,8** **MB/ngày**, tương đương 3 inverter theo giả định 70 điểm/thiết bị ở trên.

| Nhóm | `site_fast` 10 giây | `normal` 1 phút | `slow` 5 phút | `trend` |
| --- | --- | --- | --- | --- |
| 803 (cấp EMU) | A2 P AC, A8 SOC | A3 Q, A5 PF, A6 f, A7 P DC, A10 V pin, A11 I pin, A12–A13 công suất sạc/xả khả dụng | A4 S, A9 SoH, A14–A17 năng lượng, A18–A19 định mức | A2, A3, A7, A8, A10, A11 |
| 804 (mỗi PCS, `instance` = ID 1..8) | — | A1 P, A2 Q, A4 V DC, A5 I DC, A6 P DC, A7–A8 công suất sạc/xả tối đa | A3 f, A9 PF, A10–A15 V/I pha, A16 nhiệt độ, A17–A20, A21–A26 giới hạn, A27–A28 | A1, A6, A16 |
| Không lưu series | A1, A29, `St`, `Evt` → `journal.state_change`, mỗi word một `instance` |  |  |  |

| Phần | Cách tính | Mỗi ngày | Theo retention |
| --- | --- | --- | --- |
| Raw (phân lớp như trên) | 8.640 dòng nhanh × \~23 B + 1.440 × \~270 B + 288 × \~780 B | \~0,8 MB | 60 ngày \~48 MB |
| Raw (tất cả `normal`, để so sánh) | 1.440 dòng × \~980 B | \~1,4 MB | 60 ngày \~85 MB |
| `agg_5m` | 30 series trend × 288 × 50 B | \~0,43 MB | 60 ngày \~26 MB |
| `agg_1h` | 30 × 24 × 50 B | \~36 KB | 1 năm \~13 MB |
| `energy_daily` | kind 4/5 (sạc/xả) từ 803.A16/A17 | không đáng kể | — |

- Phân lớp giảm raw khoảng 55% so với lưu mọi điểm mỗi phút, vì điện áp, dòng pha và giới hạn của PCS đổi chậm.
- Trạm 1 EH12 + 10 inverter: raw khoảng 3,3 MB/ngày, giữ 60 ngày khoảng 200 MB.
- Số PCS tăng (ví dụ 8 lên 10): writer tự tạo series `instance` 9, 10 khi PCS xuất hiện trong `PcsList`, schema không đổi.
- Journal theo dõi 364 word trạng thái (20 của EMU, 43 mỗi PCS), chỉ ghi khi đổi giá trị và có debounce.

### Lượng ghi eMMC

WAL làm mỗi trang ghi hai lần (vào WAL rồi checkpoint vào file chính). Trường hợp 60 thiết bị ước khoảng 0,5 GB ghi mỗi ngày, trạm 10 thiết bị khoảng 0,1 GB. Tuổi thọ thật phụ thuộc loại flash và hệ số khuếch đại ghi của controller eMMC, nên phải đo: theo dõi `/proc/diskstats` và chỉ số `DEVICE_LIFE_TIME_EST` trong EXT\_CSD (`mmc extcsd read /dev/mmcblk0`) trong lúc chạy thử dài ngày.

## History: số đo và tổng hợp

Manager là writer duy nhất. Runtime gửi snapshot qua IPC; history writer nhận tick 10 giây của Runtime, gom 1 phút rồi ghi một transaction (xem Lịch lấy mẫu và ghi).

```
/data/sbk/history/history.db        series, device_ref, agg_5m, agg_1h, energy_daily
/data/sbk/history/raw/20261210.db   mẫu thô của ngày UTC 2026-12-10
/data/sbk/history/raw/20261209.db
...
```

### `history.db`

```sql
CREATE TABLE series (
  id            INTEGER PRIMARY KEY,
  device_key    TEXT    NOT NULL,   -- ID logic ổn định của thiết bị trong cấu hình, hoặc 'site'
  point_id      INTEGER NOT NULL,   -- PointId chuẩn của Runtime
  instance      INTEGER NOT NULL DEFAULT 0,  -- chỉ số PCS/MPPT/string
  unit          TEXT    NOT NULL,   -- W, Wh, V, A, Hz, %, degC
  history_class INTEGER NOT NULL,   -- 1 site_fast, 2 normal, 3 slow
  trend         INTEGER NOT NULL,   -- 1 = có tổng hợp 5m/1h
  agg_rule      INTEGER NOT NULL,   -- 0 avg, 1 last, 2 counter
  created_utc   INTEGER NOT NULL,
  retired_utc   INTEGER,            -- thiết bị/point bị gỡ khỏi cấu hình
  UNIQUE (device_key, point_id, instance)
);

CREATE TABLE point_def (            -- bản chiếu catalog, để file DB tự giải nghĩa được
  point_id      INTEGER PRIMARY KEY,
  key           TEXT    NOT NULL UNIQUE,   -- AC_P, BAT_SOC...
  unit          TEXT    NOT NULL,
  value_type    INTEGER NOT NULL,   -- 0 number, 1 counter, 2 enum, 3 words
  catalog_ver   INTEGER NOT NULL    -- phiên bản catalog đầu tiên có điểm này
);

CREATE TABLE device_ref (           -- nối device_key với thiết bị vật lý theo thời gian
  device_key    TEXT    NOT NULL,
  serial        TEXT,
  internal_id   TEXT,               -- uuid_1.internal_id, chỉ để tra cứu
  profile_id    TEXT    NOT NULL,   -- profile_id@rev, ví dụ eh12_emu@2
  valid_from_utc INTEGER NOT NULL,
  valid_to_utc  INTEGER,
  PRIMARY KEY (device_key, valid_from_utc)
) WITHOUT ROWID;

CREATE TABLE agg_5m (
  series_id INTEGER NOT NULL,
  bucket    INTEGER NOT NULL,       -- epoch UTC / 300
  avg REAL, min REAL, max REAL, last REAL,
  n         INTEGER NOT NULL,       -- số mẫu good
  expected  INTEGER NOT NULL,       -- số mẫu lẽ ra có
  PRIMARY KEY (series_id, bucket)
) WITHOUT ROWID;
-- agg_1h giống hệt, bucket = epoch UTC / 3600

CREATE TABLE energy_daily (
  device_key    TEXT    NOT NULL,   -- hoặc 'site'
  kind          INTEGER NOT NULL,   -- 1 PV, 2 nhập lưới, 3 xuất lưới, 4 BESS sạc, 5 BESS xả, 6 tải
  day_local     INTEGER NOT NULL,   -- YYYYMMDD theo múi giờ trạm
  tz_min        INTEGER NOT NULL,
  wh            REAL    NOT NULL,
  counter_start REAL, counter_end REAL,
  source        INTEGER NOT NULL,   -- 0 hiệu bộ đếm, 1 field Today của thiết bị
  valid         INTEGER NOT NULL,
  finalized     INTEGER NOT NULL,   -- 0 ngày đang chạy, 1 đã chốt
  updated_utc   INTEGER NOT NULL,
  PRIMARY KEY (device_key, kind, day_local)
) WITHOUT ROWID;
```

### File mẫu thô theo ngày `raw/YYYYMMDD.db`

```sql
CREATE TABLE device (
  dev        INTEGER PRIMARY KEY,      -- số hiệu ngắn trong file
  device_key TEXT    NOT NULL UNIQUE
);

CREATE TABLE layout (                  -- bố cục của v; mỗi file ngày có bản sao riêng
  layout      INTEGER PRIMARY KEY,
  dev         INTEGER NOT NULL,
  tier        INTEGER NOT NULL,        -- 1 chỉ site_fast, 2 thêm normal, 3 thêm slow
  series      BLOB    NOT NULL,        -- danh sách series_id theo thứ tự trong v
  codec       BLOB    NOT NULL,        -- 1 byte mỗi vị trí: 0 f32, 1 f64 (bộ đếm năng lượng)
  created_utc INTEGER NOT NULL
);

CREATE TABLE frame (                   -- một dòng = một thiết bị tại một mốc thời gian
  dev     INTEGER NOT NULL,
  t       INTEGER NOT NULL,            -- giây tính từ 00:00 UTC của ngày file
  layout  INTEGER NOT NULL,
  q       BLOB,                        -- NULL nếu mọi điểm good; ngược lại 2 bit/điểm
  v       BLOB    NOT NULL,            -- giá trị đóng gói theo layout, NaN = không có
  PRIMARY KEY (dev, t)
) WITHOUT ROWID;

CREATE TABLE meta (k TEXT PRIMARY KEY, v) WITHOUT ROWID;
-- schema_version, day_utc, writer_version, boot_id đầu tiên ghi vào file
```

- **Vì sao file theo ngày:** hết hạn thì `unlink` nguyên file, không có `DELETE` hàng triệu dòng, không phân mảnh, không VACUUM. File hỏng chỉ mất một ngày.
- **Vì sao ngày UTC:** tên file không phụ thuộc múi giờ trạm, đổi múi giờ không phải đổi tên file. Một ngày địa phương UTC+7 nằm trong tối đa 2 file.
- **Một dòng mỗi thiết bị mỗi phút:** ở mỗi mốc, dòng chứa mọi điểm đến hạn của thiết bị: mốc 10 giây chỉ có điểm `site_fast`, mốc phút thêm điểm `normal`, mốc 5 phút thêm điểm `slow`. 60 thiết bị là khoảng 60 dòng mỗi phút, thay vì 4.800 dòng khi mỗi mẫu một dòng.
- **Layout:** vị trí từng series trong `v` nằm ở bảng `layout`. Thêm, bớt điểm hay đổi profile chỉ tạo layout mới; dòng cũ vẫn giải mã theo layout của nó. Giá trị là float32 (4 byte); bộ đếm năng lượng dùng float64 để không mất độ chính xác ở hàng tỷ Wh.
- **Đọc một series:** quét các dòng của thiết bị theo khoá (`dev`, `t`) rồi lấy giá trị tại offset của series. Một ngày của một thiết bị khoảng 1.440 dòng, dưới 400 KB.
- **Chất lượng:** `q` để NULL khi mọi điểm good, trường hợp phổ biến nhất; có điểm stale/invalid thì ghi 2 bit cho mỗi điểm.
- **Thiết bị mất kết nối:** không ghi dòng nào, không ghi 0. Khoảng mất kết nối nằm trong journal. Giá trị stale/invalid vẫn ghi kèm `q` đúng.

### Cách tính tổng hợp

1. Mỗi series có `trend = 1` có một bộ tích lũy trong RAM cho bucket 5 phút và 1 giờ hiện tại: tổng, min, max, giá trị cuối, số mẫu. Khoảng 48 byte × 2 bucket, 3.600 series dưới 350 KB.
2. Mẫu có `q = 0` mới được cộng vào.
3. Khi bucket đóng, ghi một dòng `agg_5m` (hoặc `agg_1h`) trong cùng transaction với lô mẫu thô của phút đó.
4. Khởi động lại giữa bucket: dựng lại bộ tích lũy từ các dòng `frame` của bucket đang mở trong file ngày, nên không mất phần đã lưu. Phần mẫu bị lỡ khi reboot làm `n < expected`, Web hiển thị được bucket thiếu.
5. `agg_rule = counter` (năng lượng tích lũy): `avg` bỏ trống, dùng `last` và hiệu giữa hai bucket.

### Điện năng ngày

- Tính từ hiệu bộ đếm tích lũy giữa đầu và cuối ngày địa phương (`source = 0`). Thiết bị chỉ có field "Today" thì dùng field đó (`source = 1`).
- Ngày đang chạy được upsert mỗi 15 phút với `finalized = 0`, nên reboot không mất mốc đầu ngày. Đây là thay đổi so với ESP32, nơi ngày hiện tại chỉ nằm trong RAM.
- Lúc 00:05 giờ địa phương thì chốt ngày trước (`finalized = 1`). Bộ đếm giảm (thay thiết bị, reset) làm ngày đó `valid = 0`, không sinh sản lượng âm.
- Các dòng `device_key = 'site'` là tổng cấp trạm theo vai trò thiết bị trong cấu hình.

## Journal: sự kiện, cảnh báo, audit, nhật ký lệnh

`/data/sbk/journal/journal.db` giữ mọi thứ xảy ra theo sự kiện, không theo chu kỳ. Manager là writer duy nhất; Runtime và Connector gửi sự kiện qua IPC vào một hàng đợi có giới hạn (ví dụ 4.096 mục). Hàng đợi đầy thì bỏ sự kiện mức thấp trước và tăng bộ đếm `journal_dropped`, không chặn Runtime.

Mọi bảng có chung bốn cột thời gian: `utc_ms` (giờ thực), `mono_ms` (đồng hồ monotonic từ lúc boot), `boot_id` (UUID mỗi lần khởi động), `clock_valid` (0/1). Nhờ vậy thứ tự sự kiện trong một lần boot vẫn đúng khi RTC sai hoặc NTP nhảy giờ.

| Bảng | Một dòng là | Cột riêng chính | Giữ tối thiểu |
| --- | --- | --- | --- |
| `state_change` | Word trạng thái/sự kiện của thiết bị đổi giá trị | `device_key`, `point_id`, `instance`, `value_old`, `value_new` (BLOB mảng uint16) | 90 ngày |
| `alarm` | Một lần cảnh báo | `device_key`, `instance`, `code`, `severity`, `start_utc_ms`, `end_utc_ms`, `ack_by`, `ack_utc_ms` | 1 năm |
| `connectivity` | Một khoảng online/offline | `subject` (thiết bị, bus, uplink, MQTT, VPN), `state`, `start`, `end`, `reason` | 1 năm |
| `command_log` | Một lệnh điều khiển | `command_id`, `source` (web/mqtt/modbus/iec104/schedule/master), `actor`, `target`, `request` (JSON, đã loại secret), `expires_utc_ms` | 1 năm |
| `command_state` | Một bước trong vòng đời lệnh | `command_id`, `state` (enum ExecutionState dùng chung với MQTT: received, validated, accepted, queued, dispatched, write\_acknowledged, readback\_confirmed, completed, rejected, expired, superseded, transport\_failed, device\_rejected), effect (inactive, awaiting\_readback, awaiting\_telemetry, observed, timed\_out), `detail` | Theo `command_log` |
| `audit` | Một thao tác nhạy cảm | `actor`, `role`, `action` (login, đổi cấu hình, reset, OTA, export), `result`, `remote_addr` | 1 năm |
| `config_revision` | Một generation cấu hình đã commit | `domain`, `generation`, `revision`, `actor`, `diff` (đã loại secret), `saved/applied/confirmed` | 1 năm |
| `system_event` | Sự kiện hệ thống | `kind` (boot, shutdown, OTA, đồng hồ nhảy, database hỏng, quota đầy, watchdog), `detail` | 1 năm |

Quy tắc:

- `config_revision` chỉ là bản chiếu để tra cứu, nguồn thật vẫn là file JSON generation của Manager. Không đọc cấu hình từ bảng này khi khởi động.
- `command_state` tách accepted, dispatched, readback-verified và effect-observed như `AGENTS.md` mục 6. Sau reboot không replay lệnh từ bảng này; lệnh chưa kết thúc được đánh dấu `expired` với lý do `reboot`.
- `state_change` debounce theo điểm: thay đổi qua lại nhanh hơn ngưỡng (ví dụ 5 giây) chỉ ghi giá trị cuối kèm số lần đổi.
- `alarm` có unique index trên (`device_key`, `instance`, `code`) khi `end_utc_ms IS NULL`, để một cảnh báo không mở hai lần. Thiết bị offline không đóng cảnh báo bit, chỉ mở cảnh báo `comm_lost`.
- Ghi theo lô: gom sự kiện tối đa 1 giây hoặc 100 mục một transaction. Audit và `command_log` ghi ngay, `synchronous = FULL`.
- Mỗi bảng có `id INTEGER PRIMARY KEY` tăng dần và index trên `utc_ms`; `alarm` thêm index `(device_key, start_utc_ms)`, `command_state` index `(command_id)`. Phân trang Web và job xoá theo thời gian đi qua các index này, không quét cả bảng.

## Outbox MQTT và archive IEC104

### outbox.db (Connector)

`/data/sbk/outbox/outbox.db` chỉ chứa gói chưa được server xác nhận. Connector là writer duy nhất. Gói được lưu đúng dạng sẽ gửi (đã encode JSON SolarBK). Khi gửi lại thì gửi nguyên văn: giữ `time`, `packet_uuid`, `packet_count`/`packet_total`, không encode lại từ dữ liệu mới. Server khử trùng lặp theo (`gateway`, `packet_uuid`, `packet_count`).

```sql
CREATE TABLE outbox (
  seq          INTEGER PRIMARY KEY,      -- tăng dần, thứ tự gửi
  created_utc  INTEGER NOT NULL,
  day_utc      INTEGER NOT NULL,         -- epoch/86400, dùng cho quota theo ngày
  topic        TEXT    NOT NULL,
  qos          INTEGER NOT NULL,
  kind         INTEGER NOT NULL,         -- 1 telemetry, 2 event, 3 command reply
  packet_uuid  TEXT    NOT NULL,
  part         INTEGER NOT NULL,         -- packet_count
  codec        INTEGER NOT NULL,         -- 0 thô, 1 zstd
  raw_size     INTEGER NOT NULL,
  payload      BLOB    NOT NULL,
  attempts     INTEGER NOT NULL DEFAULT 0,
  last_try_utc INTEGER,
  UNIQUE (packet_uuid, part)
);
CREATE TABLE outbox_stat (k TEXT PRIMARY KEY, v INTEGER) WITHOUT ROWID;
-- dropped_quota, dropped_age, dropped_corrupt, sent_total, bytes_total
```

Luồng xử lý:

1. Mỗi 2 phút (giây 10 của phút chẵn), Connector encode gói từ tick của mốc phút đó và **ghi vào outbox trước** (transaction, `synchronous = FULL`), sau đó mới publish. Không có nhánh "gửi thẳng không lưu". Như vậy mất điện giữa lúc publish không mất gói.
2. Gói chỉ bị xoá khi nhận PUBACK (QoS 1). Chưa có PUBACK thì tăng `attempts`, giữ lại.
3. Khi kết nối lại, gửi gói mới nhất trước để dashboard có số liệu hiện tại, sau đó gửi bù từ cũ đến mới với giới hạn tốc độ (ví dụ 5 gói/giây và tối đa 20 gói đang chờ PUBACK). Server phải chấp nhận gói đến không theo thứ tự thời gian.
4. Trường `sdcard.outbox` và `latedate` trong gói lấy từ `COUNT(*)` và `MIN(created_utc)` của outbox, đọc từ bộ đếm trong RAM chứ không query mỗi chu kỳ.
5. Payload lớn hơn 1 KB nén zstd mức 3 trước khi lưu (JSON thường nén 5–10 lần) và giải nén khi gửi. Nếu broker hỗ trợ gói nén thì có thể gửi luôn dạng nén, việc này cần server đồng ý.

Giới hạn: giữ tối đa 60 ngày và tối đa 600 MB. Vượt một trong hai thì xoá gói cũ nhất theo lô 500 dòng và cộng vào `dropped_quota` hoặc `dropped_age`. Telemetry bị xoá trước; event và command reply được giữ lại đến khi chạm hạn 60 ngày.

### iec104.db (IEC104 adapter trong Runtime, ghi qua Manager)

Archive EVN có quy định riêng nên tách file: `/data/sbk/iec104/iec104.db`. Writer vẫn là Manager; adapter IEC104 gửi mẫu qua IPC.

```sql
CREATE TABLE evn_sample (
  ioa     INTEGER NOT NULL,
  t_ms    INTEGER NOT NULL,     -- UTC ms, đúng tag thời gian CP56Time2a sẽ gửi
  value   REAL,
  quality INTEGER NOT NULL,     -- bit IV/NT/SB/BL/OV
  PRIMARY KEY (ioa, t_ms)
) WITHOUT ROWID;
CREATE TABLE evn_cursor (
  master   TEXT PRIMARY KEY,    -- định danh master (IP hoặc tên cấu hình)
  acked_ms INTEGER NOT NULL     -- mẫu cuối cùng master đã xác nhận
) WITHOUT ROWID;
```

- Giữ 10 ngày (khớp ESP32), xoá theo ngày.
- Mỗi master có con trỏ riêng. Khi master kết nối lại, gửi bù từ `acked_ms` với tốc độ giới hạn, xen kẽ với dữ liệu hiện tại.
- Không bao giờ lưu hay phát lại lệnh điều khiển IEC104. Archive chỉ chứa giá trị đo.
- Nếu yêu cầu EVN thực tế không cần gửi bù thì tắt bảng này theo cấu hình; xem mục câu hỏi mở.

## Cấu hình SQLite, chiến lược ghi, eMMC và mất điện

### PRAGMA theo từng file

| PRAGMA | history.db, raw/\*.db | journal.db | outbox.db | iec104.db | Lý do |
| --- | --- | --- | --- | --- | --- |
| `journal_mode` | WAL | WAL | WAL | WAL | Đọc từ Web không chặn writer |
| `synchronous` | NORMAL | FULL | FULL | NORMAL | Mất 1 transaction cuối của số đo là chấp nhận được; audit/lệnh/outbox thì không |
| `page_size` | 4096 | 4096 | 4096 | 4096 | Khớp trang eMMC và ext4, đặt trước khi tạo bảng |
| `cache_size` | -4000 (4 MB, dùng chung history + 1 raw) | -2000 | -2000 | -1000 | Tổng nằm trong ngân sách 16 MB |
| `mmap_size` | 0 | 0 | 0 | 0 | Không để trang mmap tính vào RSS và dễ bị OOM killer chọn |
| `temp_store` | FILE | FILE | FILE | FILE | Sort lớn ra đĩa thay vì RAM |
| `wal_autocheckpoint` | 1000 trang | 1000 | 1000 | 1000 | WAL tối đa khoảng 4 MB |
| `journal_size_limit` | 8 MB | 4 MB | 4 MB | 4 MB | Cắt WAL sau checkpoint |
| `auto_vacuum` | NONE | NONE | INCREMENTAL | NONE | Raw xoá cả file; outbox xoá liên tục nên trả trang dần |
| `foreign_keys` | OFF | OFF | OFF | OFF | Ràng buộc kiểm ở code, tránh chi phí trên đường ghi |

Toàn tiến trình: `sqlite3_soft_heap_limit64(12 MB)` cho Manager, `4 MB` cho Connector; `sqlite3_hard_heap_limit64` cao hơn 50%. Bản dựng SQLite đặt `SQLITE_DEFAULT_MEMSTATUS=0`, `SQLITE_THREADSAFE=2` (mỗi connection chỉ một thread dùng), `SQLITE_OMIT_LOAD_EXTENSION`, `SQLITE_DQS=0`.

systemd: Manager `MemoryHigh=48M`, `MemoryMax=64M`; Connector `MemoryHigh=32M`, `MemoryMax=48M`. Runtime không mở file SQLite nào.

### Lịch lấy mẫu và ghi

Mọi mốc lấy mẫu bám đồng hồ UTC và chia hết cho chu kỳ (giây 0, 10, 20…), nên mốc 5 phút luôn trùng mốc phút, các thiết bị cùng một thời điểm, và giá trị trong DB khớp với gói MQTT. Lấy mẫu chỉ chụp snapshot trong RAM; ghi đĩa dồn vào một transaction mỗi phút, lệch vài giây với các việc ghi khác.

- **Tick chung:** Runtime phát sự kiện `tick` qua IPC tại mỗi mốc 10 giây, kèm snapshot các PointId đến hạn. Manager (history) và Connector (MQTT) dùng cùng tick này.
- **Giá trị tại mốc** là giá trị đọc gần nhất của thiết bị. Quá 2 chu kỳ poll chưa đọc lại thì `q = stale`; thiết bị mất kết nối thì không có dòng.
- **Điểm đến hạn:** mọi mốc 10 giây có điểm `site_fast`; `t % 60 = 0` thêm điểm `normal`; `t % 300 = 0` thêm điểm `slow`.

| Thời điểm (UTC nếu không ghi khác) | Việc | File |
| --- | --- | --- |
| Mỗi mốc 10 giây | Chụp snapshot, thêm frame vào bộ đệm RAM, cộng vào bộ tích luỹ 5 phút và 1 giờ | — |
| Giây 05 mỗi phút | Một transaction: mọi frame của phút trước, `agg_5m` nếu vừa qua mốc 5 phút, `agg_1h` nếu vừa qua mốc giờ; sau đó checkpoint PASSIVE | raw, history |
| Giây 10 của phút chẵn | Connector dựng gói từ tick của mốc phút đó, ghi outbox (`FULL`) rồi publish | outbox |
| Khi có sự kiện | Gom tối đa 1 giây hoặc 100 mục; audit và lệnh ghi ngay | journal |
| Phút 02, 17, 32, 47 mỗi giờ | Upsert `energy_daily` của ngày đang chạy | history |
| Giây 35 phút 00 mỗi giờ | Checkpoint `TRUNCATE` nếu writer rảnh | tất cả |
| 23:55 | Tạo sẵn file raw ngày hôm sau (schema, layout) | raw |
| 00:00:05 | Commit đầu tiên vào file mới; đóng file cũ | raw |
| 00:05 giờ địa phương | Chốt `energy_daily` ngày trước sau khi có số đếm cuối ngày | history |
| 01:00 giờ địa phương | Xoá file raw hết hạn; dọn agg, journal, outbox theo lô | tất cả |

Quy tắc:

- Frame thuộc file của ngày chứa mốc `t`, không theo giờ commit: frame 23:59:50 commit lúc 00:00:05 vẫn vào file hôm trước.
- Dừng dịch vụ, OTA, reboot có kiểm soát: flush bộ đệm ngay, kể cả phút đang dở. Mất điện mất tối đa khoảng 65 giây số đo.
- Commit chậm (eMMC chậm, DB lỗi): bộ đệm giữ tối đa 3 phút frame (khoảng 100 KB với 60 thiết bị); quá thì bỏ frame cũ nhất và tăng `history_dropped`.
- Đồng hồ nhảy tới: các mốc bị bỏ qua thành khoảng trống, `n < expected`. Nhảy lùi: bỏ các mốc có `t` không lớn hơn mốc đã ghi cuối cùng cho đến khi đồng hồ vượt qua, ghi `system_event`. Chưa có giờ hợp lệ thì không phát tick lưu.
- Các việc lệch nhau ở giây 05, 10, 35 để không có hai transaction lớn cùng lúc trên eMMC.

### Đường ghi

- Mỗi DB có đúng một thread writer, nhận dữ liệu qua hàng đợi có giới hạn. Thread control và thread poll không bao giờ gọi SQLite.
- Số đo: gom trong RAM, ghi **một transaction mỗi phút, tại** **giây 05** (raw + agg\_5m khi bucket đóng). 60 thiết bị là 60 dòng/phút (khoảng 15 KB), một transaction ước tính dưới 10 ms trên eMMC, cần đo lại.
- Câu lệnh đã prepare sẵn, dùng lại; insert theo thứ tự `dev,` `t` để B-tree ghi nối đuôi.
- Checkpoint `PASSIVE` chạy ở thread writer sau mỗi transaction lớn; `TRUNCATE` một lần mỗi giờ khi rảnh.
- Hàng đợi đầy (eMMC chậm, DB lỗi): bỏ mẫu raw trước, giữ accumulator aggregate trong RAM, tăng bộ đếm `history_dropped`. Control không bị ảnh hưởng.

### Bảo vệ eMMC

- Không ghi gì vào DB với chu kỳ dưới 1 giây. Giá trị tức thời cho Web lấy từ snapshot RAM của Runtime, không từ DB.
- Phân vùng `/data` ext4 mount với `noatime,commit=30`; không dùng `data=journal`.
- Theo dõi tổng byte ghi từ `/proc/diskstats` và tuổi thọ từ `EXT_CSD[268/269]` (`DEVICE_LIFE_TIME_EST`), ghi vào `system_event` mỗi ngày, cảnh báo khi vượt 0,5 GB/ngày hoặc tuổi thọ ≥ 70%.

### Mất điện và hỏng file

- WAL + `synchronous` như bảng trên: mất điện chỉ mất tối đa transaction cuối của history (≤ 65 giây số đo), không hỏng file nếu eMMC tôn trọng flush.
- Khi Manager khởi động: chạy `PRAGMA quick_check` trên journal.db, outbox.db, iec104.db, history.db và file raw của hôm nay (nhỏ, nhanh). File raw cũ chỉ kiểm khi được mở.
- File lỗi được đổi tên `*.corrupt-<utc>` vào thư mục `quarantine/`, tạo file mới rỗng, ghi `system_event` và bật cảnh báo. Không tự sửa, không chặn khởi động. Quarantine giữ tối đa 2 file, quá thì xoá cũ nhất.
- Accumulator aggregate dựng lại từ raw của ngày hiện tại (mục History, bước 4), nên mất điện không làm sai agg\_5m/agg\_1h.
- Nếu `/data` hết chỗ hoặc mount read-only: mọi writer chuyển sang chế độ chỉ RAM, gateway tiếp tục poll, control, gửi MQTT trực tiếp (không lưu; đây là ngoại lệ duy nhất của quy tắc ghi outbox trước khi publish) và báo lỗi.

## Retention, quota và xử lý đầy đĩa

Mỗi nhóm có hai giới hạn: **thời gian** (giữ ít nhất) và **dung lượng** (không vượt). Giới hạn dung lượng thắng: khi chạm quota thì xoá cũ nhất kể cả khi chưa đủ hạn, và ghi `system_event` để biết đã mất bao nhiêu ngày.

| Nhóm | Giữ | Quota | Cách xoá |
| --- | --- | --- | --- |
| raw/YYYYMMDD.db | Tối đa 60 ngày, quota chặn trên | 1 GB | `unlink` cả file, không `DELETE` |
| agg\_5m | 60 ngày | 600 MB | `DELETE` theo bucket, lô 5.000 dòng |
| agg\_1h | 1 năm | 300 MB | Như trên |
| energy\_daily | Vĩnh viễn | 30 MB | Không xoá trong điều kiện thường |
| journal.db | 90 ngày–1 năm theo bảng | 100 MB | `DELETE` theo thời gian, lô 1.000 dòng |
| outbox.db | 60 ngày | 600 MB | Như mục Outbox |
| iec104.db | 10 ngày | 150 MB | `DELETE` theo ngày |

Vận hành:

- Job dọn dẹp chạy trong thread writer của từng DB, lúc 01:00 giờ địa phương và khi quota vượt 90%. Mỗi lô là một transaction riêng, nghỉ 50 ms giữa các lô để không chiếm eMMC.
- history.db, journal.db dùng `auto_vacuum = NONE`: trang trống được dùng lại cho dữ liệu mới nên file không phình. Không chạy `VACUUM` định kỳ vì cần gấp đôi dung lượng và RAM tạm. Chỉ `VACUUM INTO` khi bảo trì có kế hoạch.
- Kích thước nhóm đo bằng `page_count × page_size − freelist_count × page_size`, không chỉ bằng kích thước file.
- Ngưỡng toàn phân vùng `/data`: còn < 15% thì dừng ghi raw; còn < 10% thì dừng aggregate mới, chỉ giữ journal và outbox; còn < 5% thì chỉ ghi audit và `system_event`. Mỗi lần chuyển mức đều mở cảnh báo.
- Quota là cấu hình của Manager (file JSON), có giá trị mặc định theo bảng trên và được kiểm tra tổng ≤ 80% kích thước `/data` khi lưu cấu hình.

## Truy vấn cho Web và API

Web UI và API đọc qua Manager (connection chỉ đọc riêng, `query_only = ON`), không mở file trực tiếp. Mọi truy vấn có giới hạn để một request không làm tăng RAM hay khoá eMMC lâu.

| Nhu cầu | Nguồn | Giới hạn |
| --- | --- | --- |
| Giá trị hiện tại | Snapshot RAM của Runtime | Không chạm DB |
| Biểu đồ trong ngày | raw của hôm nay (giờ UTC có thể cần 2 file) | Tối đa 2 file `ATTACH`, ≤ 20 series |
| Biểu đồ 7 ngày | agg\_5m | ≤ 20 series × 2.016 điểm |
| Biểu đồ tháng/năm | agg\_1h hoặc tính từ agg\_1h | ≤ 20 series |
| Sản lượng ngày/tháng | energy\_daily | Tối đa 5 năm |
| Sự kiện, cảnh báo, lệnh | journal.db | Phân trang keyset, 200 dòng/trang |
| Tải dữ liệu (CSV) | Theo các nguồn trên | Stream từng trang, tối đa 31 ngày raw mỗi lần |

Ví dụ:

```sql
-- Biểu đồ 7 ngày của một điểm, mỗi 5 phút
SELECT bucket*300 AS t, avg, min, max, n, expected
FROM agg_5m
WHERE series_id = ?1 AND bucket BETWEEN ?2/300 AND ?3/300
ORDER BY bucket;

-- Sản lượng 30 ngày của toàn trạm
SELECT day_local, wh, valid, finalized
FROM energy_daily
WHERE device_key = 'site' AND kind = 1 AND day_local >= ?1
ORDER BY day_local;

-- Sự kiện mới nhất, trang tiếp theo
SELECT * FROM system_event
WHERE utc_ms < ?1 ORDER BY utc_ms DESC LIMIT 200;
```

Quy tắc:

- Mỗi request có `sqlite3_progress_handler` dừng sau khoảng 200 ms CPU và trả lỗi "phạm vi quá lớn".
- Tối đa 2 truy vấn đọc đồng thời; request thứ ba xếp hàng.
- Web hiển thị `n/expected` để người dùng thấy bucket thiếu dữ liệu, không nội suy.
- Thời gian trả ra là UTC epoch kèm múi giờ của trạm; Web tự định dạng.

## Phiên bản schema, OTA A/B và sao lưu

Mỗi file lưu số phiên bản schema trong `PRAGMA user_version`. Manager (hoặc Connector với outbox.db) chạy migration tuần tự khi mở file, mỗi bước một transaction.

Quy tắc tương thích với OTA A/B (slot cũ có thể được rollback về):

1. **Chỉ thêm, không phá** khi slot mới chưa được xác nhận: được thêm bảng, thêm cột nullable, thêm index. Không đổi tên, không xoá cột, không đổi nghĩa giá trị.
2. Firmware cũ mở file có `user_version` lớn hơn của nó: vẫn chạy nếu nằm trong khoảng `compat_min` ghi ở bảng `meta`; nằm ngoài thì chuyển file sang `quarantine/`, tạo file mới và báo lỗi, không cố ghi vào.
3. Thay đổi phá vỡ (đổi khoá chính, đổi đơn vị) chỉ chạy **sau** khi slot mới được đánh dấu tốt (`boot-successful`), và tăng `compat_min`. Với file raw theo ngày, cách dễ nhất là chỉ áp schema mới cho file của ngày mới.
4. Trước migration phá vỡ, tạo bản sao bằng SQLite backup API vào `/data/sbk/backup/<tên>.v<N>.db` nếu còn đủ chỗ; giữ đến khi slot mới được xác nhận 7 ngày.

Sao lưu và xuất dữ liệu:

- Sao lưu cấu hình vẫn là file JSON generation, không nằm ở đây.
- Xuất history/journal cho kỹ thuật viên dùng `VACUUM INTO` hoặc backup API theo từng bước nhỏ (`sqlite3_backup_step` 64 trang mỗi lần) để không chặn writer.
- Khi thay board, không chuyển DB sang board mới; server là nơi lưu lâu dài. Chỉ outbox chưa gửi mới cần lấy ra nếu board cũ còn đọc được.

## Đặc tả triển khai

Phần này là đầu vào trực tiếp cho lập trình: thư mục, module, thông điệp IPC, định dạng byte, trình tự khởi động, xử lý lỗi, cấu hình, chỉ số giám sát và thứ tự làm. Các mục phía trên giải thích lý do; mục này ghi việc phải làm.

### Thư mục

```
/usr/share/sbk/                       trong firmware, chỉ đọc, đổi theo OTA
  catalog/points.json                 catalog PointId + catalog_version
  profiles/<profile_id>@<rev>.json    profile thiết bị
  alarms/<map>.json                   bit St/Evt → code, severity, mô tả
  maps/mqtt/uuid_<n>@<schema>.json    bản đồ MQTT
  maps/iec104/<map>.json              bản đồ IOA

/data/sbk/                            phân vùng data, ≥ 3,5 GB
  config/                             JSON generation của Manager (domain history, journal, outbox...)
  history/history.db                  point_def, series, device_ref, agg_5m, agg_1h, energy_daily
  history/raw/YYYYMMDD.db             frame theo ngày UTC
  journal/journal.db
  outbox/outbox.db                    writer: Connector
  iec104/iec104.db
  quarantine/                         file hỏng, tối đa 2
  backup/                             bản sao trước migration phá vỡ
```

### Module

| Module | Dịch vụ | Trách nhiệm | Phụ thuộc |
| --- | --- | --- | --- |
| `Catalog` | Thư viện dùng chung | Nạp `points.json`; tra khoá ↔ PointId, đơn vị, kiểu, lớp mặc định | — |
| `ProfileRegistry` | Runtime, Manager | Nạp profile; chọn profile theo uuid\_1 lúc discovery; áp override lớp lưu | Catalog |
| `Normalizer` | Runtime | Thanh ghi → giá trị chuẩn hoá (scale, dấu, đơn vị) → snapshot theo PointId | ProfileRegistry |
| `TickScheduler` | Runtime | Phát `Tick` tại mỗi mốc 10 giây UTC khi đồng hồ hợp lệ | Normalizer |
| `SeriesRegistry` | Manager | Bảng RAM (device\_key, point\_id, instance) → series\_id; tạo series mới, đặt `retired_utc` | history.db |
| `LayoutRegistry` | Manager | Dựng layout theo (dev, tier) từ series hiện hành; ghi layout vào file ngày | SeriesRegistry |
| `FrameCodec` | Manager | Đóng gói, giải mã `v` và `q` theo layout | LayoutRegistry |
| `Accumulator` | Manager | Bộ tích luỹ 5 phút và 1 giờ; dựng lại từ frame sau khởi động | FrameCodec |
| `HistoryWriter` | Manager | Thread ghi duy nhất của history.db và raw; commit giây 05; xoay file ngày | 4 module trên |
| `EnergyDaily` | Manager | Upsert 15 phút một lần, chốt lúc 00:05 giờ địa phương | HistoryWriter |
| `JournalWriter` | Manager | Hàng đợi sự kiện, debounce, ghi lô, mở/đóng alarm | AlarmMap |
| `AlarmMap` | Manager | Nạp `alarms/*.json`, đổi bit thành code và severity | — |
| `Iec104Writer` | Manager | Ghi `evn_sample`, con trỏ từng master | — |
| `QueryService` | Manager | Connection chỉ đọc, giới hạn truy vấn, giải mã frame cho Web/API | FrameCodec |
| `RetentionJob` | Manager, Connector | Đo dung lượng nhóm, xoá theo hạn và quota, ngưỡng đầy đĩa | — |
| `DbHealth` | Manager, Connector | PRAGMA, `quick_check`, quarantine, `user_version`, migration | — |
| `MqttEncoder` | Connector | Snapshot của `Tick` → JSON theo bản đồ MQTT và `schema` | Catalog |
| `OutboxStore` | Connector | Ghi trước khi publish, xoá khi PUBACK, gửi bù, quota | MqttEncoder |

### Thông điệp IPC

Runtime phát `Tick` qua ZeroMQ PUB; Manager và Connector SUB. Sự kiện journal và trạng thái lệnh đi kênh PUSH/PULL riêng có hàng đợi giới hạn, để không bị rơi khi SUB chậm.

```proto
syntax = "proto3";
package sbk.ipc;

message Value {
  uint32 point_id = 1;
  uint32 instance = 2;
  double v        = 3;   // NaN = không có giá trị
  uint32 q        = 4;   // 0 good, 1 stale, 2 invalid, 3 out_of_range
}

message DeviceSnapshot {
  string device_key = 1;
  string profile    = 2; // profile_id@rev
  bool   online     = 3; // false: không ghi frame cho thiết bị này
  repeated Value values = 4;  // chỉ các điểm đến hạn ở mốc này
}

message Tick {           // PUB, mỗi mốc 10 giây
  int64  utc_s   = 1;    // chia hết cho 10
  uint32 tier    = 2;    // 1 site_fast, 2 thêm normal, 3 thêm slow
  string boot_id = 3;
  uint64 seq     = 4;    // tăng liên tục, phát hiện tick bị lỡ
  repeated DeviceSnapshot devices = 5;
}

message StateChange {    // PUSH → JournalWriter
  string device_key = 1;
  uint32 point_id   = 2;
  uint32 instance   = 3;
  bytes  old_words  = 4; // mảng uint16 little-endian
  bytes  new_words  = 5;
  uint32 flips      = 6; // số lần đổi trong cửa sổ debounce
  int64  utc_ms     = 7;
  int64  mono_ms    = 8;
  bool   clock_valid = 9;
}

message CommandEvent {   // PUSH → JournalWriter, ghi ngay với synchronous = FULL
  string command_id = 1;
  uint32 state      = 2; // ExecutionState
  uint32 effect     = 3; // inactive, awaiting_readback, awaiting_telemetry, observed, timed_out
  string detail     = 4;
  int64  utc_ms     = 5;
  int64  mono_ms    = 6;
}
```

- `seq` nhảy cóc: Manager ghi `system_event` (tick bị lỡ) và không tự dựng frame bù.
- Một `Tick` mốc 5 phút cho 60 thiết bị khoảng 60 × 70 × 12 byte ≈ 50 KB. ZeroMQ HWM đặt 10 tin cho mỗi SUB.
- Mã hóa `double` trong IPC, còn trên đĩa là float32 (trừ bộ đếm): việc chuyển kiểu làm ở `FrameCodec`.

### Định dạng frame

| Trường | Định dạng |
| --- | --- |
| `layout.series` | Mảng uint32 little-endian, mỗi phần tử là một `series_id`, đúng thứ tự trong `v` |
| `layout.codec` | Mảng uint8 cùng độ dài: 0 = float32, 1 = float64 |
| `frame.v` | Các giá trị nối liền, little-endian, theo `codec`; không có giá trị ghi quiet NaN (`0x7FC00000`, `0x7FF8000000000000`) |
| `frame.q` | NULL nếu mọi điểm `q = 0`; ngược lại 2 bit mỗi điểm, điểm i nằm ở bit 2·(i mod 4) của byte ⌊i/4⌋, đệm 0 |
| `frame.t` | Giây trong ngày UTC, 0..86.399, luôn chia hết cho 10 |
| Offset điểm i | Tổng kích thước điểm 0..i−1, tính sẵn khi nạp layout |

Quy tắc layout:

1. **Layout bất biến.** Mọi thay đổi về tập series của một (dev, tier) tạo layout mới, id tăng dần trong file.
2. **Thứ tự cố định:** điểm `site_fast` trước, rồi `normal`, rồi `slow`; trong mỗi lớp sắp theo (`point_id`, `instance`). Layout tier thấp vì vậy là tiền tố của layout tier cao, nên đọc một điểm `normal` dùng cùng offset cho mọi frame từ tier 2 trở lên.
3. **File ngày tự chứa:** khi mở file mới, HistoryWriter ghi lại bảng `device` và các layout đang dùng trước frame đầu tiên. Giải mã giá trị chỉ cần file ngày; tên điểm tra `series` và `point_def` trong history.db.
4. **Giới hạn:** tối đa 4.096 điểm mỗi layout (đủ cho EH12 36 PCS); vượt thì từ chối profile khi validator chạy.

### Trình tự khởi động

Manager:

1. Đọc cấu hình generation hiện hành; nạp Catalog, profile, alarm map.
2. Mở từng file, đặt PRAGMA, chạy `quick_check` cho history.db, journal.db, iec104.db và raw hôm nay. File lỗi: quarantine, tạo file mới, ghi `system_event`.
3. Kiểm tra `user_version`, chạy migration nếu cần (mục Phiên bản schema).
4. Đồng bộ `point_def` từ catalog bằng `INSERT OR IGNORE`. PointId đã có mà khác đơn vị hoặc kiểu là lỗi cấu hình: không ghi history cho điểm đó, mở alarm.
5. Nạp `series` và `device_ref` vào SeriesRegistry.
6. Mở raw hôm nay (tạo nếu chưa có), nạp layout; dựng lại Accumulator từ frame của bucket 5 phút và 1 giờ đang mở.
7. Đánh dấu lệnh chưa kết thúc là `expired`, lý do `reboot`.
8. Khởi động thread writer, QueryService, RetentionJob; sau cùng mới SUB `Tick`. Tick phát trước lúc này là khoảng trống.
9. Báo `READY=1` cho systemd. Nếu bước 2–6 lỗi không tự xử lý được thì chạy chế độ chỉ RAM và vẫn báo `READY`, để Runtime và Web không bị chặn.

Connector:

1. Mở outbox.db, `quick_check`, migration.
2. Nạp bộ đếm RAM: `COUNT(*)`, `MIN(created_utc)`, tổng byte.
3. SUB `Tick`, kết nối MQTT; khi có kết nối thì gửi gói mới nhất rồi gửi bù từ cũ đến mới.

Dừng (SIGTERM, OTA): ngừng nhận tick, commit bộ đệm frame và hàng đợi journal, checkpoint `TRUNCATE`, đóng connection. Giới hạn 10 giây (`TimeoutStopSec=15`).

### Xử lý lỗi

| Tình huống | Phát hiện | Hành động | Ghi nhận |
| --- | --- | --- | --- |
| File DB hỏng | `quick_check` lúc mở, hoặc `SQLITE_CORRUPT` khi chạy | Đóng, chuyển `quarantine/`, tạo file mới, chạy tiếp | `system_event`, alarm |
| Đĩa đầy | `SQLITE_FULL`, hoặc ngưỡng 15/10/5% | Dừng ghi theo bậc ở mục Retention | `system_event`, alarm theo bậc |
| `/data` read-only | `EROFS`, `SQLITE_READONLY` | Mọi writer chuyển chế độ chỉ RAM; Connector gửi thẳng không lưu | alarm |
| Commit chậm | Transaction > 30 giây | Giữ bộ đệm tối đa 3 phút, quá thì bỏ frame cũ nhất | `history_dropped` |
| `SQLITE_BUSY` | Reader giữ lock lâu | `busy_timeout = 2000`; writer không bao giờ chờ quá 2 giây, dời sang lần commit sau | `history_busy` |
| Hàng đợi journal đầy | Kích thước hàng đợi | Bỏ sự kiện mức thấp trước; audit và lệnh không bao giờ bị bỏ | `journal_dropped` |
| Tick bị lỡ | `seq` nhảy | Không ghi frame bù | `tick_missed`, `system_event` |
| Đồng hồ nhảy | `utc_s` lệch so với đồng hồ monotonic > 30 giây | Theo quy tắc ở mục Lịch lấy mẫu và ghi | `system_event` |
| Profile hoặc catalog lỗi | Validator chạy lại lúc khởi động | Bỏ profile lỗi; thiết bị vẫn poll và điều khiển nhưng không lưu history | alarm cấu hình |
| Migration lỗi | Transaction rollback | Giữ schema cũ nếu còn trong `compat_min`; nếu không thì quarantine | `system_event` |
| RAM sát ngưỡng | Vượt `MemoryHigh` (PSI/cgroup) | Thu cache SQLite về tối thiểu, tạm từ chối truy vấn Web | `system_event` |

### Cấu hình và giá trị mặc định

Các khoá nằm trong cấu hình JSON generation của Manager; Connector đọc domain `outbox` qua API cấu hình. Validator cấu hình từ chối bản lưu nếu tổng quota vượt 80% `/data`.

```json
{
  "history": {
    "raw":    {"keep_days": 60,  "quota_mb": 1000},
    "agg_5m": {"keep_days": 60,  "quota_mb": 600},
    "agg_1h": {"keep_days": 365, "quota_mb": 300},
    "energy_daily": {"quota_mb": 30},
    "commit_second": 5,
    "buffer_max_minutes": 3,
    "stale_after_polls": 2,
    "override": [
      {"device_key": "emu01", "point": "AC_P", "instance": 0, "class": "site_fast", "trend": 1}
    ]
  },
  "journal": {"quota_mb": 100, "queue": 4096, "batch_ms": 1000, "batch_max": 100, "debounce_ms": 5000},
  "iec104":  {"enabled": true, "keep_days": 10, "quota_mb": 150},
  "outbox":  {"keep_days": 60, "quota_mb": 600, "cycle_s": 120, "send_second": 10,
              "replay_per_s": 5, "inflight_max": 20, "zstd_min_bytes": 1024},
  "disk":    {"stop_raw_pct": 15, "stop_agg_pct": 10, "audit_only_pct": 5},
  "cleanup": {"local_time": "01:00", "batch_pause_ms": 50}
}
```

- Đổi `class` hoặc `trend` qua `override` có hiệu lực từ tick kế tiếp: SeriesRegistry cập nhật series, LayoutRegistry tạo layout mới, ghi `config_revision`.
- Giảm `keep_days` không xoá ngay; dữ liệu quá hạn mới được dọn ở lần chạy 01:00 kế tiếp.

### Chỉ số giám sát

Manager và Connector giữ các bộ đếm này trong RAM, trả qua API `/api/diag/storage`, ghi tóm tắt vào `system_event` mỗi ngày và gửi lên server trong gói chẩn đoán.

| Chỉ số | Ý nghĩa | Cảnh báo khi |
| --- | --- | --- |
| `history_commit_ms_p99` | Thời gian commit mỗi phút | > 200 ms |
| `history_dropped` | Frame bị bỏ | > 0 trong ngày |
| `history_busy` | Commit bị dời vì lock | > 10 trong giờ |
| `tick_missed` | Tick bị lỡ | > 6 trong giờ |
| `journal_dropped` | Sự kiện bị bỏ | > 0 trong ngày |
| `raw_days_kept` | Số ngày raw thực có | < `keep_days` vì quota |
| `outbox_count`, `outbox_oldest_utc` | Gói đang chờ, gói cũ nhất | Gói cũ nhất quá 1 ngày |
| `outbox_dropped_quota`, `outbox_dropped_age` | Gói bị xoá | > 0 |
| `group_bytes[nhóm]` | Dung lượng thật từng nhóm | > 90% quota |
| `data_free_pct` | Chỗ trống `/data` | < 15% |
| `emmc_write_gb_day`, `emmc_life_pct` | Lượng ghi và tuổi thọ eMMC | > 0,5 GB/ngày hoặc ≥ 70% |
| `sqlite_heap_bytes` | Heap SQLite mỗi tiến trình | > 80% soft limit |

### Thứ tự triển khai

Làm theo 9 giai đoạn; mỗi giai đoạn chỉ xong khi đạt điều kiện ở cột cuối. Giai đoạn 5 và 6 chạy song song sau giai đoạn 3; giai đoạn 7 cần giai đoạn 4.

| Giai đoạn | Nội dung | Cần trước | Xong khi |
| --- | --- | --- | --- |
| 1. Nền SQLite | Bản dựng SQLite ≥ 3.51.3 với cờ biên dịch ở mục PRAGMA; wrapper connection và PRAGMA; `DbHealth` (quick\_check, quarantine, `user_version`, migration) | — | Unit test mở, hỏng, migration đạt; kiểm thử "File hỏng" đạt |
| 2. Catalog và profile | `points.json` v1; schema JSON của profile, alarm map, bản đồ MQTT; validator chạy trong CI; profile cho inverter 103/160, meter 203, EH12 803/804 | — | Validator xanh; in được số series và MB/ngày cho 4 profile |
| 3. Tick và snapshot | `Normalizer`, `TickScheduler`, thông điệp `Tick` | 2 | Tick đúng mốc UTC ±50 ms suốt 24 giờ; không phát tick khi đồng hồ chưa hợp lệ |
| 4. History | SeriesRegistry, LayoutRegistry, FrameCodec, Accumulator, HistoryWriter, xoay file ngày, EnergyDaily | 1, 3 | Kiểm thử "Ghi bền vững", "Đồng hồ nhảy" và phần history của "Mất điện" đạt; raw 60 thiết bị ≤ 15 MB/ngày |
| 5. Journal | JournalWriter, AlarmMap, `command_log`/`command_state` theo ExecutionState | 1, 3 | Alarm mở/đóng đúng theo alarm map EH12; audit và lệnh không mất khi cắt điện |
| 6. Outbox | OutboxStore, MqttEncoder theo `schema`, gửi bù | 1, 3 | Kiểm thử "Mất kết nối 60 ngày" đạt; server giải mã đúng gói mẫu mỗi `schema` |
| 7. Truy vấn và retention | QueryService, API Web/CSV, RetentionJob, ngưỡng đầy đĩa, `/api/diag/storage` | 4 | Kiểm thử "Truy vấn nặng" và "Đầy đĩa" đạt |
| 8. IEC104 và OTA | Iec104Writer, quy tắc migration A/B, rollback | 4, 5 | Kiểm thử "Rollback OTA" đạt |
| 9. Nghiệm thu trên board | Chạy 7 ngày với 60 thiết bị giả lập, có tải Web | 1–8 | Toàn bộ bảng kiểm thử đạt; số đo thật thay vào bảng ước lượng |

## Kiểm thử nghiệm thu và câu hỏi mở

### Kiểm thử bắt buộc trước khi chốt thiết kế

| Kiểm thử | Cách làm | Đạt khi |
| --- | --- | --- |
| Ngân sách RAM | Chạy đủ 3 dịch vụ, 60 thiết bị giả lập, 24 giờ, có tải Web | RSS SQLite ≤ 16 MB, RAM trống ≥ 25% suốt thời gian chạy |
| Ghi bền vững | Mô phỏng 60 thiết bị × 80 điểm trong 7 ngày (tăng tốc thời gian) | Byte ghi eMMC ≤ 0,5 GB/ngày, transaction 60 giây ≤ 200 ms p99 |
| Mất điện | Cắt nguồn ngẫu nhiên 200 lần lúc đang ghi | Không file hỏng; mất tối đa 60 giây history; không mất gói outbox, audit, lệnh |
| Đầy đĩa | Làm đầy `/data` từng mức 15/10/5% | Đúng thứ tự dừng ghi, control và MQTT không gián đoạn |
| Mất kết nối 60 ngày | Tắt MQTT 60 ngày (tăng tốc), rồi bật lại | Outbox ≤ 600 MB, gửi bù đúng tốc độ, server không thấy gói trùng sai |
| File hỏng | Ghi đè ngẫu nhiên byte trong từng file | Quarantine đúng file, gateway khởi động bình thường |
| Rollback OTA | Lên phiên bản có migration, rollback về bản cũ | Bản cũ chạy được, không mất dữ liệu đã có |
| Truy vấn nặng | Gửi request phạm vi tối đa liên tục | Bị chặn đúng giới hạn, không ảnh hưởng ghi |
| Đồng hồ nhảy | Đổi giờ hệ thống ±1 ngày khi đang chạy | Không ghi mẫu khi clock không hợp lệ; journal vẫn đúng thứ tự theo `mono_ms` |

Thêm hai kiểm thử cho catalog: validator chạy ở mỗi build và phải chặn được PointId trùng hoặc đổi nghĩa; replay gói MQTT mẫu của từng `schema` UUID 803/804 qua bộ giải mã phía server.

Đo thêm để hiệu chỉnh con số: byte/dòng thiết bị thật trên raw (ước tính \~4 byte/giá trị + \~15 byte/dòng), thời gian `quick_check` của file lớn nhất.

### Câu hỏi mở cần anh/chị xác nhận

1. Phân vùng `/data` thực tế trên eMMC 8 GB là bao nhiêu? Thiết kế cần ≥ 3,5 GB.
2. Xác nhận catalog lõi v1: số PointId, lớp lưu mặc định, quy ước dấu của Q và của công suất tại PCC.
3. EVN có yêu cầu gửi bù dữ liệu IEC104 sau mất kết nối không? Nếu không, bỏ iec104.db.
4. Server có chấp nhận payload nén zstd và gói đến không theo thứ tự thời gian không?
5. Có cần xuất dữ liệu tại chỗ (USB, CSV) cho kỹ thuật viên không?
6. Giai đoạn 2: có muốn thêm deadband (chỉ lưu khi thay đổi vượt ngưỡng) hoặc nén khối BLOB cho raw để giảm thêm dung lượng không?
7. Gateway Linux có hỗ trợ AQUARIUS (701–750), SWH, STARGAZE (900–903), Outback (64111/64113) không?
8. Server có đọc số `schema` trong gói MQTT để giải mã UUID 803/804 theo phiên bản không?
