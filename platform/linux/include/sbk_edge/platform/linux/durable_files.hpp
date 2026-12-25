#pragma once

#include <sbk_edge/platform/durable_files.hpp>

#include <filesystem>
#include <memory>
#include <optional>

namespace sbk::edge::update { struct UpdateWindow; }

namespace sbk::edge::platform::linux {
class ObservedLinuxBoot;
struct EmmcStorageVolume;

class EmmcArchiveIdentity final {
public:
    [[nodiscard]] const std::filesystem::path& mount() const noexcept { return mount_; }
    [[nodiscard]] std::uint64_t mount_id() const noexcept { return mount_id_; }
    [[nodiscard]] std::uint64_t device() const noexcept { return device_; }
    [[nodiscard]] std::uint64_t persistent_device() const noexcept { return persistent_device_; }

private:
    EmmcArchiveIdentity() = default;
    friend std::optional<EmmcArchiveIdentity> capture_emmc_archive_identity(const ObservedLinuxBoot&,
        const EmmcStorageVolume&, std::string_view, const update::UpdateWindow&) noexcept;
    std::filesystem::path mount_;
    std::uint64_t mount_id_{}, device_{}, persistent_device_{};
};

// Syscall seam for deterministic short-I/O/EINTR/sync/close tests. A close
// override must consume the descriptor even when reporting an error, as Linux
// does. Production uses the default implementation; no callback under a lock.
class LinuxFileIo {
public:
    virtual ~LinuxFileIo() = default;
    virtual std::ptrdiff_t write(int fd, const char* data, std::size_t bytes);
    virtual std::ptrdiff_t read(int fd, char* data, std::size_t bytes);
    virtual int sync(int fd);
    virtual int close(int fd);
    // Allocates actual extents; unsupported filesystems must fail closed.
    virtual int allocate(int fd, std::uint64_t bytes);
    virtual int create_reserved(int directory, const char* leaf);
    virtual int truncate(int fd, std::uint64_t bytes);
    // Read-only coverage of an already allocated, unshared range [0, bytes).
    // Unsupported/ambiguous mappings must not be treated as capacity.
    virtual FileResult verify_allocation(int fd, std::uint64_t bytes);
};
struct DurableFilesOpen {
    std::unique_ptr<DurableFiles> files;
    FileError error{FileError::none};
    [[nodiscard]] bool ok() const noexcept { return files != nullptr; }
};
// Root must already exist, be canonical absolute, owned by euid, mode 0700.
// Refuses symlink ancestors and unsafe writable ancestors (except trusted
// sticky directories such as /tmp). Never creates/formats a storage device.
// Creates owner.lock if absent; use the strict opener for an existing store.
[[nodiscard]] DurableFilesOpen open_durable_files(
    const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io = {});
// Same ownership/locking checks, but root and owner.lock must already exist.
// Does not create either; incomplete existing stores must remain unchanged.
[[nodiscard]] DurableFilesOpen open_existing_durable_files(
    const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io = {});
// The scope must come from a verified Horus archive mount. Live checks still
// use the kernel mount identity; persistent records use its archive namespace.
[[nodiscard]] DurableFilesOpen open_emmc_archive_owner(const EmmcArchiveIdentity&, std::string_view owner);
}  // namespace sbk::edge::platform::linux
