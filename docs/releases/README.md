# Release evidence

Manifest, checklist và tham chiếu kết quả build/test/QEMU/HIL của release thực tế. Ghi commit/toolchain/target/profile/hash và các gate còn thiếu. Binary/image/bundle đặt ngoài source repository, dẫn tới artifact store phù hợp khi có.

[Nghiệm thu G0.1 native](g0.1-native.md): build Debug/Release/ASan, hardware-config matrix, CLI và staging; chưa có image sản phẩm hoặc GitHub hosted CI.

[Đổi tên thành sbk-edge-linux](g0.1-rename.md): tên chính thức, public namespace/include/CLI, kiểm thử lại ba preset và checksum mới. Báo cáo G0.1 gốc giữ nguyên thông tin tại thời điểm trước đổi tên.

[Public include sbk_edge](include-layout.md): điều chỉnh cấu trúc header theo yêu cầu, giữ namespace và kiểm thử lại ba preset.

[G0.1 trên GitHub](g0.1-github.md): commit source, xác minh repo private và kết quả hosted CI Debug/Release thực tế.

[G0.2 bước 3 native](g0.2-step3-native.md): resolver/factory mock, 44 test mới và 90/90 mục CTest trên Debug/Release/ASan; chưa có hosted CI G0.2, registry hoặc runtime lab.

[G0.2 bước 4 native](g0.2-step4-native.md): profile/hash, registry/status/store/epoch, thêm 76 test và 166/166 mục CTest trên ba preset; checksum/source input archive và staging dependency mới. Chưa tích hợp runtime main hoặc có hosted CI bước 4.

[G0.2 bước 5 native](g0.2-step5-native.md): Runtime engine, startup/worker/heartbeat/queue/cleanup, thêm 37 test và 203/203 ba preset, ba profile UID 65534. Main validation chưa đổi; CLI lab/process signals thuộc bước 6.

[P1 RuntimeCore và variant native](p1-runtime-core-native.md): tách core/facade, gate production trước dependency fetch; 215/215 CTest Debug/Release/ASan, ba profile lab và 11 core tests UID 65534. Sửa startup cancellation race với regression tường minh; CLI checksum giữ nguyên, chưa có real backend/production daemon hoặc target/HIL.

[P2 CLI/process native](p2-runtime-cli-native.md): đóng G0.2 bước 6 native với run-lab/duration/signals, JSONL, bounded stdout, 218/218 CTest; thêm hai core shutdown regressions sau duyệt bổ sung. Ba profile lab, 13 core tests và 13 process case pass Release UID 65534; staging vẫn là development x86_64.

[G0.2 review R1–R4 native](g0.2-review-native.md): sửa FIFO check/open race, canonical selector, internal hash error; giảm copy/allocation, 227/227 ba preset, các nhóm Release UID 65534, source/artifact checksum và phép đo native có giới hạn.

[G0.2 trên GitHub](g0.2-github.md): commit 603bb32, repo private và Native Linux run 45150475461 success; log xác nhận 227/227 CTest trên cả Debug và Release.

[S1–S4 sau review lần hai native](g0.2-second-review-native.md): ưu tiên runtime fault khi output/stop chồng nhau, tên interface, lifecycle getter và collect theo key; mốc 252/252 Debug/Release/ASan. Source sau đó gộp vào bee60bf cùng T1–T8.

[T1–T8 sau review lần ba native](g0.2-third-review-native.md): giữ lỗi startup trước late cancellation, primary resolution đúng resource, bounded stdout mọi mode, heartbeat budget, status allocation và mapping. 280/280 Debug/Release/ASan, 159/159 TSan Clang 19.

[Chốt Git/CI S1–S4/T1–T8](g0.2-review3-github.md): source bee60bf, run 45175546186 success; cả bốn job hosted Debug/Release/ASan/TSan pass với tổng như native. Bổ sung checkpoint và SESSION, dùng lại local evidence source không đổi.
