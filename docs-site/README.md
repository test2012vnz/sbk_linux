# SBK Edge Linux Docs

Site tài liệu tiếng Việt dành cho người mới, đi từ tổng quan đến kiến trúc, cây mã nguồn, bốn luồng vận hành và hướng dẫn thực hành. Frontend `web_ui/` và ảnh firmware có pipeline riêng.

Chạy trong `docs-site/` với Node.js và npm. Cài dependency cần truy cập registry hoặc cache npm có đủ package trong lockfile.

```sh
cd docs-site
npm ci
npm run docs:dev
```

Mở URL loopback do VitePress in. Để kiểm bản tĩnh đã build:

```sh
npm run catalog
npm run docs:build
npm run docs:preview
```

Output ở `.vitepress/dist/`. Serve output bằng HTTP local hoặc dùng preview. Tìm kiếm Local Search và Mermaid chạy với asset cục bộ của site sau build. Cấu hình mặc định dùng loopback.

`scripts/generate-catalog.mjs` quét Markdown trong `../docs/`, lấy H1 đầu tiên và cập nhật trang danh mục. Tìm kiếm toàn văn áp dụng cho các trang của site. Mục tài liệu gốc cho phép tìm theo tiêu đề và đường dẫn, rồi mở tệp tương ứng trong checkout. Chạy lại catalog khi nội dung `docs/` thay đổi.

Khi thêm trang hướng dẫn, cập nhật sidebar trong `.vitepress/config.mts` và dùng đường dẫn trong site cho liên kết dẫn đọc tiếp. Dùng code span để chỉ đường dẫn source trong repo. Các trang `flows/` minh họa cách kết nối giữa các component. Điều kiện build và bằng chứng theo profile vẫn tra ở tài liệu gốc.
