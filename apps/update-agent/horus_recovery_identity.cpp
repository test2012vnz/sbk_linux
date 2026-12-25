#include <sbk_edge/update/development/horus_recovery_identity.hpp>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::update::development {
namespace {
namespace native = platform::linux;
using Json = nlohmann::json;

const std::filesystem::path authority_directory{"/run/horus-recovery"};
constexpr std::array<std::string_view, 3> authority_files{"manifest.json", "manifest.sig", "public.pem"};
constexpr std::uint64_t executable_limit = 10U * 1024U * 1024U;

std::optional<std::string> read_authority(std::string_view name, const UpdateWindow& window) {
    const auto file = native::read_pinned_configuration({authority_directory, std::string(name), 0}, window);
    if (!file.configuration || file.configuration->bytes().size() > 8192) { return {}; }
    return std::string(file.configuration->bytes());
}

std::string to_hex(const Digest& digest) {
    constexpr std::string_view digits{"0123456789abcdef"};
    std::string result;
    result.reserve(2 * digest.size());
    for (const auto byte : digest) {
        result += digits[byte >> 4U];
        result += digits[byte & 15U];
    }
    return result;
}

std::optional<Digest> from_hex(const Json& field) {
    if (!field.is_string()) { return {}; }
    const auto& text = field.get_ref<const std::string&>();
    Digest result{};
    if (text.size() != 2 * result.size()) { return {}; }
    constexpr std::string_view digits{"0123456789abcdef"};
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto high = digits.find(text[2 * index]);
        const auto low = digits.find(text[2 * index + 1]);
        if (high == digits.npos || low == digits.npos) { return {}; }
        result[index] = static_cast<std::uint8_t>(high * 16 + low);
    }
    return result;
}

std::string sha256(std::string_view bytes) {
    Digest digest{};
    unsigned length{};
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != digest.size()) { return {}; }
    return to_hex(digest);
}

bool verify_manifest(std::string_view public_pem, std::string_view manifest, std::string_view signature) {
    const std::unique_ptr<BIO, decltype(&BIO_free)> pem(BIO_new_mem_buf(public_pem.data(), static_cast<int>(public_pem.size())), BIO_free);
    if (!pem) { return false; }
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(PEM_read_bio_PUBKEY(pem.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    return key && context && EVP_PKEY_is_a(key.get(), "RSA") && EVP_PKEY_get_bits(key.get()) == 2048 &&
        signature.size() == static_cast<std::size_t>(EVP_PKEY_get_size(key.get())) &&
        EVP_DigestVerifyInit(context.get(), nullptr, EVP_sha256(), nullptr, key.get()) == 1 &&
        EVP_DigestVerify(context.get(), reinterpret_cast<const unsigned char*>(signature.data()), signature.size(),
            reinterpret_cast<const unsigned char*>(manifest.data()), manifest.size()) == 1;
}

bool same_executable(int fd, const native::ExecutableFileIdentity& image) {
    struct stat entry{};
    return !::fstat(fd, &entry) && S_ISREG(entry.st_mode) && entry.st_uid == 0 && !(entry.st_mode & 0222U) &&
        entry.st_size > 0 && static_cast<std::uint64_t>(entry.st_size) == image.bytes &&
        entry.st_dev == image.device && entry.st_ino == image.inode && entry.st_mode == image.mode &&
        entry.st_uid == image.uid && entry.st_gid == image.gid && entry.st_nlink == image.links &&
        entry.st_mtim.tv_sec == image.modified_seconds && entry.st_mtim.tv_nsec == image.modified_nanoseconds &&
        entry.st_ctim.tv_sec == image.changed_seconds && entry.st_ctim.tv_nsec == image.changed_nanoseconds;
}

bool verify_running_executable(const native::ExecutableFileIdentity& image, const Digest& expected,
    const UpdateWindow& window) {
    // procfs names the actual loaded ELF, independently of argv and the data path.
    const int fd = ::open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) { return false; }
    struct Close { int fd; ~Close() { (void)::close(fd); } } held{fd};
    if (image.bytes > executable_limit || !same_executable(fd, image)) { return false; }
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1) { return false; }
    std::array<unsigned char, 64 * 1024> block{};
    std::uint64_t remaining = image.bytes;
    while (remaining && window.live()) {
        const auto size = ::read(fd, block.data(), std::min<std::uint64_t>(remaining, block.size()));
        if (size < 0 && errno == EINTR) { continue; }
        if (size <= 0 || EVP_DigestUpdate(hash.get(), block.data(), static_cast<std::size_t>(size)) != 1) { return false; }
        remaining -= static_cast<std::uint64_t>(size);
    }
    Digest actual{};
    unsigned length{};
    return remaining == 0 && EVP_DigestFinal_ex(hash.get(), actual.data(), &length) == 1 && length == actual.size() &&
        actual == expected && same_executable(fd, image) && window.live();
}
} // namespace

