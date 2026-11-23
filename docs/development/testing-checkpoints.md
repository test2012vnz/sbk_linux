# Checkpoint kiểm thử phát triển

Áp dụng từ ngày 23/11/2026 theo yêu cầu giảm thời gian kiểm thử ở các bước phát triển nhỏ. Chạy test theo phần thay đổi và chốt ma trận đầy đủ ở checkpoint; không chạy lại toàn bộ sau mỗi lần sửa file hoặc cập nhật tài liệu.

## Các mức kiểm thử

| Mức | Khi chạy | Kiểm tra cần làm | Điều kiện qua mốc |
| --- | --- | --- | --- |
| CP0 Vòng sửa nhỏ | Sau một thay đổi code có ý nghĩa | Incremental build target bị ảnh hưởng, regression trực tiếp và test lân cận liên quan trên Debug | Build thành công; hành vi vừa sửa có bằng chứng; không còn lỗi đã biết trong phạm vi |
| CP1 Xong một component | Khi hoàn tất một nhóm bước trong cùng component | Debug test của component và smoke một boundary phụ thuộc; dùng lại CP0 nếu source không đổi | Contract/component pass, technical docs được cập nhật; chưa tự ghi full-suite pass |
| CP2 Tích hợp | Khi nối component, đổi contract/public API/schema/ownership hoặc chuẩn bị chốt một đợt | Full Debug một lần; Release build và smoke liên quan. ASan subset khi đổi memory/lifetime/parser; TSan subset khi đổi concurrency/stop/queue | Luồng tích hợp và regression pass; lỗi chặn được xử lý trước khi chuyển bước |
| CP3 Chốt milestone hoặc release candidate | Kết thúc G0.x, thay dependency/toolchain diện rộng, trước phát hành | Full Debug/Release/ASan và TSan concurrency; nonroot/staging/ABI theo phạm vi milestone | Snapshot source ổn định, evidence gắn đúng commit/config/toolchain; kiểm target riêng nếu milestone yêu cầu |

Thời gian CP0 hướng tới vài giây đến khoảng 15 giây sau incremental build; đây là mục tiêu, không phải timeout buộc bỏ test. CP1 chỉ chạy nhóm cần thiết, không tự chạy ba build variant. CP2/CP3 là điểm gom kiểm thử, không biến mỗi commit nhỏ thành một milestone.

Lỗi mới có thể yêu cầu nâng mức kiểm ngay: memory corruption → ASan; nghi race/lifetime khi stop → TSan nhóm liên quan; thay compiler/dependency/common header có ảnh hưởng rộng → kiểm nhiều target. Không dùng checkpoint để bỏ qua regression của lỗi đang sửa.

## Chọn nhóm theo thay đổi

| Thay đổi | CP0 hoặc CP1 tối thiểu |
| --- | --- |
| Loader/schema | Config unit và case schema/CLI bị ảnh hưởng; schema hợp lệ/sai, size/ID/binding |
| Registry/status/store | Registry/status/store test liên quan, conflict và immutable lifetime khi thay ownership |
| Runtime/worker | Case startup/stop/heartbeat/queue trực tiếp; thêm concurrency test khi thay đồng bộ |
| CLI/stdout/signal | Unit output/exit-policy và process case liên quan; không chạy build-variant nếu build graph không đổi |
| CMake/variant/dependency | Configure/build target liên quan, build-variant-contract; nâng CP3 khi đổi diện rộng |
| Chỉ tài liệu | Đọc lại nội dung, kiểm link/path và diff; không build hoặc chạy CTest lại |

Chọn bằng tên test thực trong repo; xem danh sách trước khi lọc để tránh regex chọn rỗng. Không tạo test mới chỉ để lặp lại implementation hoặc kiểm scaffold.

## Lệnh có sẵn

Các ví dụ chạy từ root repo trên Linux/WSL2, không cần thêm preset/script mới:

