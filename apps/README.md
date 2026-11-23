# Ứng dụng

Mỗi thư mục con tương ứng một executable/dịch vụ: `sbk-edge-runtime`, `sbk-edge-manager`, `sbk-edge-connector`, `sbk-edge-net-agent` và `sbk-edge-update-agent`. Entrypoint và composition root chọn dependency, cấu hình lifecycle và nối adapter với thư viện nghiệp vụ; phần dùng chung có contract rõ đặt trong `libs/` hoặc `platform/`.
