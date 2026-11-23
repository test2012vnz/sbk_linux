# Session phát triển sbk-edge-linux

Ngày cập nhật: 23/11/2026. File bàn giao để tiếp tục công việc giữa các phiên; cập nhật sau mỗi checkpoint hoặc thay đổi quyết định, không ghi từng tool call. Đọc cùng [AGENTS.md](AGENTS.md), [kế hoạch tổng](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) và technical docs của component trước sửa code.

## Trạng thái hiện tại

G0.2 library/native/lab đã hoàn thành cùng review R1–R4, S1–S4 và T1–T8. Linux host/WSL2 dùng C++20/CMake, public include `sbk_edge/`, namespace `sbk::edge`; firmware đa board lấy inventory từ hardware profile. CLI có validation và run-lab/duration/SIGINT/SIGTERM. Production configure vẫn bị chặn vì thiếu real backend/bootstrap.

Local checkpoint CP3 mới nhất: Debug/Release/ASan 280/280 mỗi preset; TSan Clang 19 159/159; Release UID/GID 65534 pass 277 C++ test, 13 validation, 16 process case và ba profile lab. [Nghiệm thu T1–T8](docs/releases/g0.2-third-review-native.md) có source/artifact/evidence/checksum.

## Các bước đã làm

| Mốc | Kết quả | Nơi lưu chi tiết |
| --- | --- | --- |
| Khảo sát và kế hoạch | Kế thừa Aster ESP32, đa board; thiết kế WAN/LAN, IPsec, northbound Modbus/IEC104 và OTA; chọn công nghệ lõi | Kế hoạch tổng mục 3–19 và `docs/architecture/` |
| Tên và cấu trúc | Chốt sbk-edge-linux, cây repository, public include sbk_edge và rule duyệt trước chỉnh source | `docs/development/repository-layout.md`, `AGENTS.md` |
| G0.1 | CMake/native dependency, hardware schema/loader/validator, fixture đa inventory và CLI validation | `docs/releases/g0.1-native.md`, `g0.1-rename.md`, `include-layout.md` |
| G0.2 bước 1–4 | Resource contract, mock resolver/catalog/lease, profile hash/epoch, immutable registry/status/store và revision | `docs/development/hardware-registry.md`, `mock-resource-backend.md` |
| G0.2 bước 5, P1 | Worker/queue/probe/heartbeat, lifecycle và cleanup; tách RuntimeCore khỏi concrete backend, gate production | `docs/development/runtime-lab-engine.md`, `runtime-core-variants.md` |
| P2 | Runtime lab CLI, JSONL, duration, signal bridge, bounded stdout và process integration; sửa shutdown race đã duyệt | `docs/releases/p2-runtime-cli-native.md` |
| Review R1–R4 | Descriptor-pinned input chống FIFO race, canonical selector, hash failure đúng internal error, giảm copy/allocation | Source 603bb32; `docs/releases/g0.2-github.md`, hosted Debug/Release 227/227 tại mốc đó |
| Review S1–S4 | Giữ runtime fault khi output/stop chồng nhau, bảo toàn genuine probe fault, chặn interface sai, lifecycle getter và collect theo key | `docs/releases/g0.2-second-review-native.md`, 252/252 local ba preset |
| Review T1–T8 | Stdout mọi mode, đúng fatal resolution, startup fault trước late cancellation, heartbeat budget, status allocation, mapping và sanitizer CI | `docs/releases/g0.2-third-review-native.md`, 280/280 local ba preset, 159/159 TSan |
| Quy trình checkpoint | Vòng nhỏ focused; full matrix ở milestone, dùng lại evidence khi input không đổi | `docs/development/testing-checkpoints.md` |
| Kế hoạch tiếp theo | G0.3 IPC chỉ đọc: contract → codec → query → bootstrap/subscription → CP3 | `docs/development/g0.3-ipc-plan.md`; chưa duyệt source |

## Git và checkpoint đã chốt

Đã push S1–S4/T1–T8 cùng tài liệu checkpoint/session vào main bằng commit [bee60bf](https://github.com/test2012vnz/sbk_linux/commit/bee60bf2e45b9416b6ad94da2d72f5129f411572), 54 file. Baseline trước push là 2860d471e91acadca8cc6b9f36896647b22d76de; repo private, push thường không force. Cả 73 committed source input khớp snapshot native.

[GitHub run 45175546186](https://github.com/test2012vnz/sbk_linux/actions/runs/45175546186) completed/success trên đúng bee60bf: Debug/Release/ASan 280/280 mỗi job, TSan 159/159. Đã kiểm API và log bốn job; [báo cáo Git/CI](docs/releases/g0.2-review3-github.md) lưu số liệu/checksum. Đây là CP3 đã chốt; không chạy lại local matrix khi chỉ bổ sung Markdown. Commit tài liệu kết quả sau source dùng `[skip ci]`, giữ source nguyên byte.

Source snapshot local mới nhất: 73 source/build/schema/fixture/workflow input, aggregate SHA-256 `d7cb6f7a0ab76011ec778f6f6af43ebbbcdd67eea4f11676bf200c315f5e57aa`. Evidence local `build/evidence/t1-t8/manifest.json` và stage `build/g0.2-review3-native-stage/` được ignore; không đưa build/cache/binary/log hoặc credential vào Git.

## Quyết định giữ cho phiên sau

- Mọi sửa source/test/schema/build/dependency phải có kế hoạch và người dùng “duyệt” đúng scope. Đã duyệt S1–S4/T1–T8; chưa duyệt source IPC G0.3 hoặc tự động phân mức CI mới.
- Mỗi đợt code cập nhật technical docs tương ứng; SESSION tóm tắt không thay đặc tả component hoặc report nghiệm thu.
- CP0 chỉ incremental build/focused test; CP1 kiểm component; CP2 tích hợp; CP3 chốt milestone. Không lặp full matrix sau chỉnh Markdown hoặc khi source/test input không đổi.
- Lab/mock không phải production, không fallback từ driver thật sang mock. Consumer dùng immutable envelope, không mở thêm bus owner.
- Chưa có field I/O, northbound protocol server, Web/API, SQLite owner, IPsec/OTA thực thi hoặc QEMU/board/HIL evidence. Không deploy/flash khi scope chỉ host.

## Việc tiếp theo và backlog

Bắt đầu bằng G0.3.1: chốt contract IPC read-only, bootstrap/resync, deadline/boot identity, bound và quyền peer. Sau đó trình phạm vi source G0.3.2–G0.3.4 để duyệt. Chưa tự thêm libzmq/cppzmq/Protobuf vào build.

O23/C2–C5, entropy retry production, OS file-input leaf separation và tách mock-specific binding khỏi domain còn backlog/gate riêng. Xem đối chiếu A–E và production plan; không tự mở rộng review sửa code chỉ vì đổi session.

## Mẫu cập nhật ở checkpoint sau

Ghi ngày, mục tiêu/scope đã duyệt, file/component thay đổi, checkpoint CP0–CP3, source commit/hash, lệnh và kết quả test thực tế, technical docs/evidence, commit/CI, phần còn mở và bước tiếp theo. Giữ bảng lịch sử gọn, đưa chi tiết vào report riêng; không ghi secret/token hoặc raw log chứa thông tin nhạy cảm.
