# Time service UTC/RTC/NTP

Ngày 30/11/2026. Người dùng duyệt bước time service sau health. Tiếp tục QEMU ARM64 256 MiB/hai Ethernet WAN/LAN; tunnel và OTA install hoãn, không đổi clock/RTC hoặc daemon NTP của máy phát triển.

## Scope và ownership

Chronyd là owner duy nhất điều chỉnh CLOCK_REALTIME/NTP; boot platform và rtcsync của chronyd sở hữu seed/ghi RTC. Không cho Runtime/Connector hoặc nhiều handler tự set clock. Manager chứa coordinator time read-only trên worker riêng, lấy kernel clock, trạng thái chrony tracking và RTC read adapter theo hardware config. Snapshot immutable có boot-local epoch/generation/sequence, sampled/valid-until monotonic và UTC optional. File JSON versioned là desired policy; không ghi heartbeat xuống storage.

Coordinator phân biệt unavailable/unsynchronized/acquiring/synchronized/holdover/rtc/discontinuous, không suy NTP khỏe từ năm UTC hợp lệ hoặc RTC đơn thuần. Chrony evidence có giới hạn tuổi nguồn/sai số; holdover bounded; RTC chỉ được phép cấp validity khi deployment explicitly trust calibration/battery và khớp system clock. Clock jump, MONOTONIC/BOOTTIME discontinuity, sample lỗi hoặc policy sai thu hồi validity và bắt tái ổn định. Deadline/control vẫn monotonic; múi giờ không đổi UTC. Dữ liệu lịch sử gốc không sửa timestamp khi đồng bộ lại.

## Component và cách làm

1. `libs/time/` C++20 core policy/state machine/parser CSV tracking và snapshot JSON; `platform/linux/` read-only clock/RTC/chronyc adapter. Chronyc dùng posix_spawn fixed argv, không shell, deadline/output limit, không chờ subprocess dưới state lock. Thiếu executable/RTC/daemon trả unavailable, không mock fallback.
2. Manager optional time policy/worker/router; `manager.time.read.v1` feature qua ZeroMQ family hiện tại, protobuf additive tag 56/57, role read riêng, không control RPC mới. Codec/budget/correlation/negotiation và regression/golden descriptor đi cùng. Consumer cũ không offer feature giữ behavior, không renumber tag hoặc đổi network/polling payload.
3. Connector optional time IPC/vault riêng, chỉ lấy UTC khi snapshot valid/còn TTL, không đổi age theo lúc nhận hoặc giữ time-valid qua Manager reboot. Health gắn time generation/epoch để clock change không kế thừa candidate cũ. Time invalid chặn timestamped history/retention theo UTC source, giữ live telemetry với quality thực tế; không bỏ TLS verification.
4. `packaging/service/` time policy/schema và chrony backend config mẫu: client-only, không local fallback source, step chỉ giai đoạn boot, runtime không tự makestep. Manual set/SCADA authority API và ghi RTC trực tiếp cần permission-separated clock writer/transaction riêng; bước này không công bố đã có API chỉnh giờ tay. Backend mutation duy nhất trong thiết kế là chronyd/platform init, không chạy trên host.
5. Native fake source và opt-in Manager development fixture tạo clock faults có kiểm soát; QEMU cùng source qua IPC, multi-UID/time-reader key riêng, thử invalid boot/ntp loss/holdover expiry/jump/suspend/reacquire/Manager reboot. Real RTC/NTP wire/clock-writing trên board được ghi riêng, không suy fake/fixture là kernel discipline hoặc eMMC power-cut.

## Kiểm thử và đầu ra

CP0 unit policy/range/overflow/parser/TTL và codec/role/feature; CP1 consumer/history/health fault process. CP2 full Debug một lần khi source ổn, ASan/TSan boundary subset, ARM64 Release/package/QEMU 2 boot/19 pha mở rộng và RAM gate. Không sửa runner/source đang build/chạy. Đồng bộ technical/SESSION/evidence với kết quả thực tế; chưa commit/push hoặc nhận CI cũ cho source mới. Physical RTC battery, độ chính xác NTP, reboot holdover calibration, manual API và sản phẩm/HIL còn cần gate riêng.

