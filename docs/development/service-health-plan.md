# Health config apply và telemetry

Ngày 30/11/2026, người dùng duyệt bước tiếp theo sau provisioning/permission. Scope development native/QEMU 256 MiB, hai Ethernet WAN/LAN; tunnel, time service đầy đủ và cài OTA chưa triển khai trong bước này.

## Mục tiêu và thay đổi

- Thêm health event opt-in v1 vào Manager foreground, Runtime và Connector. Không dùng process sống hoặc counter applied lịch sử làm bằng chứng health hiện tại. Không đổi protobuf/IPC payload, polling/store schema hoặc map Modbus/IEC104.
- `apps/runtime/polling_apply.cpp`/header: quan sát response Manager và desired/active full version, ACK hiện tại, worker sống; mất Manager vẫn cho polling local chạy nhưng health degraded. Runtime snapshot health kiểm freshness/canonical PCC power, không biến stale/invalid thành GOOD. Dùng evaluator chung northbound và regression projection.
- `apps/connector/main.cpp`: health dựa RPC response hiện tại, projection đã nhận cùng epoch/revision/sequence, PCC quality và timestamp, archive faults/time validity. Không lấy `ipc_updates>0` làm bằng chứng kết nối còn sống. Reporting mặc định tắt để giữ CLI/test cũ; config service bật rõ `health_reporting`.
- `apps/manager/config_ipc_lab.cpp`: health owner/config/polling view và reset quiescent, giải phóng view trước emit. Không tuyên bố peer kết nối chỉ vì listener bind.
- `packaging/service/sbk-edge-supervisor.py`: optional per-service health component/timeout, validate stdout-only version/sequence/monotonic timestamp/checks/generation, không kéo dài proof bằng duplicate/log stderr. Tách ready startup với health vận hành. Tổng hợp generation-bound observed healthy window thành `trial_candidate`, reset khi restart/generation đổi/stale/fault/maintenance; đây chưa là confirm OTA, không tự ghi boot slot hay restart service chỉ vì health degraded. Required component/check thiếu phải fail closed. Timeout/queue/report/status có giới hạn, không heartbeat fsync lên eMMC.
- Native regression và shared gateway fixture/QEMU flag `--service-health`: chạy trên nền multi-UID đã có, thử Manager còn sống nhưng SIGSTOP, Runtime stall → Connector INVALID, restart/recovery và reset/reboot. Giữ startup/reset, quality, WAN deny/LAN gate, memory gate.

## Tương thích và giới hạn

Chế độ không khai báo health giữ behavior/event cũ; status thêm trường optional có version. Reporter/check v1 cho phép thêm check boolean bounded; check bắt buộc của component không được thiếu. Generation đổi làm mất thời gian healthy tích lũy; fallback phục vụ được nhưng config_current false. Scope telemetry health ban đầu là PCC `active_out_kw`, không chứng minh mọi point hoặc mọi thiết bị đều khỏe; evaluator có thể nhận tập metric khác khi policy bổ sung. UTC/retention và archive liveness chỉ quan sát contract hiện tại, chưa là time service/health confirmation OTA sản phẩm.

## Checkpoint

CP0 unit freshness/quality, generation/timeout/sequence validation và focused Runtime/Connector process. CP1 fault process có degraded/restored và không false green khi fallback hoặc heartbeat mất. ASan/TSan cho boundary/lifetime bị sửa; CP2 full Debug một lần khi source ổn, ARM64 Release/package và QEMU hai boot/đa UID/256 MiB/hai Ethernet. Chỉ mở rộng test khi kết quả/đổi source cần thiết. Đồng bộ technical và SESSION cùng thay đổi, không sửa source/runner khi nó đang build/chạy. Không commit/push hoặc nhận CI cũ cho source mới nếu chưa thực hiện.

## CP0/CP1

Evidence `build/evidence/service-health-native/`. CP0 đầu **4/4**, 70,13 giây; CP1 **7/7**, 122,88 giây, gồm regression Connector cũ và multi-UID baseline. ASan/UBSan **7/7** (79,24 giây), Clang19 TSan **7/7** (78,22 giây), halt-on-error. Đây là baseline trước addendum scope dưới đây, không là kết quả source cuối.