std::optional<HorusRecoveryIdentity> HorusRecoveryIdentity::verify(std::string_view public_key_pin,
    const native::LinuxBootFacts& boot, const UpdateWindow& window) noexcept {
    try {
        if (public_key_pin.size() != 64 || !boot.emmc) { return {}; }
        auto manifest = read_authority(authority_files[0], window);
        auto signature = read_authority(authority_files[1], window);
        auto key = read_authority(authority_files[2], window);
        if (!manifest || !signature || !key || sha256(*key) != public_key_pin || !verify_manifest(*key, *manifest, *signature)) {
            return {};
        }
        const auto data = Json::parse(*manifest);
        if (!data.is_object() || data.size() != 7 || data.dump() != *manifest ||
            data.at("format") != "sbk.edge.horus.recovery-authority.v1" || data.at("purpose") != "factory-a-recovery" ||
            data.at("profile") != "sbk-edge-horus-r1" || data.at("cid") != boot.root_serial ||
            data.at("stable_generation") != boot.emmc->state.stable.generation) { return {}; }
        const auto expected = from_hex(data.at("executable_sha256"));
        const auto& slots = data.at("slots");
        if (!expected || !slots.is_array() || slots.size() != 2) { return {}; }
        HorusRecoveryIdentity result;
        for (std::size_t index = 0; index < result.slots_.size(); ++index) {
            const auto& slot = slots.at(index);
            if (!slot.is_object() || slot.size() != 4 || slot.at("slot") != boot.emmc->slots[index].id) { return {}; }
            const auto release = from_hex(slot.at("release_sha256"));
            const auto fit = from_hex(slot.at("fit_sha256"));
            const auto rootfs = from_hex(slot.at("rootfs_sha256"));
            if (!release || !fit || !rootfs) { return {}; }
            result.slots_[index] = {slot.at("slot"), *release, *fit, *rootfs};
        }
        const auto system = native::capture_linux_system(window);
        if (!system.system || system.system->facts().boot != boot.boot ||
            !verify_running_executable(system.system->facts().executable, *expected, window)) { return {}; }
        result.boot_ = boot.boot;
        result.executable_ = system.system->facts().executable;
        result.cid_ = boot.root_serial;
        result.generation_ = boot.emmc->state.stable.generation;
        result.manifest_sha256_ = sha256(*manifest);
        result.verified_inputs_ = {std::move(*manifest), std::move(*signature), std::move(*key)};
        return result;
    } catch (...) { return {}; }
}

bool HorusRecoveryIdentity::matches(const native::LinuxSystemFacts& system, const UpdateWindow& window) const noexcept {
    try {
        if (system.boot != boot_ || system.executable != executable_) { return false; }
        for (std::size_t index = 0; index < authority_files.size(); ++index) {
            if (read_authority(authority_files[index], window) != verified_inputs_[index]) { return false; }
        }
        return window.live();
    } catch (...) { return false; }
}

bool HorusRecoveryIdentity::accepts(const native::EmmcRetainedPair& pair) const noexcept {
    if (pair.cid != cid_ || pair.stable_generation != generation_) { return false; }
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        const auto& slot = slots_[index];
        const auto& measured = pair.slots[index];
        if (slot.slot != measured.slot || slot.release_sha256 != measured.release_sha256 ||
            slot.fit_partition_sha256 != measured.fit_partition_sha256 ||
            slot.rootfs_partition_sha256 != measured.rootfs_partition_sha256) { return false; }
    }
    return true;
}

} // namespace sbk::edge::update::development
