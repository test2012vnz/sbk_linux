#pragma once

#include <sbk_edge/platform/resource_worker.hpp>

#include <filesystem>

namespace sbk::edge::platform::linux {

class MetadataFd final {
public:
    explicit MetadataFd(int fd) noexcept : fd_(fd) {}
    ~MetadataFd();
    MetadataFd(MetadataFd&& other) noexcept;
    MetadataFd(const MetadataFd&) = delete;
    MetadataFd& operator=(const MetadataFd&) = delete;
    int get() const noexcept { return fd_; }
private:
    int fd_;
};

struct UartMetadata {
    MetadataFd node, tty, parent;
    domain::LinuxUartIdentity identity;
    // Keep the class device pinned as well as its physical parent.
    std::uint64_t tty_device, tty_inode;
};

struct UartMetadataResult {
    std::optional<UartMetadata> metadata;
    domain::ResourceErrorCode error{domain::ResourceErrorCode::resource_unavailable};
};

[[nodiscard]] UartMetadataResult read_uart_metadata(const std::filesystem::path& path,
    const ResourceOperation& operation, const std::filesystem::path& sys_root = "/sys");
[[nodiscard]] bool same_uart_metadata(const UartMetadata& original, const UartMetadata& current) noexcept;

}  // namespace sbk::edge::platform::linux
