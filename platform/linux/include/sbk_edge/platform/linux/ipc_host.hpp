#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace sbk::edge::platform::linux {
struct HostClockSample {
    std::array<std::uint8_t, 16> boot{};
    std::uint64_t namespace_device{}, namespace_inode{};
    std::int64_t monotonic_before_ns{}, boottime_ns{}, monotonic_after_ns{};
};
class HostClockSource {
public:
    virtual ~HostClockSource() = default;
    // Consumer admission/getters may sample concurrently; implement thread-safe.
    [[nodiscard]] virtual std::optional<HostClockSample> sample() const noexcept = 0;
};
class LinuxHostClock final : public HostClockSource {
public:
    [[nodiscard]] std::optional<HostClockSample> sample() const noexcept override;
};
// Absolute, canonical path; ancestors are descriptor-walked without symlinks.
// The final directory must be owned by the requested UID with exact permissions.
[[nodiscard]] int open_private_directory(const std::filesystem::path& path, std::uint32_t owner,
                                         unsigned mode);
[[nodiscard]] std::array<char, 41> read_curve_key(const std::filesystem::path& path);
enum class IpcChannel { query, status };
[[nodiscard]] std::string ipc_endpoint_uri(const std::filesystem::path& directory, IpcChannel channel);
[[nodiscard]] std::string query_endpoint_uri(const std::filesystem::path& directory);
// Owns the single-writer lock and only unlinks the socket inode it actually bound.
class IpcEndpoint final {
public:
    explicit IpcEndpoint(const std::filesystem::path& directory);
    ~IpcEndpoint();
    IpcEndpoint(const IpcEndpoint&) = delete;
    IpcEndpoint& operator=(const IpcEndpoint&) = delete;
    void before_bind(IpcChannel channel = IpcChannel::query);
    void bound(IpcChannel channel = IpcChannel::query);
    [[nodiscard]] const std::string& uri(IpcChannel channel = IpcChannel::query) const;
private:
    int directory_{-1}, lock_{-1};
    std::filesystem::path path_;
    struct SocketPath { std::string uri; std::uint64_t device{}, inode{}; };
    std::array<SocketPath, 2> sockets_;
    std::uint64_t device_{}, inode_{};
    bool group_access_{};
};
}  // namespace sbk::edge::platform::linux
