# Schema và wire contracts

Nguồn định nghĩa schema version hóa: hardware/config JSON Schema, IPC Protobuf, API OpenAPI và các contract telemetry/OTA khi được triển khai. G0.1 đã có `hardware.schema.json` (Draft 7); các schema IPC/API/OTA khác chưa triển khai.

Schema nguồn được review và version hóa; output generated nằm trong build directory. Không giữ nhiều bản schema nguồn cho cùng contract. Kiểm schema phải đi cùng semantic validation và policy compatibility.
