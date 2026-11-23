# Điều chỉnh public include thành sbk_edge

Ngày thực hiện: 23/11/2026. Đây là điều chỉnh theo yêu cầu người dùng trong phạm vi đợt đổi tên đã duyệt.

## Cấu trúc hiện tại

```text
libs/domain/include/sbk_edge/domain/
  diagnostic.hpp
  hardware.hpp

libs/config/include/sbk_edge/config/
  hardware_loader.hpp
```

Cập nhật các `#include <sbk_edge/...>` ở public config header, loader implementation, runtime CLI và unit test. CMake tiếp tục include root của từng module; target/alias không đổi. Namespace vẫn là `sbk::edge`, executable vẫn là `sbk-edge-runtime`.

Các quy ước trong AGENTS, hướng dẫn module/platform và kế hoạch v0.15 đã đồng bộ. Thư mục cũ chỉ được xóa khi rỗng. Báo cáo G0.1 và đổi tên trước đó giữ nguyên; bản sao ba artifact trước điều chỉnh ở `build/evidence/pre-include-layout/`.

## Kiểm chứng

| Nhóm | Kết quả |
| --- | --- |
| Debug | Build và 46/46 mục CTest pass |
| Release | Build và 46/46 pass |
| ASan/UBSan | Build và 46/46 pass |
| Cấu trúc public include | Ba header ở prefix mới, code không còn include theo prefix hai tầng |
| Release/staging đã strip | SHA-256 giống hệt lần build trước điều chỉnh include |

Bộ nghiệm thu vẫn là 45 unit test và một nhóm CLI với 8 tình huống; không thêm testcase chỉ để phản chiếu cách đặt thư mục.

Source content hash 25 file: `26415c546c49cd1c41944787f11b0b2e3c4004d0d07df2af21ebfac9c1843701`.

| Artifact | SHA-256 |
| --- | --- |
| Debug | `b38c81f25811a5fbcc564bfe7c79b7e6bae496152eb979644f31b8ba4889891c` |
| Release | `39ec570aba1156e310c08fac42cd4cbdf8edf30daede5cc11d9215e5067ac37a` |
| Staging đã strip | `8eaf735b82978a07a23a09ac1269646ffa317095ae487ba7befb7c8d410e381c` |

Manifest cục bộ: `build/evidence/sbk-edge-include-layout-manifest.json`; log: `build/<preset>/ctest-include-layout.log`. Source chưa commit/push tại thời điểm ghi evidence. Chưa chạy hosted CI, QEMU hoặc board; chức năng vẫn là validation config trên Linux x86_64.

[Hướng dẫn build](../development/linux-build.md), [cấu trúc repository](../development/repository-layout.md), [evidence trước điều chỉnh](g0.1-rename.md).
