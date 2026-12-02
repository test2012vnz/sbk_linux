# Time service UTC/RTC/NTP

## Ownership và cấu hình

Manager chứa coordinator read-only trên worker riêng; chronyd là owner điều chỉnh CLOCK_REALTIME. Platform boot/chronyd rtcsync sở hữu seed/ghi RTC. Manager không có CAP_SYS_TIME, không chạy settime/makestep. Deadline/control tiếp tục monotonic. Mở bằng `time_policy` trong Manager run-config và `time_ipc` trong Connector; file policy được đọc lúc start, thay đổi cần restart maintenance. API chỉnh giờ tay/SCADA và apply policy online chưa triển khai.

T1 đã tách [typed parser v1](time-policy-parser.md) dùng chung tại `sbk::edge::config`: giữ immutable original bytes/SHA/settings, cap8192byte/depth8/events256 và reject duplicate key. TimeOwner dùng parser này, không đổi worker/IPC/clock owner; digest chưa là persistent revision/lineage hoặc OTA authority. Valid v1 không migrate, input duplicate last-wins cũ nay bị từ chối trước listening.

[Schema v1](../../schemas/time-v1.schema.json), [policy mẫu](../../packaging/service/time-policy.example.json), [chrony template](../../packaging/service/chrony-client.example.conf). Parser kiểm kiểu/range/unknown property, không sửa file khi lỗi. Backend `fixture` chỉ được dùng với hardware environment lab; UTC ảo tiến theo steady_clock, không đổi kernel clock. Backend `linux` chọn RTC present/adapter `linux_rtc` từ hardware inventory. Thiếu RTC/chronyc/daemon không fallback mock.

Worker sample mỗi 250 ms sau socket umask window, publish atomic shared_ptr immutable. IPC/health không chạy I/O dưới state lock. Exception xóa view; stop request/wake/join. Linux adapter query `adjtimex(modes=0)`, loại STA_UNSYNC/STA_CLOCKERR; lấy MONOTONIC/BOOTTIME/REALTIME trong bracket ≤5 ms. RTC read-only/nofollow/char device, kiểm calendar UTC 2000–2099 và RTC_VL_READ flags=0; thiếu voltage proof không tin RTC. Syscall RTC driver thật còn cần kiểm latency trên board.

Chronyc dùng posix_spawn fixed argv `-n -c -h 127.0.0.1 -p PORT tracking`, không shell; absolute regular executable root/current UID owned, không group/other writable. Child có environment nhỏ, signal mask/default riêng, stdin/stderr null; stdout cap2048 bytes, deadline300 ms, RAII kill/reap trên lỗi/exception. Parser CSV đúng14 field, số hữu hạn, leap/stratum/reference hợp lệ; refid local7f7f0101 không là NTP ngoài.

