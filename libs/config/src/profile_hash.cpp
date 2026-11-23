#include <sbk_edge/config/hardware_loader.hpp>

#include <openssl/evp.h>

#include <array>

namespace sbk::edge::config {

std::optional<std::string> OpenSslProfileHasher::digest(std::string_view bytes) const {
    if (bytes.size() > max_config_bytes) { return std::nullopt; }
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex2(context.get(), EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(context.get(), bytes.data(), bytes.size()) != 1) { return std::nullopt; }
    std::array<unsigned char, 32> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &size) != 1 || size != digest.size()) { return std::nullopt; }
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (const auto value : digest) {
        result.push_back(hex[static_cast<std::size_t>(value >> 4)]);
        result.push_back(hex[value & 15U]);
    }
    return result;
}

}  // namespace sbk::edge::config
