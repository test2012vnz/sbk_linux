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

[G0.3.2A CURVE/ZAP auth spike native](g0.3.2a-zap-spike-native.md): standalone libzmq/libsodium pin, Z01–Z08 đạt CP1 ở UID 0 và 65534; xác nhận raw missing/unbind fail-open và controller chờ listener CLOSED trước REP close. Chưa có codec/transport tích hợp Runtime, CI spike hoặc board/HIL.

[G0.3.2B schema/codec native](g0.3.2b-codec-native.md): common/runtime read proto, DTO/bounded codec/projection/pure compatibility-time validators, 38 C++ Debug và sanitizer cases; golden/descriptor/generator gates và variant smoke. Sửa mixed-ASan Protobuf ABI, ghi giới hạn GCC upstream UBSan; chưa có socket/Runtime composition hoặc OTA mới.

[G0.3.3 query IPC native](g0.3.3-query-native.md): ROUTER/DEALER, ZAP/User-Id/role, endpoint/clock/session/deadline, byte ledger và lab composition; CP2 full Debug 339/339 trước review cuối, bản cuối 20 query cases pass Debug/ASan/TSan/Release nonroot cùng process integration. Pressure full-size/32 context, CURVE overhead fix và evidence reuse ghi riêng; PUB/subscription/target/production còn gate sau.

[G0.3.4 status subscription native](g0.3.4-status-native.md): PUB/SUB cùng cache/cursor query, consumer bootstrap/resync/freshness, status-role gate và hai listener đóng trước ZAP. CP2 Debug 372/373 rồi sửa một assertion harness và focused 2/2 pass; status 31 và query 20 được kiểm trên Debug/ASan/UBSan/TSan/Release nonroot theo phạm vi reuse ghi rõ trong báo cáo. Process và query hai chiều giữa artifact G0.3.3/G0.3.4 đạt; chưa CP3/CI/target hoặc OTA.

[Chốt G0.3 native CP3](g0.3-native.md): R1–R6/O1–O2 đã sửa, Debug coverage 386 qua các checkpoint, Release/ASan 386/386, TSan 220/220; nonroot query/status/process, foreign UID và query cohort đạt. Source 131 input/hash/archive cùng frozen Release lab; kết quả publication ghi riêng bên dưới, chưa target/production hoặc OTA.

[Publication Git/CI G0.3](g0.3-github.md): a725eb3 đã push, run 45421533819 completed/success đúng source commit. Debug/Release/ASan mỗi job 385 pass +1 optional compiler-probe skip trong inventory 386; TSan 220/220, không skip. Giữ source snapshot CP3 và quyết định config file; không commit UI hoặc build/cache/credential.

[PL06.2 file config store native](pl06.2-file-config-native.md): CP2 Debug full 441/441; Release/ASan file_storage 55/55, nonroot 54 C++ và 3 process scenario, foreign UID denial. Source 142 input, manifest/archive; chưa Config owner/reset/IPC write, hosted CI mới hoặc target/power-cut.

[PL06.3A site/network validation native](pl06.3a-site-config-native.md): hai schema/typed bundle, inventory binding và bounded validation/normalization; CP2 full Debug 494/494, Release/ASan component 53/53, hardware/profile smoke. Source 154 input/manifest/archive; scope native validator, owner/apply/reset còn sau.

[PL06.3B Config owner native](pl06.3b-config-owner-native.md): audited metadata 2/explicit upgrade, bounded Config owner và apply receipt model. CP2 full Debug 544/544, Release/ASan 35 owner +57 storage, TSan 35 owner; process/nonroot đạt, source 169 input/manifest/archive. Chưa commit/push/CI PL06 hoặc daemon/field apply/reset/production.

[PL06.4 factory reset native](pl06.4-factory-reset-native.md): C1–C3 hoàn thành với file backend thật và lab participant model; store3/epoch/intent/recovery, one owner API. Full Debug599 trước publication fix, final owner56/process +541 case reused; Release/ASan56+90, TSan56 và nonroot/cohort B đạt. Source183 inputs/archive/manifest, chưa real purge/GPIO/boot A/B/production hoặc commit/push PL06.

[PL06.5 Manager config IPC native](pl06.5-manager-config-native.md) ghi wire, auth dùng chung với Runtime, process lab, apply receipt, reconnect và checkpoint kiểm thử.

[Publication PL06 trên GitHub](pl06-github.md) ghi commit gốc, bản sửa AVX-512 trong GCC sanitizer và checkpoint bốn job đã đạt trên `main`.
