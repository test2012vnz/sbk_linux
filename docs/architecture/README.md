# Architecture documents

Đặc tả service boundary, HardwareRegistry, config/command lifecycle, network và OTA contract khi được hoàn thiện. Ghi quyết định, tradeoff và dependency cùng gate kiểm chứng; kế hoạch tổng vẫn ở root.

[Contract tài nguyên phần cứng và HardwareRegistry](resource-registry-contract.md) chốt identity, resolve, required/optional, ownership, snapshot/lifetime và version/status. Contract v1.3 cập nhật theo bước 3–5: [backend mock](../development/mock-resource-backend.md), [registry/status](../development/hardware-registry.md) và [runtime lifecycle](../development/runtime-lab-engine.md). P2/bước 6 đã có [CLI/process signals](../development/runtime-lab-cli.md) và [nghiệm thu native](../releases/p2-runtime-cli-native.md).

[Bảo vệ phần mềm và deploy production](production-security.md) phân tách source/binary, quyền root, Secure Boot, mã hóa storage/OTA, key management và tiêu chí chọn board. Đây là đặc tả đề xuất, chưa có implementation hoặc kết quả nghiệm thu.

[RuntimeCore và build variant P1](../development/runtime-core-variants.md) mô tả core dùng dependency interface, facade lab và gate production chưa có backend thật. Việc tách component giữ registry/ownership/schema contract hiện tại; không làm thay đổi trạng thái nghiệm thu hardware hoặc security.
