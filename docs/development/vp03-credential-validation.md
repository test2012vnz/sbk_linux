# VP03.1 — Validator credential IPsec

Ngày 28/11/2026. Module C++20 `sbk::edge::vpn` cung cấp `validate_credential` cho bước kiểm tra vật liệu xác thực IKE của gateway. Target `sbk::edge::vpn` dùng OpenSSL Crypto theo minimum 3.0 hiện có của dự án. Validator chạy đồng bộ trong thao tác provision có giới hạn. [API](../../libs/vpn/include/sbk_edge/vpn/credential_validation.hpp) · [Kế hoạch VP03](vp03-ipsec-credential-plan.md).

## Đầu vào và ownership

- Request mượn buffer của một leaf certificate, một private key và tối đa 4 chứng thư trung gian. Policy mượn tối đa 4 trust anchors của issuer local, DNS identity và một mẫu UTC theo giây. Caller tin cậy chọn anchors và chỉ cấp mẫu UTC khi đồng hồ đạt policy. Validator dùng mẫu này cho toàn bộ chuỗi và không giữ view sau khi trả kết quả.
- Mỗi chứng thư giới hạn 16 KiB. Key tối đa 32 KiB. Trần 128 KiB gồm toàn bộ blob đầu vào và identity. Identity dài tối đa 253 byte theo grammar của network v2. Kiểm trần trước khi decode.
- Mỗi blob chứa một đối tượng X.509 hoặc PKCS#8 tùy trường, với PEM hoặc DER. Parser yêu cầu PEM bắt đầu bằng đúng label được hỗ trợ và chỉ cho phép khoảng trắng ASCII sau dòng kết thúc. DER cần tiêu thụ hết blob. Key PKCS#8 mã hóa trả `encrypted_private_key`. Caller vẫn sở hữu bộ nhớ chứa khóa gốc. Decoder PEM dùng vùng tạm do OpenSSL quản lý và xóa đầu ra tạm trước khi trả bộ nhớ. [OpenSSL PEM](https://docs.openssl.org/master/man3/PEM_read_bio_ex/).

## Profile kiểm tra

1. DNS SAN dNSName phải khớp từng byte với identity cấu hình. Identity dùng chữ thường và nhiều nhãn theo grammar network v2. Chứng thư có thể chứa nhiều SAN. Common Name và wildcard không được dùng thay cho DNS SAN chính xác.
2. Khóa RSA hỗ trợ từ 2048 đến 8192 bit. Giới hạn trên giữ chi phí xác minh hữu hạn. Khóa EC hỗ trợ P-256 và P-384. Chữ ký chứng thư dùng SHA-256, SHA-384 hoặc SHA-512 qua RSA PKCS#1, RSA-PSS hoặc ECDSA. Kiểm tra profile trên leaf và từng chứng thư issuer được truyền vào.
3. Leaf cần quyền `digitalSignature`. Issuer cần Basic Constraints CA và quyền `keyCertSign`. Nếu có EKU thì phải cho phép IKE với OID `1.3.6.1.5.5.7.3.17`. Chuỗi được kiểm ở chế độ X.509 strict. Trust store dựng từ issuer anchors đã cấp. Intermediate chỉ giúp dựng đường dẫn. [OpenSSL chain validation](https://docs.openssl.org/3.0/man3/X509_verify_cert/).
4. Mẫu UTC phải biểu diễn được trên `time_t`, từ Unix epoch đến cuối năm 9999. Cửa sổ chứng thư tính từ `notBefore` bao gồm tới `notAfter` loại trừ. Public key của leaf phải khớp private key và OpenSSL kiểm tra tính nhất quán của cặp khóa. [OpenSSL key validation](https://docs.openssl.org/3.0/man3/EVP_PKEY_check/).

Kết quả thành công chứa SHA-256 của leaf certificate và thời điểm hết hạn sớm nhất trong chuỗi đã xác minh. Kết quả lỗi là enum, gồm lỗi giới hạn, định dạng, key, identity, time, usage và trust. API không trả blob key, passphrase, nội dung chứng thư hoặc chuỗi chẩn đoán OpenSSL. Module chưa được nối vào kho credential, net-agent hay Manager. Kiểm CRL, quyền VICI và proof đã áp dụng thuộc các bước tích hợp. Schema, IPC và hành vi VP02 giữ nguyên.

## Checkpoint CP1

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug --target sbk-edge-vpn-credential-tests sbk-edge-site-config-tests
ctest --preset linux-debug -L vpn_credentials --no-tests=error
ctest --preset linux-debug -R '^NetworkV2Test[.]' --no-tests=error

cmake --preset linux-asan
cmake --build --preset linux-asan --target sbk-edge-vpn-credential-tests
ctest --preset linux-asan -L vpn_credentials --no-tests=error
```

Checkpoint ngày 28/11/2026 dùng Ubuntu 24.04 trên WSL2, OpenSSL 3.0.13, khóa tạo riêng trong unit test và UTC fixture cố định. Debug validator đạt **17/17**. Debug network v2 đạt **10/10**. ASan/UBSan validator đạt **17/17**. Tổng thời gian chạy CTest của ba nhóm khoảng 7 giây sau build. Log, JUnit và 6 checksum đầu vào được lưu trong `build/evidence/vp03.1/`.

Lượt Debug đầu phát hiện thư viện từ chối junk ngay sau dấu đóng PEM bằng lỗi định dạng chung. Validator nay kiểm phần cuối của PEM trước khi gọi decoder để trả `trailing_data` nhất quán. Ca này đạt ở Debug và sanitizer sau sửa. Checkpoint dùng các nhóm liên quan trực tiếp. QEMU, VICI, rotation, durability eMMC và board/HIL chưa có evidence ở bước này.
