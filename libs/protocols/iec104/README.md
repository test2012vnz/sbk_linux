# IEC104

Adapter lib60870-C dùng Linux HAL, phục vụ northbound IEC104, GI, telemetry, command và archive policy. Tách map SolarBK/EVN legacy/EVN 2026; không đồng nhất archive/replay IEC104 với MQTT outbox.

Target opt-in `sbk::edge::iec104` cung cấp ASDU telemetry và trạng thái EVN. Fixture LAN dùng cùng projection với Modbus và kiểm GI, periodic, phiên chậm cùng reconnect. [Đặc tả IEC104 northbound](../../../docs/architecture/iec104-northbound.md).

`SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB` build kho SQLite WAL/FULL và các bài kiểm archive/replay. ASDU lịch sử dùng timestamp lúc lấy mẫu và chỉ phát IOA 1–12. [Codec lịch sử và build storage lab](../../../docs/architecture/iec104-northbound.md#asdu-lịch-sử-iec1044a).
