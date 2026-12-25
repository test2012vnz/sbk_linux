#pragma once
// OP04: xác minh cặp chứng chỉ/private key HTTPS (PEM) trước khi xoay credential. Chỉ dùng
// OpenSSL::Crypto (không phụ thuộc Drogon). Không bao giờ đưa private key vào kết quả.
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace sbk::edge::manager::web {

struct TlsCredentialReport {
    bool valid{false};
    // "ok" hoặc: pem_too_large, cert_parse_failed, key_parse_failed, keypair_mismatch,
    // cert_expired, cert_not_yet_valid, weak_key.
    std::string reason{};
    std::string subject{};
    std::string sha256_fingerprint_hex{};  // 64 hex thường của DER X.509
    std::int64_t not_before_epoch{};
    std::int64_t not_after_epoch{};
    std::uint32_t key_bits{};
};

inline constexpr std::size_t kMaxTlsPemBytes = 64U * 1024U;

[[nodiscard]] TlsCredentialReport validate_tls_keypair_pem(
    std::string_view cert_pem,
    std::string_view key_pem,
    std::chrono::system_clock::time_point now_utc);

}  // namespace sbk::edge::manager::web
