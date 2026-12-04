# RL09 — selection store và startup mở đúng physical branch

Trong ủy quyền tự động active; sau [directory factory](config-branch-directory-factory.md).
Boot NOR/system và verified installed files đã có, nhưng install generation/job
chưa được publish vào Manager startup. Không suy job từ slot label/manifest hoặc
mint actual boot authority bằng JSON. Batch này xây persistence + resolver thực,
để nối Root issuer sau; không bật production writer hoặc gọi native simulation
là actual boot/reader-floor pass.

## Contract và trình tự

- Selection JSON v1 riêng ở Root-owned metadata root, tối đa16KiB/8slot. Pin
  selection ID, registry ID/revision, per-slot release digest/install generation/
  install operation/job/branch, initial ConfigVersion, reset epoch/generation và
  optional prepared operation/plan SHA. Unique slot; canonical integer strings,
  closed keys/depth/duplicate/type/bounds. Gen0 anchor không giả install job.
- Store serial owner dùng DurableFiles, fresh nonce temporary/write-sync/atomic
  replace/root-sync, CAS revision và actual raw recheck. Từ replace lỗi phải
  indeterminate và load lại; không promote temp, không implicit GC. Metadata
  ENOSPC fail closed; reservation toàn OTA job vẫn chưa được coi là hoàn tất.
- Startup resolver bắt buộc immutable selection document và bootstrap authority
  interface có identity boot/slot/release/install generation/op/job + exact
  selection SHA, không RPC boolean. No default production implementation.
  Root issuer phải ghép actual kernel boot + signed/verified running image +
  protected committed install context trước cấp authority; prototype LAB nằm
  trong test. Gate production/reader activation giữ nguyên.
- Resolver đối chiếu row và registry/reset counter/barrier; anchor chỉ đúng
  registry source namespace, prepared phải eligible và khớp receipt/plan/job/
  release/target version. Mở strict existing qua factory hoặc trusted legacy
  provider, không path trong record; missing/empty/mismatch phải reject.
- Mở FileConfigStore thật, verify namespace/profile và revision không lùi;
  nếu revision bằng initial thì generation phải bằng. Normal saved config sau
  boot được đọc, không bắt inventory còn bằng prepared receipt sau mọi save.
  Handoff cùng store/registry/factory cho ConfigOwner/ConfigBranchPrepare;
  không mở lại path hoặc auto-provision selected root mất dữ liệu.

Files: storage selection header/cpp/CMake, Manager startup header/cpp/CMake,
storage codec/persistence và native Manager startup tests; technical/SESSION.
Không thay wire/default foreground mode, không cấp install/activation từ
selection metadata. COW source format3/global retained reset/GC/floor rollout
vẫn là gate riêng, không sửa refusal để có positive test.

## Checkpoint

Gom rồi incremental Owner/selection target, direct startup scenarios với actual
Linux roots + actual ConfigOwner: chọn B prepared, save/restart giữ B data,
fallback A đọc source cũ, wrong slot/release/gen/job/hash/reset/barrier/unprepared/
missing/tamper/authority revoke chặn. Store CAS/rename uncertainty/quota và
adversarial JSON có regression. Không full matrix sau mỗi file; reuse phần
không đổi. Giữ QEMU256MiB/hai WAN-LAN cho CP2 sau Root issuer/actual reader
rollout đã nối và đủ disk headroom. Không host block device/board/Git mới.
