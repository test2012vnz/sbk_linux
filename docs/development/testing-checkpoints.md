# Checkpoint kiểm thử phát triển

Áp dụng từ ngày 23/11/2026 theo yêu cầu giảm thời gian kiểm thử ở các bước phát triển nhỏ. Chạy test theo phần thay đổi và chốt ma trận đầy đủ ở checkpoint; không chạy lại toàn bộ sau mỗi lần sửa file hoặc cập nhật tài liệu.

## Gom triển khai theo đợt trước build và test

Bổ sung ngày01/12/2026 theo yêu cầu người dùng: ưu tiên viết phần lớn luồng chức
năng của một đợt đã lập kế hoạch, nối các component liên quan rồi mới build/test
tại checkpoint. Không dùng mỗi file, API, schema hoặc component con vừa viết xong
làm lý do chạy một vòng Debug/ASan/ARM riêng. Các checkpoint được chọn theo luồng
có đầu ra kiểm được; không chia nhỏ chỉ để tạo thêm lượt nghiệm thu.

1. Trước triển khai ghi phạm vi, các bước được gom và mốc build/test trong kế
   hoạch. Trong lúc viết source/test/technical docs, review tĩnh và giữ scope
   tập trung; chưa chạy sanitizer, cross-build hoặc full CTest cho từng bước con.
2. Tới mốc kiểm nhanh CP0/CP1, gọi incremental build **một lượt cho nhóm target
   bị ảnh hưởng**, rồi chạy test trực tiếp của nhóm và boundary cần thiết. Nếu lỗi
   compile/test phải sửa và build lại phần bị ảnh hưởng; không cam kết chỉ một
   lần gọi build kể cả khi có lỗi. Không clean/reconfigure toàn bộ khi không cần.
3. Chốt đợt tích hợp CP2 mới gom một full Debug cùng Release build/smoke và
   ARM64/QEMU khi luồng đã nối ổn định. ASan/UBSan chọn các parser/memory/lifetime
   boundary của cả đợt; TSan chọn concurrency/stop/queue của cả đợt. Không chạy
   matrix này lại cho từng component con. CP3 milestone/release giữ các gate
   đầy đủ theo phạm vi và dùng lại kết quả CP2 còn hợp lệ.
4. Có thể kiểm sớm hơn khi một lỗi compile/test đang chặn phát triển hoặc cần
   regression để chứng minh lỗi cụ thể. Memory/race đang tái hiện hoặc boundary
   quan trọng chưa thể xác minh bằng review có thể cần sanitizer ngay; ghi lý do
   nâng mức, không lấy nguy cơ giả định làm mặc định chạy lại mọi variant.

Giữ Debug/native, sanitizer, ARM user-mode và guest/QEMU/board evidence riêng.
Một đợt chưa build/test phải ghi rõ đang triển khai, không nhận là đã pass. Giữ
nguyên kiểm đúng version/ABI, RAM256MiB và tối đa hai Ethernet WAN/LAN ở mốc QEMU;
việc giảm tần suất kiểm không bỏ các điều kiện nghiệm thu cuối. Các job đã chạy
trước khi đổi chính sách được thu kết quả và tái sử dụng nếu inputs liên quan còn
khớp, không hủy/restart chỉ để đổi tên checkpoint.

### Rút ngắn đường kiểm tích hợp trên VMware

1. Pin source closure và artifact đầu vào một lần cho checkpoint. Có thể build
   native và ARM64 song song khi dùng cache riêng và snapshot chỉ đọc, với số
   job phù hợp RAM. Chỉ ký khi CP1 và hash parity đã đạt. R15 dùng cách này,
   lệnh ARM64 sau gate native chỉ kiểm build incremental đã hoàn tất.
2. Khi một QEMU đang chạy, chuẩn bị độc lập oracle, manifest và regression của
   gate kế tiếp trong overlay riêng. Giữ payload/source mirror đã pin cho
   guest hiện tại. Với r15, nhóm kiểm witness dữ liệu đã được chạy trong
   sandbox native riêng khi QEMU vẫn dùng payload cũ.
3. Runner tự nối các bước phụ thuộc khi checkpoint trước đạt. Dùng lại signed
   bytes, kết quả component và state branch đã xác minh nếu chúng thật sự cùng
   input/flags/profile. Khi cần nhánh kiểm thử mới, chỉ copy ảnh đã dừng,
   đối chiếu parent hash trước/sau và giữ một owner ghi mỗi ảnh. Khi fail,
   lưu phase cuối, timestamp, provenance và readback. Khoanh đúng file hoặc
   boundary cần sửa trước khi dựng lại cohort.
