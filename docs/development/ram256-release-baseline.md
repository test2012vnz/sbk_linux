# Đo ngân sách RAM cho bản Release trên QEMU 256 MiB

Ngày 29/11/2026. Mục tiêu là đo Linux và hai ứng dụng nền hiện tại khi chạy cùng nhau, đồng thời xem hai cổng Ethernet bổ sung làm thay đổi RAM và số worker thế nào.

## Phương pháp

- QEMU x86_64, 2 vCPU và RAM guest 256 MiB. Linux boot từ image ext4 chỉ đọc, dùng BusyBox và các thư viện runtime cần cho ứng dụng. Đĩa ảo chứa binary để mẫu lúc boot không phải giữ cả binary trong initramfs. `/run` và `/tmp` dùng tmpfs 8 MiB mỗi mount. Manager lưu cấu hình trên đĩa ext4 ảo 64 MiB riêng. Swap tắt.
- Build hai target lab bằng preset `linux-release`. Từ source lab dựng hai bản riêng trong thư mục build với cùng compile flags và các thư viện Release. Fixture bật profile IPC 256 MiB và thêm workload polling. Runtime dùng adapter mock để resolve tài nguyên. Manager chạy ConfigOwner với file store của lab.
- Cả Runtime và Manager dùng cùng inventory vật lý trong mỗi lượt. Giữ 2 bus RS485, so sánh 2 và 4 Ethernet. Mỗi topology boot hai lần. Theo dõi Linux vừa boot, Manager chạy riêng, hai ứng dụng chạy rảnh và khi có tải. Lấy mẫu `MemAvailable`, PSS, PSS anonymous và số thread, với khoảng nghỉ 100 ms giữa mẫu.
- Tải dùng một tiến trình client riêng chạy một lần đọc Runtime snapshot và một lần đọc Manager desired network mỗi 250 ms, tổng 40 lần mỗi loại cho mỗi lượt. Client kiểm số lượng tài nguyên trong kết quả và hai tiến trình phải dừng sạch.

Lệnh build là `cmake --build --preset linux-release --target sbk-edge-ipc-lab sbk-edge-manager-config-lab`. Launcher cục bộ `bash build/ram256-release-qemu.sh` dùng kernel, BusyBox và QEMU đã có. Hash input, source của fixture, các mẫu thô và báo cáo số liệu nằm trong `build/evidence/ram256-release-baseline/`.

Hai lượt thử chuẩn bị dừng tại provision do giới hạn dung lượng đĩa. File store yêu cầu còn trống 16 MiB cộng dung lượng ước tính của lần ghi. Đã tăng đĩa dữ liệu ảo lên 64 MiB, giữ chính sách file store và RAM guest 256 MiB. Các log chuẩn bị có tên `pilot-*.log`.

## Kết quả

Release build hai target đạt. Smoke Manager nhiều tiến trình trên WSL đạt 1/1. QEMU 8.2.2, kernel 6.18.33.2, đạt **4/4 lượt**. Mỗi lượt hoàn thành đủ 40 snapshot và 40 desired network, không có OOM, swap bằng 0. Runtime dừng sạch với 0 busy, expired, reset và encoded buffer đang giữ. Manager cũng dừng với exit 0.

| Mốc | `MemAvailable` thấp nhất trong bốn lượt |
| --- | ---: |
| Linux đã boot, trước khi chạy app | 178.460 KiB (174,3 MiB) |
| Manager riêng | 178.460 KiB (174,3 MiB) |
| Runtime + Manager chạy rảnh | 177.332 KiB (173,2 MiB) |
| Runtime + Manager + client polling | **176.820 KiB (172,7 MiB)** |

Trong pha polling, PSS trung vị các lượt là **7,5–7,7 MiB** cho Runtime, **6,8–7,0 MiB** cho Manager và **5,8–5,9 MiB** cho client. PSS được chia theo số tiến trình đang dùng chung trang nhớ. Dùng số này để xem phần chi phí từng process và dùng `MemAvailable` cho ngân sách toàn guest.

| Runtime dưới tải | 2 Ethernet | 4 Ethernet | Mức tăng khi so cùng lượt |
| --- | ---: | ---: | ---: |
| Thread | 10 | 12 | 2 |
| PSS trung vị | 7.662–7.850 KiB | 7.802–7.881 KiB | 31–140 KiB |
| PSS anonymous trung vị | 1.388–1.392 KiB | 1.404–1.408 KiB | 12–20 KiB |

Hai worker Ethernet bổ sung có chi phí RAM nhỏ trong workload hiện tại. Chưa ưu tiên đổi kiến trúc worker để tiết kiệm RAM. Đo lại với I/O thật hoặc khi số worker tăng.

Guest báo `MemTotal=213356 KiB` (208,4 MiB). Dự trữ 25% tương đương **52,1 MiB**. Sau khi trừ khoản dự trữ từ mức 172,7 MiB thấp nhất, còn **120,6 MiB** để tham chiếu khi tích hợp dịch vụ trong lab. Khi chuyển sang OS và board đích, tính lại từ `MemTotal` và `MemAvailable` thực đo. [Dữ liệu từng lượt](../../build/evidence/ram256-release-baseline/summary.json).

## Giới hạn

Đây là baseline Linux tối giản với Runtime và Manager lab. Nghiệm thu image còn cần OS/BSP đích, các app và tải thực tế. So sánh PSS giữa các lượt có thể chịu ảnh hưởng thư viện dùng chung. Dùng mức `MemAvailable` thấp nhất trong tải, và giữ lại 25% `MemTotal` theo [tiêu chí dự án](../../packaging/buildroot/README.md#profile-ram-256-mib).
