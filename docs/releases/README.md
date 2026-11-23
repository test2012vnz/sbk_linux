# Release evidence

Manifest, checklist và tham chiếu kết quả build/test/QEMU/HIL của release thực tế. Ghi commit/toolchain/target/profile/hash và các gate còn thiếu. Binary/image/bundle đặt ngoài source repository, dẫn tới artifact store phù hợp khi có.

[Nghiệm thu G0.1 native](g0.1-native.md): build Debug/Release/ASan, hardware-config matrix, CLI và staging; chưa có image sản phẩm hoặc GitHub hosted CI.

[Đổi tên thành sbk-edge-linux](g0.1-rename.md): tên chính thức, public namespace/include/CLI, kiểm thử lại ba preset và checksum mới. Báo cáo G0.1 gốc giữ nguyên thông tin tại thời điểm trước đổi tên.

[Public include sbk_edge](include-layout.md): điều chỉnh cấu trúc header theo yêu cầu, giữ namespace và kiểm thử lại ba preset.

[G0.1 trên GitHub](g0.1-github.md): commit source, xác minh repo private và kết quả hosted CI Debug/Release thực tế.
