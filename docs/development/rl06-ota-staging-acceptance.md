# RL06 · Nghiệm thu downloader, staging, quota và dọn gói dở

Tài liệu đối chiếu tiêu chí hoàn thành của **`RL06`** (`8 SP` · Story back-end) với mã nguồn đã triển khai (`platform/linux/ota_staging.{hpp,cpp}`, `apps/update-agent/ota_ingress.{hpp,cpp}`, `apps/update-agent/ota_transfer_main.cpp`) và bằng chứng kiểm thử.

## 1. Bảng đối chiếu tiêu chí `RL06`

| Tiêu chí mục 11 | Cơ chế trong mã nguồn | Ca kiểm thử & bằng chứng |
| --- | --- | --- |
| **HTTPS / Web local có giới hạn** | `ingress::maximum_bytes` (512 MiB), `transfer_budget` (300 s .. 3600 s theo tốc độ tối thiểu 128 KiB/s), `idle_timeout` (5 s), socket UID-pinned trong `ota_ingress.cpp` & `ota_transfer_main.cpp`. | `Rl06IngressBudgetTest.TransferBudgetAndStagingReserveStayWithinDocumentedBounds`, `StagingLimitsTest`, `RL10` LAB CP2 QEMU ARM64 (HTTPS + Web local). |
| **Định danh và hash** | `ArtifactIdentity` (`job` 16 byte, `sha256` 32 byte, `bytes`), xác minh hash toàn bộ khi `import_stream`/`import_file`/`acquire`, `identity.json` 0400/0600, chống thay thế hardlink/symlink. | `Rl06Test.WrongHashOrTruncatedStreamNeverPublishesAndRetryStartsFromZero`, `StagingTest.RestartRehashesAndRequiresExactJobHashAndSize`, `StagingTest.PublishedIndexAndHardlinkCannotBeSubstituted`. |
| **Quota & free-space reserve** | `valid_staging_limits` (`quota_bytes >= maximum_artifact_bytes + 64 KiB`), `staging_reserve` (`5%`, kẹp `1..32 MiB`), kiểm `fstatvfs` trước khi tạo `incoming`. | `Rl06Test.DeclaredSizeQuotaAndFreeSpaceAreRejectedBeforeAnyByteIsStaged`, `StagingTest.LimitsHeadroomAndSourceTypeAreEnforcedBeforeWriting`. |
| **Mất kết nối giữa chừng báo lỗi và thử lại từ đầu** | `import_stream` trả `StagingError::transfer_interrupted`, không publish `ready`, không resume ngầm (`recovery_required`), `ota_transfer_main.cpp` ghi `TransferRecord` lỗi và yêu cầu tải lại từ đầu sau `recover()`. | `Rl06Test.WrongHashOrTruncatedStreamNeverPublishesAndRetryStartsFromZero`, `StagingTest.FullyReceivedBytesRequireSuccessfulTransportBeforePublication`, `RL10` LAB T04/T15 QEMU ARM64. |
| **Dọn gói dở an toàn** | `ArtifactStaging::recover()` chỉ dọn `incoming` và `discarded`, giữ nguyên `ready` và `owner.lock`, fail-closed nếu gặp file lạ/symlink; `reclaim_retired()` giải phóng có ràng buộc inode. | `Rl06Test.RecoveryRemovesAbandonedIncomingButNeverTouchesReadyOrLock`, `StagingTest.RecoveryNeverDeletesUnknownOrSymlinkLeaves`, `StagingTest.BoundReclamationResumesAfterRenameAndPartialPayloadRemoval`. |

## 2. Cách build và kiểm thử

```bash
cmake --build build/linux-debug --target sbk-edge-ota-rl06-tests sbk-edge-ota-staging-tests sbk-edge-ota-release-tests sbk-edge-deployment-catalog-tests
ctest --test-dir build/linux-debug --output-on-failure -L rl06
ctest --test-dir build/linux-debug --output-on-failure -L '^(ota_staging|ota_release|ota_deployment)$'
```

Kết quả Ubuntu VMware (25/12/2026): **Debug** (`4/4` `rl06`, `61/61` tổng), **ASan/UBSan** (`4/4`, `61/61`), **TSan** (`35/35` `rl06` + `ota_staging`, 0 race), **Release** (`4/4`, `61/61`). Chi tiết tại [bằng chứng chốt RL06](../../build/evidence/rl06-staging-vmware/report.md).

## 3. Ranh giới ngoài phạm vi `RL06`

- Kết nối backend phát hành production (HSM/server thật) và nghiệm thu OTA trên board Horus thật thuộc `RL10` production / mốc tích hợp phần cứng.
