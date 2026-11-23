# Bổ sung phạm vi P2: race dừng RuntimeCore

Ngày lập/cập nhật: 23/11/2026. Trạng thái: đã được người dùng duyệt bổ sung và hoàn thành native trong P2; xem [nghiệm thu](../releases/p2-runtime-cli-native.md).

## Bằng chứng và nguyên nhân

Integration P2 chạy executable với --duration-ms 20 đã tái hiện: startup Running thành công, duration hết, workers được thu hồi nhưng terminal Failed/exit 7 với worker_failed và detail null. Log tại build/evidence/p2-runtime-cli/short-duration-investigation.log. Không phải lỗi parser, SIGPIPE hoặc thiếu backend.

Trong RuntimeCore::coordinate, stop có thể tới sau lần kiểm stop và trước collect/required_failure. Worker chuyển Stopped vì cancellation hợp lệ; coordinator đang ở nhánh Running lại xem trạng thái đó là required worker failure. Đây là race ở vòng monitor sau startup, khác cửa sổ startup cancellation đã sửa ở P1.

## Phạm vi source đề nghị bổ sung

- apps/runtime/runtime_core.cpp: phân biệt trạng thái do stop/cancel đã được yêu cầu với lỗi required thật trong vòng monitor và shutdown publication; không báo Failed chỉ vì worker đã dừng hợp lệ.
- tests/unit/runtime/runtime_core_test.cpp: worker double phát stop trong observation sau startup, tái hiện đúng interleaving mà không dựa vào sleep; thêm case kiểm genuine resource fault vẫn Failed khi stop xảy ra gần đó.
- docs/development/runtime-core-variants.md, runtime-lab-engine.md và evidence P2: mô tả điều chỉnh phân loại shutdown/error và kết quả thực tế.

## Cách triển khai và tương thích

Coordinator kiểm stop tại thời điểm phân loại observation, bỏ qua riêng trạng thái Stopped/cancelled hợp lệ do shutdown; giữ lỗi thiết bị/heartbeat/publication đã quan sát được cùng primary/cleanup failure. Không chỉ đổi exit code ở CLI hoặc nới duration để che Failed trong engine. Một coordinator vẫn là writer, immutable view và cleanup/owner lifetime giữ nguyên.

Không đổi public API, schema/config/dependency, deadline hoặc fail-safe. Không migration dữ liệu, không bổ sung driver/production/board. Đây là phần code chung ngoài các file CLI/signal adapter của P2 đã trình trước đó.

## Nghiệm thu

Regression xác định phải phân biệt clean stop và genuine fault; các core/lab test cũ tiếp tục pass. Chạy lại CLI duration ngắn, SIGINT/SIGTERM, startup interruption và toàn bộ Debug/Release/ASan với source snapshot cuối. Không công bố P2 hoàn tất trước khi lỗi này được xử lý và các gate đạt.

Kết quả: clean-stop regression thất bại trước sửa; genuine-fault case vẫn Failed đúng policy. Sau sửa cả hai case pass, toàn bộ 218/218 CTest trên Debug/Release/ASan và 13 process case Release UID 65534 đạt. Public API, schema và dependency lock không đổi.
