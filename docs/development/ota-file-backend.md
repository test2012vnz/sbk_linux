# OTA U2.2B2: updater và Backend file development

Ngày01/12/2026, [plan](ota-confirmation-owner-plan.md). Nối [owner/journal](ota-confirmation-owner.md) và [service health adapter](ota-service-health.md) bằng executable `sbk-edge-update-lab`. Backend chỉ tạo marker trong private root thử nghiệm. Chưa có downloader/signed bundle/RAUC/install slot, bootloader mark-good hoặc production updater. Không dùng marker để nghiệm thu rootfs A/B.

## Ledger độc lập và failure boundary

`FileTrialBackend` serial, sở hữu một DurableFiles root riêng0700; owner.lock/backend.json/backend.next là các tên duy nhất. File0600, regular/nofollow/euid và exclusive owner do Linux DurableFiles kiểm. Root đã có state/orphan/corrupt không tự provision lại trong cùng owner kể cả file bị xóa. Resume không tạo ledger mới. Codec record/admission cap4096, depth8, closed fields/phase/integer/hex/duplicate keys; payload SHA256 chỉ kiểm corruption, không là chữ ký hoặc authority.

Admission typed giữ original binding/policy/origin/fallback context; fingerprint SHA256 gắn nó vào ledger. Config file private do fixture tin cậy prepare trước job; không rewrite khi process restart hoặc đọc snapshot mới. Release digest trong fixture là hash executable updater lab đã chạy, chưa là signed system release/compatible image. Context callback lấy boot ID thật và metadata service local; đây là model composition, chưa chứng minh installed rootfs hoặc production migration catalog.

Ledger revision tăng hữu hạn theo effect, không ghi heartbeat:

| Phase | Revision | Operation/receipt |
| --- | --- | --- |
| trial | 1 | Operation/receipt boot đều zero |
| confirmed | 2 | Operation của confirm, receipt boot bằng original trial boot |
| rollback_pending | 2 hoặc3 | Operation của rollback, chưa có receipt boot |
| rolled_back | 3 hoặc4 | Giữ operation rollback, receipt boot khác trial |

Model effect của confirm là atomic rename marker confirmed. Write-new/file-fsync → check root/context/lease lại → rename → directory-fsync/root-check → publish receipt. Lease hết hoặc context đổi trong write/fsync không được rename. Lỗi sau rename có thể indeterminate; current bị fence, inspect/open reconcile exact known/pending record và sync trước khi báo receipt. Known owner chặn valid old/conflicting/foreign record; fresh process chỉ kiểm record/fingerprint/checksum trong root tin cậy, chưa có hardware anti-replay counter.

Confirm idempotent theo full binding+operation; operation khác không overwrite receipt. Owner journal lưu confirm_intent trước effect; Backend ledger giữ receipt độc lập. Restart/query có thể ghi owner confirmed từ receipt mà không dispatch lần hai. ACK không có receipt không thành success. Unchanged verified marker không fsync mỗi lần inspect; root/disk record vẫn đối chiếu. Free-space floor64KiB+record budget trước ghi, không buffer/retry không giới hạn.

Rollback chỉ ghi requested marker, không reboot. `complete_rollback` là thao tác verification model tường minh, cần boot mới và exact fallback hardware/config/data context đã admit; boot ID mới tự nó không đủ. Fallback release/slot/software pair chưa có trong model và phải được real Backend/catalog kiểm ở gate sau. File Backend không tự admit retry boot; max_attempts báo đúng attempt hiện tại. Contract retry boot của owner/journal đã có unit ở U2.2A, không nhận là Backend file hỗ trợ retry image thật.

## Executable và kênh health

Chỉ target development; CMake component `UpdateDevelopment`. CLI:

```text
sbk-edge-update-lab --development-file-backend CONTROL_ROOT JOURNAL_ROOT BACKEND_ROOT [--enroll] [--fault-after-effect] [--catalog-config FILE]
```

Ba root phải riêng, tồn tại, canonical/private/owned euid. CONTROL_ROOT có admission.json0600 và lock; owner journal/Backend ledger có lock riêng. Không chấp nhận block device hoặc URL. `--enroll` chỉ dành cho bootstrap lab được prepare; resume bỏ flag này. `--fault-after-effect` cố ý `_exit(86)` ngay sau durable model confirm trước owner readback, dùng để test ACK mất, chỉ hiện diện executable lab.

