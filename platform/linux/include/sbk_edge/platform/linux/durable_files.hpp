#pragma once

#include <sbk_edge/platform/durable_files.hpp>

#include <filesystem>
#include <memory>

namespace sbk::edge::platform::linux {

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
};
struct DurableFilesOpen {
    std::unique_ptr<DurableFiles> files;
    FileError error{FileError::none};
    [[nodiscard]] bool ok() const noexcept { return files != nullptr; }
};
// Root must already exist, be canonical absolute, owned by euid, mode 0700.
// Refuses symlink ancestors and unsafe writable ancestors (except trusted
// sticky directories such as /tmp). Never creates/formats a storage device.
[[nodiscard]] DurableFilesOpen open_durable_files(
    const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io = {});
}  // namespace sbk::edge::platform::linux
