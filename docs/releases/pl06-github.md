# Publication PL06 trên GitHub

Ngày 26/11/2026. Publication gồm PL06.1–PL06.5 và ba lượt rà soát R1–R19/O1–O7 đã duyệt. Manager sở hữu cấu hình dạng file, ConfigOwner điều phối apply và factory reset, Manager IPC phục vụ consumer và network participant lab. Phạm vi kỹ thuật và kết quả từng bước nằm trong [kế hoạch PL06](../development/pl06-file-config-plan.md).

## Commit và đối chiếu checkpoint

- Repository private `test2012vnz/sbk_linux`. Branch `main` có baseline local và remote `131ea02d7546d32d0fdf374064aca954233784d4` trước publication. Đã push thường [42382c262123bdd6f4cd6ec061582d1306e253a8](https://github.com/test2012vnz/sbk_linux/commit/42382c262123bdd6f4cd6ec061582d1306e253a8) với 124 file, gồm 92 file mã nguồn/build/schema/test/checkout metadata và 32 Markdown.
- 207 input khớp SHA-256 của worktree đã kiểm ở lượt rà soát thứ ba. Trong Git blob, 204 input khớp từng byte. Ba file C++ `libs/ipc/src/codec.cpp`, `libs/ipc/transport/query.cpp` và `libs/ipc/transport/security.cpp` chỉ đổi ký tự xuống dòng CRLF thành LF. Hai descriptor golden IPC giữ nguyên byte. SHA-256 của handoff native là `4eb0d1c53bfe0acf8421a83f8343a716a8bc4062e24bf499d60f2b9ae0bf7b9e`.
- Kiểm index theo danh sách path đã duyệt. 11 file UI, proposal và PDF ngoài scope có checksum lưu cục bộ và được loại khỏi publication. Log, cache và binary kiểm thử giữ trong thư mục evidence cục bộ.
- Dùng lại checkpoint native cuối gồm Debug CP0 11/11, nhóm Debug CP2 206/206, Runtime golden 1/1, ASan/UBSan 17/17 và TSan 30/30. Chỉnh Markdown ghi nhận publication không kích hoạt build hoặc CTest local.

Đối chiếu ở `build/evidence/pl06-publication/preflight.json` và `build/evidence/pl06-publication/source-commit.json`. Evidence native gốc ở `build/evidence/pl06-review3/`.

## GitHub Actions

[Native Linux run 45744564133](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133) chạy từ 09:45:48 đến 10:12:15 ngày 26/11/2026 (UTC+7), event `push`, branch `main`, `head_sha` đúng `42382c262123bdd6f4cd6ec061582d1306e253a8`. Run kết thúc `failure` ở bước Test của ASan/UBSan. Trạng thái và SHA của từng job được đối chiếu qua Actions API. Số bài thực thi được lấy từ log CTest của từng runner.

| Job | Bài đạt | Bỏ qua | Lỗi | CTest |
| --- | ---: | ---: | ---: | ---: |
| [Debug](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133/job/139657366566) | 645 | 1 | 0 | 67,98 s |
| [Release](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133/job/139657366451) | 645 | 1 | 0 | 60,83 s |
| [ASan/UBSan](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133/job/139657366509) | 602 | 1 | 43 | 145,28 s |
| [TSan, label concurrency](https://github.com/test2012vnz/sbk_linux/actions/runs/45744564133/job/139657366216) | 292 | 0 | 0 | 55,00 s |

Debug, Release và ASan/UBSan bỏ qua `ipc-toolchain-contract`, kiểm thử tùy chọn yêu cầu Clang 19. TSan dùng preset Clang 19 và chạy nhóm có label `concurrency`. Hai bài contract golden descriptor Manager và Runtime đạt trên cả ba job GCC.

| Job ID | SHA-256 của log |
| --- | --- |
| Debug 139657366566 | `6ae42c656f1c2169dcccd85bb0b02626b9cee8917f623b416d9fa313d75f11f5` |
| Release 139657366451 | `d8d04efa1322f085e2365771f51447740532413431d10c7ff1fc6ff18abc1357` |
| ASan/UBSan 139657366509 | `8d209b637488f58909e01365546d6d4b302d66a96dced42a6072fcbac121d6e2` |
| TSan 139657366216 | `08e38463ed85954a45121efefb2971728f85d934625c0c8f64abac584e141316` |

JSON kết luận run, metadata job và log từng runner lưu tại `build/evidence/pl06-publication/`.

## Đối chiếu lỗi ASan/UBSan

40 ca C++ segfault gồm 11 ca Manager IPC, 15 ca Runtime query và 14 ca Runtime status. Ba bài tích hợp lỗi là `manager-config-process`, `ipc-query-process` và `ipc-status-process`. Log ghi tiến trình đóng stdout sớm hoặc trả mã bất thường. Không có backtrace để xác định nguyên nhân.

Chạy chọn lọc trên build ASan WSL hiện có với `ctest --test-dir build/g034-asan --output-on-failure -R 'GetterRetriesClockSampleOlderThanPublishedView|RejectsUnsupportedServerOptionsBeforeBinding|^manager-config-process$|^ipc-query-process$|^ipc-status-process$'` đạt **5/5** trong 19,36 s. Kết quả local chưa tái hiện lỗi và không thay cho kết quả GitHub.

[Run chẩn đoán 45749486081](https://github.com/test2012vnz/sbk_linux/actions/runs/45749486081) trên nhánh riêng `codex/pl06-asan-diagnosis`, commit `b47e71a`, tái hiện đúng 43 lỗi trong nhóm 49 bài kiểm IPC. GDB bắt được hai stack trong `salsa20_encrypt_bytes` qua `stream_avx512_xor_ic` của libsodium lúc ZeroMQ tạo CURVE HELLO. Hai ca chạy trực tiếp đều trả status 139. Chi tiết ở [kế hoạch và kết quả chẩn đoán](../development/pl06-asan-ci-plan.md).

[Run xác minh 45756348110](https://github.com/test2012vnz/sbk_linux/actions/runs/45756348110), commit `c2a5525`, đạt **49/49 ca IPC trong 45,26 giây** trên runner có AVX-512F. Archive giữ Salsa20 AVX2 và loại Salsa20 AVX-512 trong build GCC sanitizer. Bản sửa và tài liệu đi cùng commit `main`. Workflow chẩn đoán chỉ có trên nhánh thử.

## Phạm vi nghiệm thu và bàn giao

PL06 đã chốt ở phạm vi Linux native/lab sau checkpoint của commit sửa trên `main`. NT02 đã có thiết kế. QEMU, board/HIL, mất điện eMMC, nút factory reset giữ 10 giây và quiesce/purge của service thật có checkpoint riêng.

## Checkpoint sau bản sửa trên `main`

[Commit `cd7133c`](https://github.com/test2012vnz/sbk_linux/commit/cd7133c0576cfd5f615793a638441c9d95b6241d) dùng đúng CMake blob đã kiểm ở CP1. [Run 45758444875](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875) dùng workflow chuẩn trên `main`, kết thúc `success` lúc 12:50:22 ngày 26/11/2026 (UTC+7).

Debug lượt đầu có một lỗi áp lực hàng đợi ở `IpcQuery.ThirtyTwoPendingContextsAndPrincipalAdmission`. Log ghi `pending_peak` bằng 25 sau khi fixture chờ 30 ms, trong khi assertion yêu cầu 32. Ca này đạt 12/12 lượt chạy lại trên build Debug WSL đã có, tổng 4,47 giây, rồi đạt trong job Debug chạy lại trên GitHub. Hai lượt GitHub dùng cùng source và fixture. Release, ASan/UBSan và TSan giữ kết quả đã đạt của lượt đầu. Cả ba preset GCC bỏ qua probe tùy chọn `ipc-toolchain-contract`. Hai golden descriptor đạt trên cả ba preset GCC.

| Job thực thi | Đạt | Bỏ qua | Lỗi | CTest | SHA-256 log |
| --- | ---: | ---: | ---: | ---: | --- |
| [Debug lượt 2](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875/job/139712581955) | 645 | 1 | 0 | 78,24 s | `7b30f6852ed484ceef4188164c245fd932c03254fbe1b478ba8884f110d17ce5` |
| [Release](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875/job/139702513545) | 645 | 1 | 0 | 66,09 s | `74746fa1730f861c2b0f023054e230f91c2a002cebef4f1a40128eeace2535ba` |
| [ASan/UBSan](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875/job/139702513694) | 645 | 1 | 0 | 163,59 s | `ead2ed09a09af6b624ec1b3f33432b38f40f440d90952c5f4fd56f7b2d8e984e` |
| [TSan](https://github.com/test2012vnz/sbk_linux/actions/runs/45758444875/job/139702513395) | 292 | 0 | 0 | 65,49 s | `da90bfd6376e437b23881bed5b975d6843cf20d3fc5e11681142d1318486ba03` |

Evidence dưới `build/evidence/pl06-asan-fix-main/` giữ JSON, log các lượt và log Debug thất bại đầu tiên. Commit ghi kết quả chỉ sửa Markdown và dùng `[skip ci]`. Checkpoint xác nhận source `cd7133c`.