STDIN phải FIFO của composition local tin cậy. Mỗi JSON line tối đa16KiB là snapshot supervisor; nó không đổi admission/binding/origin. Adapter giữ min original sampled_ms và producer cursor; duplicate chỉ tick, negative revoke. Command status/storage-status/rollback/complete-rollback/quit dành cho fixture, không là API sản phẩm. Input partial không chặn timer; poll50ms, EOF/HUP/error kết thúc trước confirm từ nguồn đã đóng; signal được tiêu thụ đồng bộ. Kernel file I/O không có hard realtime deadline, lease được kiểm lại ngay trước effect model.

`storage-status` trả event update_storage từ read-only actual TrialJournal inspection
của chính owner sau enroll/resume; không mở writer khác, tự bootstrap/reconcile hoặc
ghi phase. Metadata có format/revision/raw SHA/sample/deadline≤500ms và input_sequence,
không là complete backend/admission inventory, stable branch lineage hoặc install
authority. [Contract và evidence C4B1](ota-trial-journal.md#c4b1-đọc-kiểm-actual-updater-journal).

C4B2 thêm `FileTrialBackend::inspect_storage(window)` read-only trên cùng root/owner:
kiểm actual bounded backend.json, checksum/full current CAS/admission fingerprint,
root shape và clock trước/sau, không reconcile/cleanup/sync hoặc đổi persisted
format1. `storage-catalog` khi bật --catalog-config ghép journal/backend/admission,
Manager primary/polling/time/archive và applied startup receipts; `manager-catalog`
dùng chung một client/session để query riêng remote metadata. Root/owner/storage
thiếu hoặc nguồn expired không trả partial/cached success. [Contract, CP1 và các gate còn mở](ota-source-catalog.md).

Clock adapter đọc CLOCK_MONOTONIC/BOOTTIME, từ chối sample span>2ms, không sửa CLOCK_REALTIME/RTC/daemon. Boot ID đọc kernel. Operation ID dùng getrandom NONBLOCK bounded32 call/window; EAGAIN trả unavailable trong lab, không spin/reuse ID. Retry/backoff thuộc owner, giữ origin/deadline qua process restart. Report có input_sequence để fixture phân biệt response với timer event; không log payload hoặc secret.

Bounded stdout giữ contract timeout250ms; timer chỉ publish thay đổi semantic (phase/reason/health/receipt/counter), không phát mỗi bước stable_ms50ms. Query/input response vẫn có stable_ms hiện tại. Regression pipe4096 tái hiện progress log làm updater exit5 trước sửa; sau sửa kiểm lại idle process. Một writer, không child/background thread trong updater. Trusted parent fixture chuyển health qua anonymous pipe; updater UID21005/cap rỗng/no-new-privileges, default file-only groups rỗng. Unified catalog dùng supplemental group21001 đã provision để traverse Manager IPC0750; không quyền đọc private vault service khác hoặc sửa network policy.

## Test và package

```sh
cmake --build NATIVE_BUILD --target sbk-edge-ota-file-backend-tests sbk-edge-update-lab -j2
ctest --test-dir NATIVE_BUILD -R '^FileBackendTest|^ota-update-process$|^gateway-update-process$' --output-on-failure
cmake --install ARM_BUILD --prefix STAGE --strip --component UpdateDevelopment
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --ota-confirmation ARM_BUILD 6.8.0-151-generic NEW_EVIDENCE
```

Backend unit dùng file thật và syscall faults: no-space/write/rename/sync, expiry/context đổi trong I/O, orphan/corrupt/missing/replay, receipt idempotence và fallback boot. Process synthetic kiểm bảy case: lost ACK86/restart, negative/context change, missing journal, EOF/oversize, duplicate TTL, idle stdout và rollback request/pending/restart/same-boot rejection. Intent trong cooldown có thể waiting_backend trước dispatch; không báo rollback hoàn tất. Synthetic không là actual service evidence.

`gateway-update-process` nối actual Manager/Runtime/Connector UID riêng/time fixture. Trial đang chạy chịu SIGSTOP Manager và invalid time, không confirm; sau phục hồi phải full probation, exit86 sau effect, restart nhận cùng operation/Backend revision và owner confirmed với zero dispatch. QEMU mode giữ256MiB/hai Ethernet WAN/LAN, cùng store qua hai boot; boot sau đối chiếu admission hash/release/operation/revision và boot ID khác, receipt chỉ là file model. RAM đo sampled updater PSS/MemAvailable, không là reservation. WAN deny/LAN permit/reset/IPC/time evidence của harness vẫn giữ gate.

Evidence `build/evidence/ota-u22-file-backend/`; kết quả thực chạy được bổ sung ở checkpoint. CP2/full Debug/QEMU/CI chỉ được ghi sau khi chạy; không suy từ compile/package hoặc kết quả U2.2A/B1. Board/tunnel/eMMC power-cut/real A/B tiếp tục ở gate sau.

CP0/CP1 source cuối: Backend13 cases+synthetic process1 CTest (6 scenario) **14/14 Debug,14/14 ASan/UBSan** halt-on-error; actual gateway **1/1,101,25 giây**, UID riêng, stall/time/lost ACK/restart đạt. ARM64 Release updater build và package preflight/ABI đạt. Trước sửa có regression missing/corrupt state và stdout pipe4096 exit5; đã sửa seen-storage latch và semantic-only timer output. Process helper normalize BrokenPipe/EOF khi fault86 xảy ra giữa request, không retry hoặc che exit code khác.

CP2 đang thực chạy: full Debug remainder loại đúng15 test vừa pass, sẽ hợp nhất theo registered-tests.json; QEMU `qemu-arm64-ota-confirmation-256mib-r1` hai boot đang chạy, chưa ghi pass. Không dùng output source cũ để lấp gate mới.

Cập nhật CP2: full Debug baseline1019 registered, remainder1004 gồm1003 pass/1 optional VPN skip,15 test đã pass tái dùng →1018 pass/1 skip/0 failure,654,64 giây remainder. Source C++ giữ nguyên sau baseline. QEMU r1 boot đầu đạt; boot2 fail tại kiểm quyền do fixture kết thúc WAN/LAN đã dừng net-agent/Connector trước pha OTA mới. Sửa nhánh fixture OTA reboot chờ Connector đã dừng, khôi phục net-agent/LAN, đợi candidate và teardown đúng owner; mode cũ giữ nguyên. r2 hủy tường minh trong boot đầu để bổ sung ready-wait còn thiếu sau review, không là test pass/fail tự nhiên. r3 mới dùng fixture cuối để nghiệm thu QEMU, không lặp full Debug cho thay đổi chỉ nhánh QEMU network-present.

## Chốt CP2 confirmation development

QEMU r3 đạt **2/2 boot,19 pha** trên256MiB/hai Ethernet WAN/LAN; master ngoài guest đọc2,5kW/quality0 và WAN bị chặn cả hai boot. Đang trial, Manager stall/time invalid chặn confirm. Sau full probation, exit86 đúng sau marker durable, owner restart chuyển intent→confirmed mà không gọi confirm lại. BootID mới giữ original trial boot/operation, Backend revision2/owner journal revision3 và zero dispatch khi resume. Identity/config epoch/revision1 giữ qua reboot; provisioning4 file denial mỗi boot/UID riêng/net-agent capability guard vẫn đạt.

Min sampled MemAvailable **101.748KiB**, max sampled PSS Manager/Runtime/Connector/supervisor/updater **8.041/7.251/7.102/14.211/1.984KiB**. Updater chạyUID21005/cap rỗng, không swap/OOM được phát hiện trong bài; số đo không là hard reservation/peak tuyệt đối. Hai package SHA256, **263 input rows còn tồn tại** và **87 build package rows** đã verify;20 scratch paths được cleanup ghi rõ không thể kiểm lại. `cp2-verification.json` và `verify_cp2.py` lưu assertions hai boot, master, operation/revision, config identity, source/package/hash và memory. Native baseline chỉ khác final branch Python network-ready; C++/binary giữ nguyên, không lấy source mới để ghi test cũ.

Backend13 unit+process7 scenario đạt trên Debug/ASan/UBSan. Process cuối8,30s Debug/9,06s ASan, bao gồm request rollback vẫn pending và restart không resend khi boot chưa đổi; case này thay kết quả process6 scenario cũ trong native aggregation, không tăng CTest registration. Positive new-boot rollback vẫn chỉ có unit context model, chưa thực chạy positive fallback trên QEMU/RAUC/board. Không nhận file receipt là mark-good/boot A/B thật. CI definition/YAML parse local đạt nhưng chưa commit/push/hosted CI mới. Bước tiếp theo [U3 signed admission/RAUC](ota-release-admission-plan.md), gồm delayed remote effect và real fallback/data pair trước production.

Snapshot source35 input SHA256 `a0af8e96c1e832c6dced05c6f4ab5b8c8a652c452a6a436e9816fbd7cbb760f6` đã verify35/35. `artifacts.sha256` lưu executable Debug/ASan/ARM64; package updater đã strip SHA256 `182db4a71a2e772b47458a64a23a76551156e7dd08ab8064988e36df6af8c1b4`. Native aggregation final dùng13 Backend từ final-test.log +1 process7case rollback-final-process.log +1 actual gateway +1004 remainder, đúng1019 registered/không trùng tên. Source local trênHEAD7be9156, không nhận CI của commit cũ cho scope này.
