#pragma once
#include "rauc_install_support.hpp"
#include "rauc_image_manifest.hpp"
#include <linux/openat2.h>
#include <sys/utsname.h>

namespace sbk::edge::rauc_image_lab {
using namespace sbk::edge::boot_effect_lab;
inline std::pair<std::string, std::uint64_t> file_hash(const std::string& relative, std::uint64_t maximum) {
    Fd root(::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)); need(root.get() >= 0, "image root");
    open_how how{}; how.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK; how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    Fd source(static_cast<int>(::syscall(SYS_openat2, root.get(), relative.c_str(), &how, sizeof(how)))); struct stat before{}, after{};
    need(source.get() >= 0 && !::fstat(source.get(), &before) && S_ISREG(before.st_mode) && before.st_uid == 0 && !(before.st_mode & 0022) && before.st_nlink == 1 && before.st_size > 0 && static_cast<std::uint64_t>(before.st_size) <= maximum, "protected image file");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free); need(context && EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) == 1, "image digest init");
    std::array<char, 65536> buffer{}; std::uint64_t bytes{};
    for (;;) { const auto count = ::read(source.get(), buffer.data(), buffer.size()); if (count < 0 && errno == EINTR) { continue; } need(count >= 0, "image file read"); if (!count) { break; } bytes += static_cast<std::uint64_t>(count); need(bytes <= maximum && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) == 1, "image digest bytes"); }
    need(!::fstat(source.get(), &after) && before.st_dev == after.st_dev && before.st_ino == after.st_ino && before.st_mode == after.st_mode && before.st_uid == after.st_uid && before.st_nlink == after.st_nlink && before.st_size == after.st_size && bytes == static_cast<std::uint64_t>(before.st_size) &&
        before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec && before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec, "image file changed");
    std::array<unsigned char, 32> digest{}; unsigned size{}; need(EVP_DigestFinal_ex(context.get(), digest.data(), &size) == 1 && size == digest.size(), "image digest final"); return {hs(digest), bytes};
}
inline Json verify_running_image(const std::string& slot, const std::string& boot) {
    const auto image = manifest(read_file("/etc/sbk-image-integrity.json", 8192)); need(image.has_value(), "image integrity manifest");
    need(slot == "A" || slot == "B", "known paired slot");
    utsname kernel{}; need(!::uname(&kernel) && image->at("kernel").at("release") == std::string(kernel.release), "booted kernel release pair");
    const auto [digest, bytes] = file_hash("boot/Image", 96 * 1024 * 1024); need(image->at("kernel").at("sha256") == digest && image->at("kernel").at("bytes") == bytes, "slot kernel hash/size");
    for (const auto& application : image->at("applications")) { const auto actual = file_hash(application.at("path").get<std::string>(), 32 * 1024 * 1024); need(application.at("sha256") == actual.first && application.at("bytes") == actual.second, "installed application file hash/size"); }
    return Json{{"event", "uboot_paired_image"}, {"slot", slot}, {"boot", boot}, {"layout", image->at("layout")}, {"kernel_sha256", digest}, {"kernel_release", std::string(kernel.release)}, {"kernel_bytes", bytes}, {"application_files", image->at("applications")}, {"running_services_verified", false}, {"production_admission", false}};
}

inline Json verify_paired_image(const Json& installed, const std::string& slot, const std::string& boot) {
    need(installed.at("version") == 2, "paired receipt version");
    const auto measured = verify_running_image(slot, boot);
    // Legacy installation pins A as fallback and B as the candidate.
    if (slot == "B") {
        need(installed.at("kernel_release") == measured.at("kernel_release") &&
             installed.at("kernel_sha256") == measured.at("kernel_sha256"), "candidate kernel policy pair");
    }
    return measured;
}
}
