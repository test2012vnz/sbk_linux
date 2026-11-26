# Architecture documents

Đặc tả service boundary, HardwareRegistry, config/command lifecycle, network và OTA contract khi được hoàn thiện. Ghi quyết định, tradeoff và dependency cùng gate kiểm chứng; kế hoạch tổng vẫn ở root.

[Contract tài nguyên phần cứng và HardwareRegistry](resource-registry-contract.md) chốt identity, resolve, required/optional, ownership, snapshot/lifetime và version/status. Contract v1.3 cập nhật theo bước 3–5: [backend mock](../development/mock-resource-backend.md), [registry/status](../development/hardware-registry.md) và [runtime lifecycle](../development/runtime-lab-engine.md). P2/bước 6 đã có [CLI/process signals](../development/runtime-lab-cli.md) và [nghiệm thu native](../releases/p2-runtime-cli-native.md).

[Bảo vệ phần mềm và deploy production](production-security.md) phân tách source/binary, quyền root, Secure Boot, mã hóa storage/OTA, key management và tiêu chí chọn board. Đây là đặc tả đề xuất, chưa có implementation hoặc kết quả nghiệm thu.

[RuntimeCore và build variant P1](../development/runtime-core-variants.md) mô tả core dùng dependency interface, facade lab và gate production chưa có backend thật. Việc tách component giữ registry/ownership/schema contract hiện tại; không làm thay đổi trạng thái nghiệm thu hardware hoặc security.

[Contract IPC chỉ đọc và threat model](ipc-contract.md) v1.3 kế thừa G0.3.1/[review](../development/ipc-contract-review.md). [A spike](../releases/g0.3.2a-zap-spike-native.md) xác nhận ZAP lifecycle; [B codec](../releases/g0.3.2b-codec-native.md), query và status subscription đã được chốt trong [G0.3 CP3 native/lab](../releases/g0.3-native.md). Đã có lab composition với Runtime; production/board admission vẫn là gate riêng.

[Thiết kế mở rộng service và OTA](service-evolution-ota.md) chốt common header/payload độc lập, version/capability negotiation, base PUB feed ổn định, release compatibility matrix và signed manifest. OTA mặc định rootfs A/B, migration theo owner và rollback cả software/data pair; app-only update có gate riêng. Đây là thiết kế đưa vào B/production plan, chưa là updater hoặc migration đã triển khai.

[Config owner dạng file — PL06.1](file-config-contract.md) chốt JSON/generation/binding, CAS, durability/recovery và saved/applied/confirmed. [PL06.2–5](../development/pl06-file-config-plan.md) đưa storage/schema/owner/factory reset và config IPC vào native lab. Field appliers và production thuộc các mốc sau.

[Schema và Config owner PL06.3](config-owner-contract.md), [addendum B](config-owner-v2-contract.md): site/network theo inventory, metadata 2/explicit upgrade/reader floor, bounded writer/leases và apply receipt model. [Technical owner](../development/config-owner.md)/[report B](../releases/pl06.3b-config-owner-native.md) ghi source/API và kết quả thực tế; chưa daemon/field applier/production.

[Factory reset PL06.4](factory-reset-contract.md): một API, factory/site classification, intent/epoch/floor3, owners/bindings và crash recovery đã triển khai theo [C1–C3](../development/pl06.4-factory-reset-plan.md). [Technical](../development/factory-reset.md)/[CP2 report](../releases/pl06.4-factory-reset-native.md) ghi native file/lab participant model; real purge/GPIO/boot A/B/production còn gate riêng.

[Manager config IPC PL06.5](manager-config-ipc-contract.md) đặc tả family riêng, role/projection, shared ZAP broker/context/ledger và delivery/receipt/freshness. [Technical native](../development/manager-config-ipc.md) mô tả Runtime observer và network participant lab theo [phạm vi D1–D4](../development/pl06.5-manager-config-ipc-plan.md).
