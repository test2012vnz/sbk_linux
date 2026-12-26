# Development documents

Hướng dẫn môi trường Linux, build/test, dependency, simulator/QEMU và đóng góp theo quy tắc duyệt kế hoạch.

[PL10 Manager HTTPS](pl10-manager-https.md) mô tả login, quyền đọc capabilities,
TLS/provision và giới hạn loopback; [biên bản native](pl10-software-native.md)
ghi bằng chứng phần mềm riêng với gate board/HIL.

[Cấu trúc repository và quy ước module](repository-layout.md) mô tả các thư mục đã dựng và phần dự kiến khi triển khai.

- [Build và kiểm thử Linux](linux-build.md).
- [Build image theo board](../boards/README.md).
- [Checkpoint kiểm thử](testing-checkpoints.md): vòng nhỏ focused, full matrix tại milestone; [SESSION](../../SESSION.md) lưu trạng thái bàn giao.
- [Kế hoạch G0.3 IPC chỉ đọc](g0.3-ipc-plan.md): [contract 1.3](../architecture/ipc-contract.md), [mở rộng service/OTA](../architecture/service-evolution-ota.md), [A ZAP spike](g0.3.2a-zap-spike-plan.md), [technical codec B](ipc-codec.md), [query G0.3.3](ipc-query-transport.md) và [status subscription G0.3.4](ipc-status-subscription.md) theo [scope đã duyệt](g0.3.4-status-subscription-plan.md). G0.3 đã chốt CP3 native/lab ở G0.3.5.
- [Chốt G0.3.5 ở CP3](g0.3.5-native-closeout-plan.md): [R1–R6/O1–O2](g0.3.5-preclose-review.md) đã duyệt/sửa, [báo cáo cuối G0.3](../releases/g0.3-native.md) ghi Debug coverage 386, Release/ASan 386/386, TSan 220/220 và giới hạn native/lab.
- [PL06 Config owner file JSON](pl06-file-config-plan.md) ghi các mốc storage/schema/owner/reset PL06.1–4. PL06.5 nối owner với consumer qua [Manager config IPC](manager-config-ipc.md), theo [contract](../architecture/manager-config-ipc-contract.md) và [source plan đã duyệt](pl06.5-manager-config-ipc-plan.md).
- [PL06.3B Config owner](config-owner.md): [plan B1–B3 đã duyệt](pl06.3b-config-owner-plan.md)/[addendum](../architecture/config-owner-v2-contract.md), metadata 2/explicit upgrade, retention/operation-info, bounded worker/leases và apply test model. [Report CP2](../releases/pl06.3b-config-owner-native.md): Debug 544/544, Release/ASan 35 owner +57 storage, TSan 35 owner, process/nonroot đạt; chưa field applier.
- [PL06.4 factory reset](factory-reset.md): [contract](../architecture/factory-reset-contract.md)/[source plan C1–C3](pl06.4-factory-reset-plan.md) đã duyệt/triển khai native. [Report](../releases/pl06.4-factory-reset-native.md): Debug599 trước fix +final owner56/process, Release/ASan owner56/storage90, TSan56, nonroot/cohort B đạt; chưa real service purge/GPIO/production.
- [Hardware config v1](hardware-config-v1.md).
- [Backend tài nguyên mô phỏng G0.2 bước 3](mock-resource-backend.md).
- [HardwareRegistry và snapshot G0.2 bước 4](hardware-registry.md).
- [Runtime lifecycle lab G0.2 bước 5](runtime-lab-engine.md).
- [RuntimeCore và build variant P1](runtime-core-variants.md): core dùng interface, facade lab và gate production khi chưa có backend thật.
- [CLI runtime lab P2/G0.2 bước 6](runtime-lab-cli.md): duration, JSONL, signal bridge, exit code/output I/O; [nghiệm thu](../releases/p2-runtime-cli-native.md).
- [Review G0.2 R1–R4](g0.2-precommit-review.md) đã duyệt và triển khai; [file input/error/optimization](file-input-and-review-fixes.md) cùng [nghiệm thu 227/227 native](../releases/g0.2-review-native.md).
- [Chốt G0.2 Git/CI](../releases/g0.2-github.md): source 603bb32 và hai hosted job Debug/Release đã pass 227/227.
- [Rà soát G0.2 lần hai](g0.2-second-review.md): S1–S4 đã duyệt và triển khai; [nghiệm thu native](../releases/g0.2-second-review-native.md) ghi mốc 252/252 ba preset, regression red/green và quan sát tối ưu. Source đã gộp vào bee60bf.
- [Rà soát sâu lần ba](g0.2-third-review.md) và [đối chiếu nhận xét A–E](g0.2-review-a-e.md): T1–T8 đã duyệt, triển khai và [nghiệm thu native](../releases/g0.2-third-review-native.md); [Git/CI bee60bf](../releases/g0.2-review3-github.md) pass 280/280 Debug/Release/ASan, 159/159 TSan.
- [Kế hoạch tách lab/mock, flow và build production](production-build-plan.md): P1–P2 đã có core/variant/CLI; backend thật, pipeline cross-build và packaging thuộc các bước sau.
- [Baseline Aster ESP32](aster-baseline.md).
- [Nghiệm thu G0.1 native](../releases/g0.1-native.md).
- [MX06 phân tích lệch công suất PV live](mx06-pv-live.md): thư viện `libs/analytics` thuần C++20, capture opt-in `DevicePolling`/`sbk-edge-ipc-lab` và [bằng chứng CP0–CP2 Ubuntu VMware](../../build/evidence/mx06-pv-live-vmware/report.md).
- [MX09 thiết kế demand window và energy ledger](mx09-demand-energy-ledger.md): spike GAP11/`MKT-T10`, PoC `demand_ledger` trong `libs/analytics`, bảng estimate P1 và [bằng chứng Ubuntu VMware](../../build/evidence/mx09-demand-ledger-vmware/report.md).
- [MX04 thiết kế Q/PF tại PCC và phối hợp P/Q](mx04-reactive-pq-design.md): spike GAP04/`MKT-T04`, PoC `reactive_pq` trong `libs/control`, kế hoạch HIL, bảng estimate P1 và [bằng chứng Ubuntu VMware](../../build/evidence/mx04-reactive-pq-vmware/report.md).
- [MX07 thiết kế fleet desired/reported, template và config job](mx07-fleet-config-design.md): spike GAP08/`MKT-T07`, PoC `sbk::edge::fleet_config` trong `libs/config`, bảng estimate P1 và [bằng chứng Ubuntu VMware](../../build/evidence/mx07-fleet-config-vmware/report.md).
- [MX03 mở rộng inventory DI/DO/AI/CAN](mx03-io-inventory.md): schema opt-in `hardware-v2.schema.json`, resolver/guards `MKT-T03` trong `libs/domain`, `sbk::edge::io_config` hỗ trợ v1+v2 và [bằng chứng Ubuntu VMware](../../build/evidence/mx03-io-inventory-vmware/report.md).
- [VP03 vòng đời credential IPsec và phân quyền VICI](vp03-credential-activation-plan.md): [store v1/v2 & `CredentialOwner`](vp03-credential-store.md), `IpsecCredentialCoordinator`, phân quyền ZeroMQ/CURVE (`credential_consumer`) + VICI typed zeroize, Factory Reset participant và [bằng chứng chốt Ubuntu VMware](../../build/evidence/vp03-closeout-vmware/report.md).
- [NT05 failover uplink và trạng thái mạng](nt05-uplink-failover.md): `UplinkFailoverController` (5 lớp health, hysteresis, cooldown, đo 4 giai đoạn monotonic), `UplinkSwitchCoordinator` (đóng VPN guard trước đổi route, bảo toàn LAN/polling, JSON status) và [bằng chứng chốt Ubuntu VMware](../../build/evidence/nt05-failover-vmware/report.md).
- [RL08 release manifest, compatibility và signing policy](rl08-release-signing-policy.md): tách kênh `dev`/`lab`/`release`, cấm private key trên gateway, key rotation/revocation OpenSSL, anti-downgrade `VersionPolicy`, cổng admission thống nhất và [bằng chứng chốt Ubuntu VMware](../../build/evidence/rl08-signing-policy-vmware/report.md).
- [MX10 phiên support chỉ đọc API có TTL qua VPN](mx10-support-session.md): mở rộng `SessionAuthority` (`sbk::edge::web_auth`) với `AccessZone`, scope chỉ đọc, TTL cứng không gia hạn, revoke tức thời, audit bounded không rò token và [bằng chứng Ubuntu VMware](../../build/evidence/mx10-support-session-vmware/report.md).
- [OP06 + MX01 commissioning: scan có giới hạn, preflight/shadow gate và báo cáo có hash](op06-mx01-commissioning.md): thư viện `sbk::edge::commissioning` (`BoundedScanner`, `CommissioningEngine`, `verify_commissioning_report_hash`), `binding_digest` SHA-256, đổi binding vô hiệu hóa gate và [bằng chứng Ubuntu VMware](../../build/evidence/op06-mx01-commissioning-vmware/report.md).
- [OP04 web auth: ma trận quyền ghi, đổi credential và xác minh TLS keypair](op04-web-auth-matrix.md): `SessionAccess` 10 giá trị, `role_allows_access` fail-closed, `change_password`/`admin_*` với PBKDF2 ngoài mutex, chặn admin active cuối, audit có trần, `validate_tls_keypair_pem` và [bằng chứng Ubuntu VMware](../../build/evidence/op04-web-auth-vmware/report.md).
- [RL02 OTA state machine: job đơn chủ sở hữu, idempotency, boot trial và persistence](rl02-ota-state-machine.md): `OtaStateMachine` (`sbk::edge::update_state`) với 12 trạng thái mục 13.5 cộng `deferred`/`cancelled`/`failed`, chặn hủy sau khi bắt đầu cài, health gate khoan dung offline hiện trường/WAN, JSON + SHA-256 qua reboot, tích hợp `FileTrialBackend` + `ConfirmationOwner` và [bằng chứng Ubuntu VMware](../../build/evidence/rl02-state-machine-vmware/report.md).
- [OP01 history: retention 7 ngày, quota/full-disk recovery, reboot và benchmark storage](op01-history-acceptance.md): `HistoryStore::stats()`/`checkpoint()`, `enforce_age_retention`/`append_with_retention` có giới hạn batch và fail-closed, 6 ca nghiệm thu `op01-acceptance-*`, số đo 30.000 series (≈ 73 B/dòng phút) và [bằng chứng Ubuntu VMware](../../build/evidence/op01-history-vmware/report.md).
- [NB02 outbox bền vững: retry/backoff, ACK, duplicate, quota, reboot và cách ly control command](nb02-outbox-acceptance.md): `put_record`/`stream_stats` của `TelemetryOutbox`, `OutboxRetryDispatcher` (1 in-flight/stream, khớp PUBACK `packet_id`, backoff kẹp trần, ACK timeout, rate limit replay), 7 ca `nb02-outbox-*` và [bằng chứng Ubuntu VMware](../../build/evidence/nb02-outbox-vmware/report.md).
- [RL06 nghiệm thu downloader, staging, quota và dọn gói dở](rl06-ota-staging-acceptance.md): đối chiếu tiêu chí `ArtifactStaging` + `ota_ingress` (quota/reserve, định danh/hash, retry từ đầu sau `transfer_interrupted`, dọn `incoming` không chạm `ready`) và [bằng chứng chốt Ubuntu VMware](../../build/evidence/rl06-staging-vmware/report.md).

[PL06.5 Manager config IPC](manager-config-ipc.md) mô tả wire, auth broker, role, projection, delivery và receipt. [Source plan D1–D4](pl06.5-manager-config-ipc-plan.md) ghi phạm vi nghiệm thu native.