Nguồn thiết kế: [chronyc tracking/CSV](https://chrony-project.org/doc/latest/chronyc.html), [chronyd ownership](https://chrony-project.org/doc/latest/chronyd.html), [chrony config](https://chrony-project.org/doc/latest/chrony.conf.html), [Linux adjtimex](https://man7.org/linux/man-pages/man2/adjtimex.2.html), [Linux RTC](https://man7.org/linux/man-pages/man4/rtc.4.html). Không giả định cờ synchronized của kernel tự chứng minh daemon/source NTP hiện tại còn khỏe.

## Điều chỉnh QEMU sau evidence r1/r2

Theo ủy quyền tự lập kế hoạch/sửa/kiểm lỗi, sửa riêng fixture `tools/qemu/direct-virtio-peer.sh` và `tests/qemu/wan-lan-256mib.py`: time scenario dài dùng DHCP lease10 phút, giữ2 phút cho scenario khác; guest đối chiếu lifetime đúng lease đã cấu hình. Không đổi timeout/clock/auth của ứng dụng, không coi120 giây là trần DHCP production. R1 dùng icount gặp peer host lease hết hạn/NAK trước WAN injection, PID cũ đã thoát; r2 wall-clock không đăng ký được net-agent trong8 giây nên không là kết quả pass. R3 trở lại icount, lease dài hơn toàn bộ watchdog host360s, vẫn kill helper thật để kiểm WAN withdrawal/route cleanup rồi reapply; thêm stderr diagnostic bounded khi đăng ký thất bại. Chạy lại QEMU2boot và giữ các gate RAM/health/namespace. Native source/sanitizer không đổi nên dùng lại kết quả, không lặp full matrix cho fixture QEMU.

## CP2 thực chạy

Native `build/evidence/time-service-cp0/`: focused14 ca, role fixture thiếu umask ban đầu đã sửa; strict config/duplicate guard cuối role+gateway2/2, gateway82,33s. ASan/UBSan14/14 (90,75s), Clang19 TSan14/14 (85,68s), halt-on-error. Full Debug941 ca (570,16s) có939 đạt/1 skip/1 lỗi harness build graph thiếu alias time; bổ sung stub dependency đúng phạm vi test, giữ production guard thật, chạy riêng build-variant-contract đạt1/1 (13,51s). Kết quả hợp nhất940 đạt/1 skip, không còn lỗi đã biết; không ghi full rerun941 pass sau thay đổi chỉ harness. ARM64 Release build đạt.

QEMU r3 `build/evidence/qemu-arm64-time-service-256mib-r3/`:2/2 boot,19 pha,17 healthy candidate/2 fallback degraded. Virtual NTP acquisition/loss/holdover expiry/history pause, jump/suspend/reacquire, RTC voltage/window và Manager time epoch mới đạt. Scope thời gian Manager/Connector khớp; identity/config epoch/revision1 giữ qua reboot; boot ID/time epoch đổi. LAN2,5kW quality0, WAN deny/down/up, LAN restore, hai reset, UID riêng và4 cross-file denied mỗi boot đạt. Không swap/OOM tại gate; min sampled MemAvailable98.680KiB, max sampled PSS Manager/Runtime/Connector/supervisor7.962/7.288/6.986/14.176KiB; không là RAM reservation.

Hai tarball checksum và244 input rows còn tồn tại khớp; scratch image/staging đã cleanup được liệt kê riêng, không giả là đã rehash file không còn. `qemu-verification.json` giữ ở native evidence. Source local trên7be9156, chưa commit/push/hosted CI mới. Chốt time service development read-only/fixture; real chronyd wire/RTC/clock write/manual API, IPC real suspend resume, archive clock-generation metadata và board/HIL còn mở. Tiếp theo OTA U1 theo [plan](ota-trial-health-plan.md), không tự mark slot hoặc nạp board.
