# C3C1 — Root reader declaration và offline ELF measurement

Ngày02/12/2026. [Plan](ota-root-reader-gate-plan.md),
[technical](ota-root-reader-gate.md). CP1 này đạt contract/parser/measurement,
chưa actual startup/install compatibility gate hoặc đóng OTA/P0.

## Source và hành vi

Evidence `build/evidence/ota-c3c-root-readers/r2/`,676 source inputs, manifest SHA
`e1046f90600980c6039b99b1424664a11d255ec86e02d468ccd599685b814f73`.
Base commit7be91564e60e81596e955ad0841f7b60a1622ade, worktree chưa commit.
Delta tám source/config/test files đối chiếu C3B2; source giữ nguyên trong lúc
kiểm thử, source/binary pins và kết quả ở checkpoint.json.

Root helper có exact nonprivileged --reader-support và ELF PT_NOTE chứa cùng
contract. Strict C++/Python readers, closed six format IDs, version/read/write
ranges và pure three-side assessment; known absence vẫn kiểm mọi prospective
writer. Offline file measurement không execute input, bounded note/streaming hash
trên same fd và kiểm thay file/nội dung. Wire1/2, existing journal/receipt4,
outcome1/GC1–2 và persisted data không đổi; actual Root owner chưa gọi assessment.

## Kết quả thực tế

| Kiểm tra | Kết quả |
| --- | --- |
| Native incremental hai targets | 22,652s, đạt |
| Reader declaration/assessment/ELF GTest | 24/24,0,120s command wall |
| CTest contract groups | 2/2,1,897s command wall |
| Python file/ELF boundary cases | 10/10 trong CTest, không execute fake ELF |
| Actual native Root contract cases | 3/3: host role denial, nonroot query, readelf/strip |
| ASan/UBSan incremental reader target | 17,533s, đạt |
| ASan/UBSan direct cases | 24/24,0,266s command wall, leak/halt-on-error |
| ARM64 incremental Root helper | 41,096s, đạt |
| ARM64 strip trên Linux filesystem | 0,036s, đo artifact đạt |

Các case kiểm duplicate/escaped keys, unknown/closed fields, scalar/type/version,
range endpoints, disabled writer, incomplete inventory/missing reader, future
writer dù absent, truncated/overflow/unaligned ELF, duplicate notes, aggregate
64KiB note budget, file link/permission/size và content/path replacement.

Actual native helper sau strip vẫn có PT_NOTE/section/owner đúng; query ở UID/GID
65534 khi runner Root trả đúng raw descriptor + newline. Modes khác và query thêm
argument bị chặn trước native device/state access. Native/ARM raw descriptor SHA
đều `46237bbd4b8eac222be7cab5cee8ece15f313dbec092612f8310c6dee42b7e66`.
ARM helper stripped6.048.392 bytes, SHA
`dc81f71a51aa967665677d99868e46814ddab1d2d435992f10e2cdc09dfa096d`.
Measurement native/ARM, readelf, unit JSON và detailed CTest child log đã lưu.

R1 build dừng vì warning misleading-indentation ở JSON callback, đã sửa trước
R2; không giảm warning policy. R2 ARM build/strip đầu thành công nhưng phép đo
file trên DrvFS bị permission gate từ chối. Chuyển strip/measure sang private
Linux temporary directory, giữ nguyên gate, không rebuild lại; export sang D
chỉ là byte artifact với hash đối chiếu, không chứng nhận Unix mode trên DrvFS.

## Giới hạn và bước tiếp theo

Chưa execute ARM helper hoặc chạy full-system QEMU trong checkpoint này; binary
ABI/note proof không là QEMU256MiB/two NIC startup/rollback proof. Không mới full
matrix/TSan/CI/commit/push/board/HIL/tunnel hoặc host block write. Các job đều
terminal/reaped, không build/test lại sau cập nhật Markdown.

C3C2 phải capture actual protected helper/metadata từ current và fallback readonly
slots, bind full image/signature/ABI, inventory Root journal dưới same owner lease,
gate trước GC/admission/recovery và recapture sát grant. Candidate/install preflight
cũng cần actual signed artifact trước inactive write. Không tin caller-supplied
declaration, không bỏ Root owner khỏi required set và không coi host measurement
là actual admission. C3C3 cần legacy missing/unsupported reader denial cùng actual
same-reader/rollback/reciprocal-update evidence. Cross-boot unresolved sector,
redundant NOR/powercut và production service/storage-pressure policies còn mở.