Chronyd chạy như service image riêng; Manager chỉ monitoring UDP localhost, không được truy cập Unix command socket đặc quyền. Template không NTP server/local fallback, chỉ step giai đoạn boot; thay 192.0.2.123 bằng NTP công trình trước deploy. Template chưa là bằng chứng daemon/image/RTC đã tích hợp. NTP/NTS authentication và bootstrap trust cần chốt theo deployment; không tắt kiểm chứng chỉ vì giờ sai. Nguồn: [chronyc](https://chrony-project.org/doc/latest/chronyc.html), [chrony.conf](https://chrony-project.org/doc/latest/chrony.conf.html), [adjtimex](https://man7.org/linux/man-pages/man2/adjtimex.2.html), [RTC](https://man7.org/linux/man-pages/man4/rtc.4.html).

## State và validity

| State | Điều kiện |
| --- | --- |
| unavailable | Clock sample sai/worker thiếu view; UTC absent |
| unsynchronized | Không có nguồn đạt policy; UTC absent |
| acquiring | Nguồn đạt nhưng chưa đủ stable_ms; UTC absent |
| synchronized | Kernel synchronized + tracking ngoài stratum1–15, reference tuổi ≤source_max_age_ms, không tương lai quá1s, sai số ≤max_error_ms; đã stable |
| holdover | Chỉ sau NTP từng stable; tuổi từ reference cuối ≤holdover_ms và error+elapsed×max(skew,100ppm) ≤max_error_ms |
| rtc | Explicit trust_rtc, voltage/calendar/system agreement ≤rtc_tolerance_ms, đã stable; validity ≤rtc_boot_valid_ms từ lần RTC eligible đầu trong process |
| discontinuous | Delta UTC/BOOTTIME >jump_ms hoặc delta BOOTTIME/MONOTONIC >suspend_ms hoặc clock lùi; xóa trust và acquisition |

Mẫu: stable2s, jump250ms, suspend5ms, source/holdover300s, error1000ms, trust_rtc=false. Acquisition chưa hoàn tất không tạo holdover anchor. Tuổi holdover không gia hạn theo poll/IPC. RTC window không tự reset khi mất/khôi phục nguồn trong cùng process; không silent fallback RTC sau NTP hết holdover. Manager restart không giữ time-valid cũ, RTC chỉ cấp lại khi deployment explicitly trust.

Sequence tăng mỗi sample, generation tăng khi state/validity/discontinuity đổi; epoch random mới mỗi Manager process. UTC chỉ present khi valid, projection tăng theo MONOTONIC và TTL1500ms. Độ trễ thu hồi phụ thuộc sampling/chronyc/IPC; không hứa invalidation tức thời giữa thread. `ntp_reachable` v1 có nghĩa đọc/parse được tracking từ daemon, không chứng minh upstream vừa trả packet; tuổi reference là gate nguồn.

## IPC và consumer

T2B1 tách TimeOwner thành [worker riêng](time-policy-worker.md), vẫn một thread cho
time sampling/storage. API managed phân biệt persisted/applied và saved-pending-restart;
tại checkpoint T2B1 executable còn raw-file tới bước T2B2. Storage catalog cho time-policy chưa
được negotiate hoặc nối updater ở T2B1; không dùng time_epoch/generation thay ConfigVersion.

T2B2 có [managed deployment](time-policy-deployment.md) qua run-config2, deferred
seed/enrollment, save CAS pending_restart và health time_policy_applied. Raw run-config1
giữ nguyên, không auto migration. Time-policy storage catalog IPC vẫn thuộc T3.

Manager Config thêm `manager.time.read.v1`, protobuf tag56 GetTimeStatus/57 TimeStatus, role time_reader=32, DTO variant24/25. Hello chỉ offer khi server enable_time và peer đúng role; required thiếu phải fail. Body JSON snapshot version1 cap2048 bytes; boot ID/clock namespace/auth/budget/correlation giữ nguyên. Không đổi tag network/polling hoặc renumber wire cũ. UTC signed milliseconds2000–2100; sampled/valid_until monotonic milliseconds cùng clock domain đã được IPC kiểm.

Connector dùng key/vault chỉ đọc riêng; Manager vault chỉ chứa public key reader. Group socket0750/0660 không cấp quyền đọc secret Manager. `time_ipc` có endpoint_directory/secret_key_file/public_key_file/server_key_file, không dùng đồng thời fixture_utc_ms. Client gọi deadline300ms và cách poll ít nhất250ms; callbacks listener/archive đọc atomic view. Reject sample tương lai/cũ>1500ms hoặc epoch-same sequence/generation/sample lùi; không reset tuổi khi nhận. RPC lỗi xóa view, UTC callback luôn kiểm TTL.

Time invalid chặn history capture/retention theo UTC; không rewrite record cũ hoặc cursor replay. Live IEC104 vẫn phục vụ snapshot/quality thật. Manager health time_valid và Connector time_ready gắn time_epoch/time_generation; supervisor yêu cầu hai scope khớp rồi tích lũy stable window mới. Đây chưa là OTA release/slot confirmation. Chưa opt-in giữ standalone clock legacy; không coi đường đó là time-service validated.

## Kiểm thử

CP0: sbk-edge-time-tests, ManagerConfig TimeFeature/TimeReader và schema descriptor. CP1: gateway-time-service-process (Linux root thử cách ly). CLI development `time-fixture sync|lost|jump|suspend|invalid|rtc|rtc_bad` chỉ đổi source ảo. Fixture chung kiểm holdover expiry/history pause, jump/suspend/reacquire, RTC voltage/window, Manager restart epoch; health stall/reset cũ tiếp tục chạy.

QEMU runner `--direct-virtio --time-service BUILD_DIR KERNEL_RELEASE NEW_EVIDENCE_DIR` gồm permissions/health/reset, RAM256MiB, hai Ethernet WAN/LAN và hai boot/data image. Chỉ tăng coordination timeout cho thêm fault scenarios, giữ health/clock/RAM gate. Kết quả thực tế ở SESSION/evidence sau khi chạy. Không set giờ/cài daemon host. RTC battery, NTP wire/kernel discipline, drift/temperature, production init, manual authority API và HIL còn mở; tunnel hoãn.

Fixture time-service dùng DHCP lease10 phút trên peer host và đối chiếu guest lifetime≤600s; các scenario khác vẫn2 phút/≤120s. Icount guest không tiến cùng tốc độ wall-clock peer; lease dài hơn watchdog360s tránh NAK ngoài scenario trước pha chủ động kill helper. Không đổi lease policy production hoặc bỏ test mất WAN. Wall-clock thử riêng chưa đạt net-agent registration; không được ghi là clock/HIL pass. IPC namespace guard giữ nguyên: real suspend có thể khiến transport fail closed và cần restart; fault suspend ảo chỉ kiểm coordinator/consumer, không chứng minh IPC resume trên kernel thật.

Archive v1 giữ sequence/cursor khi UTC nhảy và không rewrite timestamp cũ; schema hiện chưa lưu time_epoch/time_generation bên cạnh từng record. Time scope hiện ở IPC/health, không công bố audit clock-generation bền vững hoặc timestamp cũ đã được hiệu chỉnh.

CP2 development đã kiểm native kết quả hợp nhất940 đạt/1 skip (full941 có1 harness fail đã sửa và chạy riêng đạt), ASan/UBSan14/14, TSan14/14, ARM64 Release và QEMU2boot/19pha. [Số đo, evidence và giới hạn](time-service-plan.md#cp2-thực-chạy). Không coi fixture là real NTP/RTC discipline hoặc hosted CI pass.