Review bổ sung bắt buộc scope typed giữa Manager polling view → Runtime active full config → Connector capture epoch/revision. Không chỉ cộng ba trạng thái healthy độc lập. Scope mismatch/future/duplicate/malformed không extend proof; key/sequence/generation/maintenance làm mất observed window. Connector application Error không giữ connected proof; evaluator reject monotonic âm/cực biên trước phép trừ. Regression source binding mới **4/4**, 71,44 giây (`scope.log`). ARM64 Release build đạt. Kết quả source cuối ở CP2 dưới đây.

## CP2 native trên source cuối

Full Debug **928 đạt, 1 skip trên 929**, không failure, **267,83 giây** (`cp2-debug.log`). Skip là credential-store lab opt-in ngoài scope. ASan/UBSan **6/6**, **78,58 giây**; Clang19 TSan **6/6**, **77,05 giây**, strict halt-on-error (`asan-scope.log`, `tsan-scope.log`). Hai unit TelemetryHealth, health contract/process và hai Connector regression được chạy trên source có scope typed và biên clock cuối; regression PollingApply đã đạt trong baseline sanitizer 7/7 và full Debug cuối, không nhận full matrix sanitizer mới.

QEMU r1 đã qua fault trong guest nhưng master ngoài guest hết hạn 90 giây trước pha boot_live; guest sau đó chờ GI ngoài guest không đến. Lưu failure ở `qemu-r1.log` và evidence r1, không coi là pass. R2 chỉ tăng host master startup wait của `--service-health` lên 180 giây; giữ timeout health/RPC/freshness/quality/RAM và watchdog QEMU 300 giây mỗi boot.

## CP2 QEMU và kết luận

`build/evidence/qemu-arm64-service-health-256mib-r2/` đạt **2/2 boot, 19 pha (12+7)** trên ARM64 Release Cortex-A53/TCG, RAM **256 MiB**, đúng hai Ethernet WAN/LAN, các service chạy UID riêng như checkpoint provisioning. Guest test **99,898 giây** boot đầu và **26,269 giây** boot sau, exit 0 cả hai; master ngoài guest đọc **2,5 kW/quality 0** mọi pha có publish phase.

- Cố ý SIGSTOP Manager: heartbeat hết hạn, Runtime manager_connected false, candidate bị thu hồi; process Manager/Runtime/Connector không bị restart bởi health. Sau resume không tái sử dụng window cũ.
- SIGSTOP Runtime: Connector health mất freshness/connection proof, IEC104 GI nhận **INVALID**; kill/restart Runtime khôi phục snapshot/scope mới rồi tích lũy lại window. Đây là fault probe trước boot_live, ngoài 19 pha telemetry ổn định.
- **17 pha** normal có health healthy/candidate true/scope khớp và đủ stable window test **500 ms**; **2 pha** fallback confirmed vẫn phục vụ 2,5 kW nhưng degraded/config_current false/generation inconsistent/candidate false. Mặc định supervisor **5000 ms** là giá trị phát triển, chưa chốt probation OTA sản phẩm.
- WAN deny/down/up, LAN gate mất/khôi phục và hai reset đạt. Maintenance thu hồi candidate, site/polling cùng epoch mới/revision **1**, identity giữ nguyên sau reset và reboot. Boot ID đổi. Scope Manager config epoch/generation/revision bằng Runtime; Runtime epoch/revision bằng Connector ở các quan sát healthy.
- Không swap/OOM, giữ RAM gate. Min sampled MemAvailable **98.784 KiB**; max sampled PSS Manager/Runtime/Connector/supervisor **7.811/7.252/5.797/14.035 KiB**. Số đo 19 điểm trong scenario, không là hard reservation/maximum fleet.
- Checksum hai tarball và **235 source/package input** hiện hữu sau scratch cleanup khớp source. `qemu-verification.json`, log native, input source snapshot và package checksums giữ ở native/QEMU evidence. Không sửa runner/source đang chạy.

Scope health development hoàn tất. Chưa commit/push/hosted CI cho source mới. Không tự cài OTA/confirm slot, không chốt board/HIL, full time service, suspend probation, storage performance hoặc mọi control/network receipt. Tính năng candidate còn phải bind job/release/slot/boot attempt/migration và policy trước dùng cho OTA thật. Bước kế tiếp theo roadmap là time service/UTC-RTC-NTP, rồi tích hợp OTA. Tunnel tiếp tục hoãn.
