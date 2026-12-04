# Web UI

Frontend Vue 3, TypeScript, Vite, Vue Router và vue-i18n, kế thừa phần phù hợp của Aster ESP32. Node phục vụ build/test; artifact Web do Manager phục vụ. Hiển thị capability/port inventory từ API, không hard-code số tab RS485/Ethernet.

Cấu trúc `src/`, `public/` và dependency manifest được tạo khi triển khai frontend đã được duyệt. Thư mục hiện chưa có ứng dụng Vue.

## Mockup thiết kế (hiện có)

- [`mockup/index.html`](mockup/index.html) — một file HTML/CSS/JS thuần, mở trực tiếp bằng trình duyệt, không cần build hay backend. Dùng để chốt bố cục và luồng tương tác trước khi viết ứng dụng Vue.
- [`mockup/README.md`](mockup/README.md) — cách mở, phạm vi, những gì đã kiểm tra và giới hạn.
- [`docs/information-architecture.md`](docs/information-architecture.md) — research hãng, sitemap, quy ước UI và trạng thái từng màn hình.

Mockup **không phải** ứng dụng Vue và không phải bằng chứng tính năng đã triển khai. Mọi dữ liệu là mẫu từ profile `lab-2rs485-2eth`.
