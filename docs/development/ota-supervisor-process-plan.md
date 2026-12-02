# C4D4 — protected Supervisor process publication

Ngày01/12/2026, tự duyệt theo quyền P0 active. Lượt trước là progress: C4D3 có580
inputs SHAdd52edf017a504349f1601d43f523ec7765a0cad61f6d5d5c5b36c5225266fc5,
97 unit/native gateway/12 signed cases đạt; mọi job terminal, freeze nhả.

## Mục tiêu và scope trước source

Supervisor đo actual child PID/starttime/executable stat trong lifecycle đang sở
hữu. Publish qua root-owned status file read-only cho updater group; updater đọc
file được bảo vệ thay vì tin FIFO JSON, pin liveness bằng pidfd/starttime không
thêm ptrace capability. Đối chiếu trước/sau owner capture theo semantic CAS, cho
phép sampled time/sequence đổi nhưng process/source/context không đổi. Thêm API
đối chiếu executable identity với actual signed current files; whole installed/
platform/boot assembly và install authority còn bước sau, không đổi goal thành
metadata-only completion.

Files/components: packaging/service/sbk-edge-supervisor.py; platform Linux
runtime_sources.hpp/.cpp và release_files.hpp/.cpp cho protected publication /
live process set / image stamp matching; app source_catalog.hpp/.cpp/lab_main.cpp
và supervisor_catalog.hpp/.cpp nếu cần; settings schema/fixtures và storage reader
declaration v3; tests unit/native Supervisor/source/gateway/probe, CMake;
technical/SESSION. Không source/dependency/IPC protocol/board/tunnel/commit/push.

## Thiết kế

1. Opt-in Supervisor process evidence và status_reader_gid do root deployment
   cấu hình, không từ child output. Regular no-follow executable/source reads,
   bounded procfs stat/status; child PID/birth recheck và executable metadata
   trước/sau. Không full hash binaries trong loop; signed file adapter đã hash.
   Không claim script argv/interpreter là native service image. Missing permission
   hoặc unsupported identity -> unavailable evidence, không giảm protection hay
   cấp thêm capability cho updater. Khảo sát thực quyền read-only trước lựa chọn.
2. Publication metadata có supervisor instance/PID/birth/actual boot/time/pid/mount
   namespaces và monotonic/boottime sampling, bounded sequence; mỗi process có
   PID/birth và file device/inode/size/owner/group/mode/link/mtime/ctime. UID0/
   protected parent/file0640 cho configured reader group, không secret/raw config.
   Probe bounded/cached theo chu kỳ có sample riêng để không renew proof cũ;
   lifecycle restart/stop/maintenance xóa evidence. Atomic status publish không
   làm health gate nhận readiness giả.
3. Protected publication reader chỉ giữ immutable bounded copy tại read-time,
   Root/clock guards, không yêu cầu inode của tên file giữ nguyên sau atomic
   replacement hợp lệ. Capture kiểm leaf trước/sau read; app phải đọc publication
   mới trước return và semantic CAS. View không là proof current state một mình.
4. Native live-process set cap9, pidfd_open/poll và bounded /proc/PID/stat birth
   checks trước/sau; cùng actual boot/pid namespace. Không signal/ptrace/kill hoặc
   I/O ngoài state lock. TTL≤500ms/original stop/clock/deadline, fenced khi failure.
5. Settings v1/v2 giữ behavior; v3 opt-in publication root/path riêng startup root. V3
   dùng protected source, không lấy supplied stdin startup inventory làm authority.
   Bind actual owner context/boot/namespace/process identities before/after; clamp
   freshness theo sampled publication/process facts. Old readers1..2 reject v3,
   signed declaration/current reader floors phải nâng1..3 có regression riêng.
6. VerifiedReleaseFiles image-match kiểm exact component mapping và retained file
   stat dưới original live view. Matching stamp chỉ chứng minh file identity;
   process/producer proof phải đến từ protected Supervisor view. Không tạo bool
   install/admitted, không nhận raw stdout/JSON stamp là authenticated process.
   Assembly signed current/fallback/candidate và actual boot còn phải nối sau.

## Checkpoint gom nhóm

Gom publisher/reader/liveness/collector/settings/tests/technical trước một Debug
incremental cho targets liên quan, Supervisor Python tests và native gateway
UID21005/groups[21001]/cap0/NNP. Faults: missing/writable/symlink publication,
stale/SIGSTOP publisher, PID exit/restart/reuse/exec mismatch, forged FIFO, same
semantic context across atomic publication và changed startup. Giữ C4C2 recovery
diagnostic; không nới timeout hoặc gọi rerun pass là fix. Signed model cases giữ
riêng crypto/file proof, native không là guest/board/boot A-B.

ASan/TSan/Release/ARM/full Debug/QEMU256MiB hai NIC gom CP2 khi actual target/source
composition nối xong. Không block-device effects hoặc tự thao tác board thật.

Survey read-only đạt: root Supervisor đọc actual executable của child UID21001,
pidfd có sẵn; không cần nới quyền updater. Publication-specific reader sẽ chấp
nhận pinned inode retired bởi atomic rename (nlink0/ctime do unlink), so owner/
mode/device/inode/size/mtime trên held FD và Root trước/sau. Không dùng rule này
cho startup/release files; chúng vẫn strict named-path pins. Snapshot cũ chỉ có
nghĩa read-time, app bắt buộc fresh recapture/semantic CAS và freshness500ms.

Review storage trước checkpoint: v3 publication có root/path riêng, không buộc
ghi status cạnh startup config persistent. Production ví dụ dùng /run/sbk-edge
trên RAM; startup config /etc hoặc /data vẫn riêng. Reader UID0 vẫn từ bootstrap,
JSON không chọn UID. V3 chưa build/released nên chốt shape này trong cùng scope,
không tạo migration hoặc đổi v1/v2. Lab có thể dùng root temp cách ly riêng.

Checkpoint đã chốt [technical/evidence](ota-supervisor-process.md): source582 SHA
35aec766880f05e93d6474ae409ac242ac384e80e0c04c2a4ebbe25d0421ba64,20 delta inputs.
Một build48,196s;106 unit/3 process CTest (4 actual-process Python cases)/gateway
v3 fault scenarios/12 signed cases đạt; không skip, không rerun/full variant thêm.
Job51739 terminal exit0, freeze nhả. Signed current match trong main target và
actual rootfs/boot/prepare/U3D chưa xong; giữ goal active và C4C2 reliability mở.
