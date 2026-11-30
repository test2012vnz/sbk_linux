# Schema và wire contracts

Nguồn định nghĩa schema version hóa: hardware/config JSON Schema, IPC Protobuf, API OpenAPI và các contract telemetry/OTA khi được triển khai. G0.1 đã có `hardware.schema.json` (Draft 7); các schema IPC/API/OTA khác chưa triển khai.

Schema nguồn được review và version hóa; output generated nằm trong build directory. Không giữ nhiều bản schema nguồn cho cùng contract. Kiểm schema phải đi cùng semantic validation và policy compatibility.

[`device-modbus-read-v1.schema.json`](device-modbus-read-v1.schema.json) định nghĩa profile read-only FC03 cho thiết bị Modbus RTU. Các ràng buộc về catalog, instance, offset và block chồng lấn được kiểm tại [loader profile](../libs/profiles/README.md#modbus-rtu-profile-v1).

[`device-modbus-read-v2.schema.json`](device-modbus-read-v2.schema.json) định nghĩa profile FC04, kiểm device code và hai format unsigned có sentinel all-ones. Loader chọn schema theo `schema_version`. [Contract v2](../libs/profiles/README.md#modbus-rtu-profile-v2).

[`device-modbus-read-v3.schema.json`](device-modbus-read-v3.schema.json) mô tả FC04 TCP và mapping integer có dấu hoặc không dấu với miền engineering tùy point. [Contract v3](../libs/profiles/README.md#modbus-tcp-profile-v3).
