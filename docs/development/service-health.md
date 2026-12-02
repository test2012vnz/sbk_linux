# Health của config apply và telemetry

Theo [kế hoạch](service-health-plan.md), composition development; production guard còn giữ. Đây là health quan sát của các service và nền cho updater sau này, chưa xác nhận boot trial/slot hoặc triển khai OTA.

## Bật và đọc health

Manager `run-config`, Runtime foreground và Connector nhận optional `"health_reporting": true` trong config file. Mặc định false giữ event/CLI cũ. Khi bật, mỗi service xuất stdout khoảng một giây một event `service_health`: `version=1`, component, sequence uint64 tăng, `sampled_ms` CLOCK_MONOTONIC, generation và map checks boolean. Không có secret, config bytes hoặc control payload trong event. Header development dùng chung; không đổi protobuf hoặc telemetry payload/golden.

Đây là bootstrap config, đổi reporting/policy cần restart có kiểm soát; không hot reload file daemon hoặc thay topology trong lúc chạy. Cross-build dùng cùng selection `--startup-polling-reset` của build script, không có cờ compiler riêng để bật health; `--service-health` là opt-in scenario của runner.

Deployment supervisor khai báo mỗi service `"health":{"component":"runtime","timeout_ms":3000}` (thay component tương ứng); cấp deployment có `"health":{"stable_ms":5000}`. Timeout hợp lệ 1000–30000 ms, stable 250–60000 ms. Test dùng stable 500 ms cho thời gian thực thi, không coi đây là probation policy sản phẩm. Chỉ có đủ ba component Manager/Runtime/Connector mới tạo candidate; service không khai báo health không được coi là khỏe.

Supervisor chỉ nhận stdout của đúng child/component, version integer chính xác, sequence mới, timestamp không lùi, không quá cũ hoặc đi trước hơn 5 ms. Generation là chuỗi ASCII tối đa 256 byte; checks tối đa 16, tên tối đa 32 byte và giá trị bắt buộc boolean. Các check bắt buộc không được thiếu; check mới có thể bổ sung, mọi check nhận được đều phải true để positive proof. Field optional cấp event có thể bổ sung mà không đổi wire IPC. Malformed/duplicate làm proof unavailable, không kéo dài freshness. Stderr và cumulative counters không cấp health.

`scope` có binding typed, tối đa bốn field: runtime_epoch/config_epoch/config_generation là nonzero 32 hex; revision là uint64 dương. Reporter chưa có active view gửi scope rỗng và check false. Supervisor kiểm runtime config epoch/generation/revision bằng Manager polling view, và Connector runtime epoch/revision bằng Runtime. Các báo cáo riêng healthy nhưng scope không khớp vẫn degraded và `generation_consistent=false`; không parse chuỗi generation opaque để suy scope. Scope đổi cũng reset window.

## Bằng chứng từng component

| Component | Check bắt buộc | Ý nghĩa |
| --- | --- | --- |
| Manager | owner_available, polling_available, reset_idle | Owner running/authoritative/ready, polling view hiện tại còn đọc được, reset không pending |
| Runtime | manager_connected, config_current, polling_running, telemetry_fresh, telemetry_good | RPC Manager gần đây, full desired/active version khớp với applied ACK hiện tại, worker đang chạy và snapshot PCC hợp lệ |
| Connector | runtime_connected, telemetry_fresh, telemetry_good, archive_ready, time_ready | Đọc Runtime gần đây, snapshot PCC hợp lệ, archive không fault và UTC source hiện tại có giá trị |

Runtime theo dõi response/config trong cửa sổ hai giây, không suy ra kết nối bằng applied counter. Fallback confirmed tiếp tục phục vụ dữ liệu nhưng desired khác active nên config_current false. Receipt chưa ACK/expired, Manager error hoặc config authority chưa được kiểm lại không tạo config proof. Mất Manager hạ health, không tự dừng polling local. Desired/active so full version bao gồm store/binding/epoch/revision/generation; health generation gắn runtime epoch/config epoch/generation cùng revisions.

Evaluator northbound dùng chung Runtime/Connector: capture không future, còn max_age, metric có quality GOOD/value hữu hạn và oldest/newest hợp lệ, đủ tuổi/skew budget. Scope mặc định là PCC active_out_kw cùng device_status_fault; không chứng minh toàn fleet hay mọi point. Caller có thể chỉ định tập metric bắt buộc khác; metric lạ fail closed. Snapshot được tạo mới từ point cũ vẫn không GOOD. Connector giữ projection/capture đã nhận, không reset tuổi sample theo lúc RPC trả; duplicate snapshot không làm mới dữ liệu. Archive fault/time invalid hạ health, nhưng chưa đo latency/progress fsync của mọi storage path hoặc thay time service.

