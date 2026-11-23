# Kiểm thử

Phân loại theo mục đích: `unit`, `golden`, `integration`, `scenarios`, `qemu`, `hil`, `e2e`, `fixtures`. Cùng source/contract/scenario dùng lại giữa host, guest và target. Ghi tách evidence local/CI/QEMU/HIL.

Fixture lab hợp lệ dùng nguồn ở `configs/lab/`, không copy thành nhiều bản nguồn. Fixture sai/biên phục vụ test ở `tests/fixtures/`.

Tại G0.2 bước 5 có 45 test config, 44 test mock, 76 test registry/profile/status/store/epoch, 37 test runtime/worker/probe và một nhóm CLI Python gồm 8 tình huống; mỗi preset có 203 mục CTest. Target `sbk-edge-runtime-tests` kiểm real thread, startup gate, queue/heartbeat, cancellation và cleanup. Xem [technical runtime](../docs/development/runtime-lab-engine.md) và [nghiệm thu bước 5](../docs/releases/g0.2-step5-native.md).

Integration có process signals/CLI lab từ P2; QEMU/HIL vẫn là khung cho đợt sau. Các báo cáo trước giữ kết quả lịch sử, không đại diện cho source hiện tại.

P1 thêm 11 test RuntimeCore trong executable riêng không link lab/mock/Linux backend, cùng một nhóm build-variant-contract gồm 6 case Python chạy CMake configure/graph thật. Tại mốc P1 có 215/215 mục CTest pass Debug/Release/ASan; ba profile lab và 11 test core pass Release với UID 65534. Có regression tái hiện cancellation ngay trong worker observation để không phân loại nhầm thành initialization_failed. Xem [core/variant](../docs/development/runtime-core-variants.md) và [nghiệm thu P1](../docs/releases/p1-runtime-core-native.md).

P2 thêm hai core shutdown regressions và nhóm runtime-lab-process với 13 Python unittest; mốc P2 đạt 218/218 CTest cả ba preset. Có test-only main build không có lab define/link để kiểm guard; không install artifact đó. Xem [CLI/process](../docs/development/runtime-lab-cli.md) và [nghiệm thu P2](../docs/releases/p2-runtime-cli-native.md). Process fault injection cho genuine runtime failure chưa có; fault preservation được kiểm qua core unit tests.

Sau review R1–R4, tổng hiện tại là 227/227 CTest pass Debug/Release/ASan. Thêm 5 file-input unit test và 4 canonical-selector case; validation Python có 9 case, runtime-process có 15, build-variant có 6. File-input kiểm nonregular rejection/FD cleanup/size bounds; process thêm regular/FIFO replacement và child-private OpenSSL hash-failure propagation. Release UID/GID 65534 pass 5 file-input, 13 core, 3 profile, 9 validation và 15 process case. Xem [technical fixes](../docs/development/file-input-and-review-fixes.md) và [nghiệm thu review](../docs/releases/g0.2-review-native.md).