```sh
# CP0: build đúng target và chạy một nhóm startup liên quan.
cmake --build --preset linux-debug --target sbk-edge-runtime-core-tests
ctest --preset linux-debug -N -R 'StartupBoundaries/'
ctest --preset linux-debug -R 'StartupBoundaries/' --no-tests=error

# CP1: chạy executable unit của component, không discovery mỗi case thành process.
cmake --build --preset linux-debug --target sbk-edge-runtime-core-tests
./build/linux-debug/tests/sbk-edge-runtime-core-tests

# CP2: Debug đầy đủ một lần khi chốt tích hợp.
ctest --preset linux-debug

# Khi cần sanitizer theo phần thay đổi.
ctest --preset linux-asan -R '^ResourceStatus\.' --no-tests=error
ctest --preset linux-tsan -R 'StartupBoundaries/' --no-tests=error
```

Trước lệnh sanitizer phải configure/build target tương ứng nếu source/flag đã đổi; không chạy binary cũ rồi ghi là source mới đã pass. Lần đầu chọn nhóm nên giữ CTest discovery/filter để đối chiếu tên; chạy executable gộp phù hợp với test không cần cô lập process. Stdout/signal/process tests vẫn chạy trong process riêng.

CP3 dùng các preset đầy đủ tại [linux-build.md](linux-build.md). Nếu Debug đã chạy ở CP2 và source/build inputs không đổi, dùng lại kết quả đó; không chạy lần hai chỉ vì đổi tên checkpoint. Native, QEMU, board và HIL có evidence riêng.

## Tái sử dụng kết quả

Ghi checkpoint, phạm vi file/component, source commit hoặc input hash, lệnh, kết quả và test chưa chạy trong [SESSION.md](../../SESSION.md). Kết quả cũ chỉ dùng lại khi source, schema, fixture, dependency, compiler/flags và môi trường liên quan vẫn khớp. Một test subset pass chỉ chứng minh subset; không gắn nhãn 280/280 cho vòng CP0.

Sau khi test đã pass, chỉ chạy lại hoặc mở rộng khi có source/input thay đổi, lỗi mới hoặc nghi vấn chưa được giải quyết. Tài liệu hoặc ghi kết quả CI không làm mất hiệu lực evidence source. Không lặp stress/performance/ptrace probe ở mọi vòng; dùng khi thay đúng behavior hoặc có dấu hiệu regression.

## Checkpoint hiện tại và CI

G0.2 S1–S4/T1–T8 đã chốt CP3: local có 280/280 Debug/Release/ASan, 159/159 TSan và nonroot/staging; [GitHub CI bee60bf](../releases/g0.2-review3-github.md) pass cả bốn job với tổng tương ứng. Commit/push dùng lại source snapshot đã nghiệm thu rồi kiểm CI đúng commit, không chạy lại full local matrix.

Workflow hiện có vẫn chạy full Debug/Release/ASan và TSan subset trên mỗi push/PR. Chính sách trên đã áp dụng cho vòng phát triển local; chưa có tự động phân mức trong CI. Commit chỉ Markdown ghi kết quả có thể dùng `[skip ci]`; không dùng skip để tránh kiểm thay đổi code/build/schema/test.

Nếu tự động hóa CI theo checkpoint ở đợt sau, phạm vi trình duyệt là `.github/workflows/native.yml`, `tests/CMakeLists.txt`/`CMakePresets.json` chỉ khi cần label/preset mới, cùng technical docs. Hướng đề xuất: push/PR thường chạy Debug; full Release/ASan/TSan được yêu cầu ở CP3 hoặc khi đổi dependency/toolchain/concurrency tương ứng; workflow_dispatch có chế độ checkpoint đầy đủ. Cần giữ kiểm PR có kết quả rõ ràng, không để job bị bỏ qua được diễn giải như test đã pass. Đây là kế hoạch thay build/CI, cần người dùng “duyệt” theo AGENTS.md trước triển khai.