Thời gian monotonic âm/cực biên bị từ chối trước phép trừ để không signed overflow. Connector chỉ đánh dấu runtime_connected khi RPC gần nhất trả đúng snapshot đã được cấp quyền; transport timeout/application Error không giữ connection proof chỉ nhờ update lịch sử. Snapshot cũ vẫn chịu age guard của listener, không được đổi thành GOOD để làm xanh health.

## Trạng thái tổng hợp và cửa sổ healthy

`services-status.json` thêm health mỗi service và health cấp deployment có version/state/trial_candidate/observed_stable_ms/required_stable_ms. `ready` cũ vẫn là startup dependency; health degraded không tự kill/restart service. Process phải còn sống/ready, không paused/terminating và qua LAN gate mới có proof khả dụng.

Thiếu component là unmonitored, proof lỗi/hết hạn là unavailable ở service, check false là degraded, maintenance override toàn deployment. Chỉ tất cả monitored component healthy liên tục theo các quan sát trong stable window mới có `trial_candidate=true`. PID hoặc generation đổi, heartbeat hết hạn, check false hay maintenance đều xóa thời gian tích lũy; không dùng cửa sổ trước restart/reset để xác nhận lần mới. Manager generation gồm primary/polling config, Runtime gồm epoch/version, Connector gồm runtime epoch/site revision. Sequence riêng từng child reset theo lifetime pipe.

Status publish khi report/trạng thái thay đổi; timer timeout/candidate được kiểm khoảng 100 ms. Status là ephemeral, không fsync heartbeat; deployment mẫu đặt `/run`, không đặt vào file config persistent. Queue/output giới hạn cũ giữ nguyên. Window này chỉ chứng minh quan sát định kỳ, không là kiểm điện/timing liên tục.

`trial_candidate` chưa bind OTA job/release/build/slot, boot attempt hay data migration, chưa tổng hợp toàn bộ receipt mạng/control hoặc kiểm board. Update-agent sau phải kiểm các binding/capability/policy đó, deadline/probation và rollback trước khi confirm. Không cho phép API/Web/client tự gửi event để xác nhận OTA; stdout/config hiện là trusted local composition.

Extension OTA B1 bổ sung [typed identity và adapter](ota-service-health.md): site version/hardware từ Manager, hardware từ Runtime, archive schema/station/profile từ Connector; supervisor giữ producer sequence và instance UUID. Các field cũ giữ nguyên. Adapter kiểm expected binding/freshness riêng, không coi `trial_candidate` là quyền confirm. Chưa có Backend/boot effect trong extension này; kết quả checkpoint cũ bên dưới không tự áp dụng source mới.

Cửa sổ hiện dùng CLOCK_MONOTONIC và proof IPC hiện có; chưa nghiệm thu probation qua suspend hoặc daemon supervisor restart trong boot trial thật. Updater phải reset/đối chiếu boot attempt và MONOTONIC/BOOTTIME discontinuity trước confirm, thay vì coi candidate/status file lưu trước đó là bằng chứng còn hiệu lực.

## Kiểm thử

Opt-in [time service](time-service.md) bổ sung Manager time_valid và scope time_epoch/time_generation ở Manager/Connector. Candidate chỉ hợp lệ khi cả hai dùng cùng epoch/generation; mismatch/restart/jump buộc window mới. Legacy composition không khai báo time scope giữ contract trước. Nhóm time có regression scope riêng và gateway-time-service-process; kết quả health 929 ca bên dưới là checkpoint trước extension này.

`service-health-contract` kiểm sequence/time/check bounds, generation/PID/maintenance window và proof stdout-only. `TelemetryHealth.*` kiểm freshness/quality/metric policy. `gateway-service-health-process` dùng UID riêng, cố ý SIGSTOP Manager nhưng giữ polling local, rồi SIGSTOP Runtime để Connector trả INVALID, kill/restart Runtime và tích lũy lại window. Cùng harness còn kiểm desired lỗi/confirmed fallback, reset hai lần và reboot trên QEMU. `--service-health` bao gồm provisioning/permissions và startup/reset. Kết quả thực chạy/evidence ghi trong plan và SESSION; không nhận CI cũ cho source mới.

Checkpoint cuối đạt native Debug **928 ca/1 skip trên 929**, ASan/UBSan và TSan focused **6/6** mỗi loại, QEMU **2 boot/19 pha**. Có **17 pha candidate hợp lệ, 2 pha fallback bị chặn**, cùng fault Manager/Runtime stall và kiểm scope chéo. [Evidence và giới hạn](service-health-plan.md#cp2-qemu-và-kết-luận). Chưa là production OTA health confirmation hoặc nghiệm thu board.

```sh
ctest --test-dir NATIVE_BUILD -R 'TelemetryHealth|service-health-contract|gateway-service-health-process' --output-on-failure
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --service-health ARM_BUILD KERNEL_RELEASE NEW_EVIDENCE
```
