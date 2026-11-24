# IPC

G0.3.2B đã có `sbk::edge::ipc`: DTO/codec Protobuf Runtime read v1, bounded parse/encode, projection immutable view và pure clock/age/deadline/feature negotiation. [Technical codec](../../docs/development/ipc-codec.md) mô tả public API dưới `include/sbk_edge/ipc/`; [CP1 native](../../docs/releases/g0.3.2b-codec-native.md) ghi kết quả/hashes. Domain/core không phụ thuộc generated header hoặc Protobuf/ZeroMQ.

Schema nguồn trong `schemas/ipc/common/v1/` và `runtime_read/v1/`, generated/descriptor trong build; tag/type được kiểm bằng golden hex và descriptor baseline. Chỉ Hello/GetSnapshot/GetServiceStatus và full Snapshot/ViewUnavailable; không có control/config/OTA operation. Decode thành công còn cần trusted clock/session/role/cursor/freshness admission trước sử dụng.

G0.3.3–4 đã được duyệt và bổ sung target `sbk::edge::ipc_transport`: ROUTER/DEALER query, ZAP/role, session/deadline/clock, bounded mailbox, process encoded ledger; PUB/SUB bootstrap/resync và immutable consumer view có freshness admission. Xem [technical query](../../docs/development/ipc-query-transport.md), [status subscription](../../docs/development/ipc-status-subscription.md) và [CP2 G0.3.4](../../docs/releases/g0.3.4-status-native.md). `sbk-edge-ipc-lab` là composition development riêng; CLI `sbk-edge-runtime` hiện không link IPC. Module/lab mới chưa có install rule, production/OTA/target còn gate riêng.

**G0.3 đã chốt CP3 native/lab** sau R1–R6/O1–O2; [báo cáo cuối](../../docs/releases/g0.3-native.md) ghi coverage/checksums và phần chưa kiểm. Feature IDs baseline là `snapshot.full`, `service_status.read`, `status.subscribe`, chung public catalog và transport; không có alias prefixed tự động. Bước kế tiếp Config owner chưa được triển khai trong module này.
