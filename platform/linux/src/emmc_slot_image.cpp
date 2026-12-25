#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "emmc_slot_image.hpp"

#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>

namespace sbk::edge::platform::linux::emmc_image_detail {
using namespace update_file_detail;
namespace {
constexpr std::size_t io_alignment = 4096;
constexpr std::size_t buffer_bytes = 64 * 1024;
constexpr std::uint64_t max_region_bytes = 32ULL * 1024 * 1024;
constexpr int immutability = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;

struct Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    Hash() { need(ctx && EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) == 1, Error::io); }
    void add(std::span<const std::byte> bytes) {
        if (!bytes.empty()) { need(EVP_DigestUpdate(ctx.get(), bytes.data(), bytes.size()) == 1, Error::io); }
    }
    update::Digest finish() {
        update::Digest digest{};
        unsigned length{};
        need(EVP_DigestFinal_ex(ctx.get(), digest.data(), &length) == 1 && length == digest.size(), Error::io);
        return digest;
    }
};

void read(int fd, std::uint64_t offset, std::span<std::byte> bytes, Guard& guard, const Window& window) {
    while (!bytes.empty()) {
        guard.live(window);
        const auto amount = ::pread(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
        if (amount < 0 && errno == EINTR) { continue; }
        need(amount > 0 && static_cast<std::size_t>(amount) <= bytes.size(), Error::io);
        offset += static_cast<std::uint64_t>(amount);
        bytes = bytes.subspan(static_cast<std::size_t>(amount));
    }
}

void write(int fd, std::uint64_t offset, std::span<const std::byte> bytes, Guard& guard, const Window& window) {
    while (!bytes.empty()) {
        guard.live(window);
        const auto amount = ::pwrite(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
        if (amount < 0 && errno == EINTR) { continue; }
        need(amount > 0 && static_cast<std::size_t>(amount) <= bytes.size(), Error::io);
        offset += static_cast<std::uint64_t>(amount);
        bytes = bytes.subspan(static_cast<std::size_t>(amount));
    }
}

void valid(SignedImageDigest signed_image, Region region) {
    need(region.fd >= 0 && signed_image.bytes > 0 && signed_image.bytes <= region.capacity &&
        region.capacity <= max_region_bytes && region.offset % io_alignment == 0 && region.capacity % io_alignment == 0 &&
        region.offset <= static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) - region.capacity,
        Error::invalid_policy);
}

std::size_t remaining(std::uint64_t size, std::uint64_t offset, std::size_t maximum) noexcept {
    return offset < size ? static_cast<std::size_t>(std::min<std::uint64_t>(size - offset, maximum)) : 0;
}
}

Fd seal_image(int source, SignedImageDigest signed_image, Guard& guard, const Window& window) {
    struct stat stamp{};
    const auto flags = ::fcntl(source, F_GETFL);
    need(flags >= 0 && !(flags & O_PATH) && (flags & O_ACCMODE) == O_RDONLY &&
        !::fstat(source, &stamp) && S_ISREG(stamp.st_mode) && stamp.st_size > 0 &&
        signed_image.bytes == static_cast<std::uint64_t>(stamp.st_size) && signed_image.bytes <= max_region_bytes, Error::unsafe);
    const auto seals = ::fcntl(source, F_GET_SEALS);
    const bool immutable = seals >= 0 && (seals & immutability) == immutability;
    Fd sealed(immutable ? ::fcntl(source, F_DUPFD_CLOEXEC, 3) :
        ::memfd_create("horus-signed-image", MFD_ALLOW_SEALING | MFD_CLOEXEC));
    need(sealed.get() >= 0, Error::io);
    Hash hash;
    std::array<std::byte, buffer_bytes> buffer{};
    for (std::uint64_t offset = 0; offset < signed_image.bytes;) {
        const auto bytes = std::span(buffer).first(remaining(signed_image.bytes, offset, buffer.size()));
        read(source, offset, bytes, guard, window);
        hash.add(bytes);
        if (!immutable) { write(sealed.get(), offset, bytes, guard, window); }
        offset += bytes.size();
    }
    need(hash.finish() == signed_image.sha256, Error::component_hash);
    if (!immutable) { need(!::fcntl(sealed.get(), F_ADD_SEALS, immutability), Error::io); }
    guard.live(window);
    return sealed;
}

