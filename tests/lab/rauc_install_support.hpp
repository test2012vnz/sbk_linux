#pragma once
#include "boot_effect_recovery.hpp"
#include "rauc_install_policy.hpp"
#include <memory>
#include <linux/fs.h>
#include <sys/ioctl.h>

namespace sbk::edge::rauc_install_support {
using namespace sbk::edge::boot_effect_lab;
inline std::string device_hash(const char* path, std::uint64_t expected_bytes = 64 * 1024 * 1024) {
    // Bypass filesystem buffer-cache metadata and avoid filling RAM with 64MiB
    // slot scans. Readback must describe the device, including the mounted A.
    Fd source(::open(path, O_RDONLY | O_DIRECT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)); struct stat stamp{}; std::uint64_t bytes{};
    need((expected_bytes == 64 * 1024 * 1024 || expected_bytes == 256 * 1024 * 1024) && source.get() >= 0 && !::fstat(source.get(), &stamp) && S_ISBLK(stamp.st_mode) && !::ioctl(source.get(), BLKGETSIZE64, &bytes) && bytes == expected_bytes, "slot device size");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free); need(context && EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) == 1, "slot hash init");
    alignas(4096) std::array<char, 65536> buffer{}; std::uint64_t done{};
    while (done < bytes) { const auto count = ::read(source.get(), buffer.data(), buffer.size()); if (count < 0 && errno == EINTR) { continue; } need(count > 0 && done + static_cast<std::uint64_t>(count) <= bytes && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) == 1, "slot hash read"); done += static_cast<std::uint64_t>(count); }
    std::array<unsigned char, 32> digest{}; unsigned size{}; need(EVP_DigestFinal_ex(context.get(), digest.data(), &size) == 1 && size == digest.size(), "slot hash final"); return hs(digest);
}
inline Json installed_receipt(int journal) {
    auto value = sbk::edge::rauc_install_lab::receipt(read_record_bytes(journal, "signed-install-receipt.json"));
    need(value.has_value(), "protected install receipt schema"); return std::move(*value);
}
}