4. Đưa thời gian từng pha, điều kiện PASS thực và gate còn thiếu vào báo cáo
   chung của Admin Coordinator. Dọn tệp chuyển, scratch và ảnh hết tham chiếu
   ngay sau khi bằng chứng được lưu. Giữ cache và ảnh vẫn được dùng cho nhánh
   kế tiếp để tránh build, ký hoặc cài lại cùng nội dung.

## Các mức kiểm thử

| Mức | Khi chạy | Kiểm tra cần làm | Điều kiện qua mốc |
| --- | --- | --- | --- |
| CP0 Vòng kiểm nhanh | Tới mốc đã đặt cho một nhóm sửa hoặc cần chứng minh/chẩn đoán lỗi cụ thể | Incremental build nhóm target bị ảnh hưởng, regression trực tiếp và test lân cận liên quan trên Debug | Build thành công; hành vi vừa sửa có bằng chứng; không còn lỗi đã biết trong phạm vi |
| CP1 Xong nhóm component | Khi hoàn tất nhóm bước/component cùng một luồng trong đợt | Debug test của nhóm và smoke boundary phụ thuộc; dùng lại CP0 nếu source không đổi; không mặc định ASan/ARM từng component con | Contract/nhóm component pass, technical docs được cập nhật; chưa tự ghi full-suite pass |
| CP2 Chốt đợt tích hợp | Khi luồng tích hợp có thay đổi contract/public API/schema/ownership đã nối xong và chuẩn bị chốt đợt | Full Debug một lần; Release build/smoke và ARM/QEMU theo phạm vi. Gom ASan subset memory/lifetime/parser và TSan subset concurrency/stop/queue cho cả đợt | Luồng tích hợp và regression pass; lỗi chặn được xử lý trước khi chuyển bước |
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

## Dọn dẹp sau checkpoint

1. Khi các tiến trình build/test của checkpoint đã kết thúc, lưu log, báo cáo, manifest và checksum cần cho nghiệm thu hoặc điều tra lỗi.
2. Rà đầu ra do lần chạy tạo trên Windows và Linux build mirror nếu có. Xóa theo đường dẫn đã xác minh các tệp tạm, fixture còn sót, tải xuống dang dở và bản sao dùng một lần đã hết mục đích.
3. Giữ source, dữ liệu của người dùng, artifact còn tham chiếu và build/cache dùng cho lần kiểm incremental tiếp theo. Dọn theo danh sách cụ thể, tránh clean cả cây build vì một checkpoint đã xong.
4. Kiểm lại kết quả dọn dẹp. Ghi trong [SESSION.md](../../SESSION.md) nếu việc dọn làm thay đổi đường dẫn artifact hoặc đầu vào của bước tiếp theo.

## Checkpoint hiện tại và CI

G0.2 S1–S4/T1–T8 đã chốt CP3: local có 280/280 Debug/Release/ASan, 159/159 TSan và nonroot/staging; [GitHub CI bee60bf](../releases/g0.2-review3-github.md) pass cả bốn job với tổng tương ứng. Commit/push dùng lại source snapshot đã nghiệm thu rồi kiểm CI đúng commit, không chạy lại full local matrix.

Workflow hiện có vẫn chạy full Debug/Release/ASan và TSan subset trên mỗi push/PR. Chính sách trên đã áp dụng cho vòng phát triển local; chưa có tự động phân mức trong CI. Commit chỉ Markdown ghi kết quả có thể dùng `[skip ci]`; không dùng skip để tránh kiểm thay đổi code/build/schema/test.

Nếu tự động hóa CI theo checkpoint ở đợt sau, phạm vi trình duyệt là `.github/workflows/native.yml`, `tests/CMakeLists.txt`/`CMakePresets.json` chỉ khi cần label/preset mới, cùng technical docs. Hướng đề xuất: push/PR thường chạy Debug; full Release/ASan/TSan được yêu cầu ở CP3 hoặc khi đổi dependency/toolchain/concurrency tương ứng; workflow_dispatch có chế độ checkpoint đầy đủ. Cần giữ kiểm PR có kết quả rõ ràng, không để job bị bỏ qua được diễn giải như test đã pass. Đây là kế hoạch thay build/CI, cần người dùng “duyệt” theo AGENTS.md trước triển khai.
