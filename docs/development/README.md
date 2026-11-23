# Development documents

Hướng dẫn môi trường Linux, build/test, dependency, simulator/QEMU và đóng góp theo quy tắc duyệt kế hoạch.

[Cấu trúc repository và quy ước module](repository-layout.md) mô tả các thư mục đã dựng và phần dự kiến khi triển khai.

- [Build và kiểm thử Linux](linux-build.md).
- [Checkpoint kiểm thử](testing-checkpoints.md): vòng nhỏ focused, full matrix tại milestone; [SESSION](../../SESSION.md) lưu trạng thái bàn giao.
- [Kế hoạch G0.3 IPC chỉ đọc](g0.3-ipc-plan.md): contract, codec, query và bootstrap/subscription; source cần duyệt riêng.
- [Hardware config v1](hardware-config-v1.md).
- [Backend tài nguyên mô phỏng G0.2 bước 3](mock-resource-backend.md).
- [HardwareRegistry và snapshot G0.2 bước 4](hardware-registry.md).
- [Runtime lifecycle lab G0.2 bước 5](runtime-lab-engine.md).
- [RuntimeCore và build variant P1](runtime-core-variants.md): core dùng interface, facade lab và gate production khi chưa có backend thật.
- [CLI runtime lab P2/G0.2 bước 6](runtime-lab-cli.md): duration, JSONL, signal bridge, exit code/output I/O; [nghiệm thu](../releases/p2-runtime-cli-native.md).
- [Review G0.2 R1–R4](g0.2-precommit-review.md) đã duyệt và triển khai; [file input/error/optimization](file-input-and-review-fixes.md) cùng [nghiệm thu 227/227 native](../releases/g0.2-review-native.md).
- [Chốt G0.2 Git/CI](../releases/g0.2-github.md): source 603bb32 và hai hosted job Debug/Release đã pass 227/227.
- [Rà soát G0.2 lần hai](g0.2-second-review.md): S1–S4 đã duyệt và triển khai; [nghiệm thu native](../releases/g0.2-second-review-native.md) ghi mốc 252/252 ba preset, regression red/green và quan sát tối ưu. Source đã gộp vào bee60bf.
- [Rà soát sâu lần ba](g0.2-third-review.md) và [đối chiếu nhận xét A–E](g0.2-review-a-e.md): T1–T8 đã duyệt, triển khai và [nghiệm thu native](../releases/g0.2-third-review-native.md); [Git/CI bee60bf](../releases/g0.2-review3-github.md) pass 280/280 Debug/Release/ASan, 159/159 TSan.
- [Kế hoạch tách lab/mock, flow và build production](production-build-plan.md): P1–P2 đã có core/variant/CLI; backend thật, pipeline cross-build và packaging thuộc các bước sau.
- [Baseline Aster ESP32](aster-baseline.md).
- [Nghiệm thu G0.1 native](../releases/g0.1-native.md).
