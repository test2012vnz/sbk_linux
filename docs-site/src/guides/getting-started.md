# Bắt đầu build và kiểm thử

::: tip Sau khi đọc
Bạn sẽ chọn được môi trường chạy và một lệnh kiểm theo đúng phạm vi thay đổi. Site tài liệu chạy bằng Node, còn C++ dùng Linux host với CMake và Ninja.
:::

## Backend trên Linux

Cần toolchain C++20, CMake, Ninja, Python và các dependency đã khóa. Check `CMakePresets.json`, `dependencies.lock.json` và `docs/development/linux-build.md`. Ubuntu VMware của dự án dùng Noble userspace qua `bwrap`. Chuẩn bị đúng mount dependency và build mirror theo hướng dẫn VM trước khi gọi preset.

Ví dụ kiểm thay đổi khởi động Runtime từ root repo Linux đã chuẩn bị:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug --target sbk-edge-runtime-core-tests
ctest --preset linux-debug -R 'StartupBoundaries/' --no-tests=error
```

| Biến thể native | Preset | Dùng khi |
| --- | --- | --- |
| Debug | `linux-debug` | Kiểm target bị ảnh hưởng và behavior trong vòng phát triển. |
| Release | `linux-release` | Kiểm tối ưu hóa, warning và đặc tính bản Release theo phạm vi. |
| ASan/UBSan | `linux-asan` | Kiểm lỗi bộ nhớ và hành vi không xác định. |
| TSan | `linux-tsan` | Kiểm race bằng Clang 19 và runtime phù hợp, với build riêng. |

Ma trận bốn biến thể phục vụ checkpoint thích hợp. Lượt nhỏ dùng target và test trực tiếp. Chạy QEMU/board/HIL khi cần bằng chứng theo môi trường đó. Hướng dẫn chi tiết ở `docs/development/testing-checkpoints.md`, `docs/development/linux-build.md` và `KE_HOACH_BAN_GIAO_UBUNTU_VM.md`.

## Giao diện Web

Trong `web_ui/`, dùng các script đã khai báo:

```sh
npm ci
npm test
npm run dev
```

`npm run build` sinh bundle Web vận hành. Xem `web_ui/README.md` để nối HTTPS local hoặc chọn cấu hình mock tường minh trong lúc phát triển. Với site tài liệu, xem lệnh `npm run docs:dev` trong `docs-site/README.md`.

## Đọc tiếp

Đọc [quy trình đóng góp](./contributing.md) trước khi thay source.