void write_image(int source, SignedImageDigest signed_image, Region region, Guard& guard, const Window& window) {
    valid(signed_image, region);
    struct stat stamp{};
    const auto seals = ::fcntl(source, F_GET_SEALS);
    need(seals >= 0 && (seals & immutability) == immutability && !::fstat(source, &stamp) &&
        stamp.st_size > 0 && static_cast<std::uint64_t>(stamp.st_size) == signed_image.bytes, Error::unsafe);
    alignas(io_alignment) std::array<std::byte, buffer_bytes> buffer{};
    for (std::uint64_t offset = 0; offset < region.capacity;) {
        auto block = std::span(buffer).first(remaining(region.capacity, offset, buffer.size()));
        const auto payload = remaining(signed_image.bytes, offset, block.size());
        read(source, offset, block.first(payload), guard, window);
        std::ranges::fill(block.subspan(payload), std::byte{});
        write(region.fd, region.offset + offset, block, guard, window);
        offset += block.size();
    }
    guard.live(window);
    need(!::fsync(region.fd), Error::io);
    guard.live(window);
}

update::Digest verify_image(SignedImageDigest signed_image, Region region, Guard& guard, const Window& window,
    const std::function<void()>& progress) {
    valid(signed_image, region);
    Hash payload, partition;
    alignas(io_alignment) std::array<std::byte, buffer_bytes> buffer{};
    for (std::uint64_t offset = 0; offset < region.capacity;) {
        auto block = std::span(buffer).first(remaining(region.capacity, offset, buffer.size()));
        const auto prefix = remaining(signed_image.bytes, offset, block.size());
        read(region.fd, region.offset + offset, block, guard, window);
        payload.add(block.first(prefix));
        partition.add(block);
        need(std::ranges::all_of(block.subspan(prefix), [](std::byte value) { return value == std::byte{}; }),
            Error::component_hash);
        offset += block.size();
        if (progress) { progress(); }
    }
    need(payload.finish() == signed_image.sha256, Error::component_hash);
    guard.live(window);
    return partition.finish();
}

EmmcBootJournal read_boot_journal(int fd, Guard& guard, const Window& window) {
    EmmcBootJournal journal{};
    for (std::size_t index = 0; index < journal.size(); ++index) {
        read(fd, (index + 1) * emmc_boot_record_spacing, journal[index], guard, window);
    }
    return journal;
}

update::Digest hash_boot_journal(const EmmcBootJournal& journal) {
    Hash hash;
    for (const auto& sector : journal) { hash.add(sector); }
    return hash.finish();
}

std::optional<update::Digest> consumed_arm_digest(EmmcBootJournal journal, EmmcBootSelection stable) {
    if (journal[2] != EmmcBootSector{} || journal[3] != EmmcBootSector{}) { return {}; }
    const auto arm = plan_emmc_trial_arm(journal, stable, emmc_other_slot(stable.slot));
    if (!arm) { return {}; }
    for (const auto& ticket : *arm) { journal[ticket.index] = ticket.value; }
    return hash_boot_journal(journal);
}

void commit_boot_changes(int fd, EmmcBootJournal expected, std::span<const EmmcBootSectorChange> changes,
                         Guard& guard, const Window& window) {
    need(!changes.empty() && changes.size() <= 2, Error::invalid_policy);
    for (std::size_t index = 0; index < changes.size(); ++index) {
        const auto& change = changes[index];
        need(change.index < expected.size() && (index == 0 || change.index != changes.front().index), Error::invalid_policy);
    }
    need(read_boot_journal(fd, guard, window) == expected, Error::changed);
    for (const auto& change : changes) {
        write(fd, (change.index + 1) * emmc_boot_record_spacing, change.value, guard, window);
        need(!::fsync(fd), Error::io);
        expected[change.index] = change.value;
        need(read_boot_journal(fd, guard, window) == expected, Error::changed);
    }
    guard.live(window);
}

} // namespace sbk::edge::platform::linux::emmc_image_detail
