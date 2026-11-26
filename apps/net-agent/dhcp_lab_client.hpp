#pragma once

#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace sbk::edge::net_agent::dhcp_lab {

namespace ln = platform::linux_net;
using BootTime = std::chrono::nanoseconds;

struct Parameters {
    ln::Ipv4Prefix address;
    std::optional<ln::Ipv4> gateway;
    std::vector<ln::Ipv4> dns;
    bool operator==(const Parameters&) const = default;
};

struct Lease {
    Parameters parameters;
    BootTime deadline;
};

[[nodiscard]] std::optional<BootTime> now() noexcept;
[[nodiscard]] std::uint32_t remaining(BootTime deadline) noexcept;
[[nodiscard]] std::optional<BootTime> safe_deadline(BootTime anchor, BootTime current, std::uint32_t seconds) noexcept;
[[nodiscard]] std::optional<ln::Ipv4> ip(std::string_view);
[[nodiscard]] std::optional<Parameters> parameters(std::string_view address, std::string_view mask,
                                                  std::string_view routers, std::string_view dns);

enum class EventKind { idle, initial, bound, renewed, lost };
struct Event {
    EventKind kind{EventKind::lost};
    std::optional<Lease> lease;
    std::string_view reason{};
};

class Client {
public:
    static std::unique_ptr<Client> start(const std::filesystem::path& binary, const std::filesystem::path& hook,
                                         std::string_view interface);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    [[nodiscard]] Event event();
    // Signal once while the child PID is still pinned. Reap without blocking.
    void request_stop() noexcept;
    [[nodiscard]] bool reap() noexcept;
    [[nodiscard]] int pid() const noexcept { return pid_; }

private:
    Client(int pid, int receive, int fault, std::string interface, BootTime started);
    int pid_, receive_, fault_;
    std::string interface_;
    BootTime anchor_;
    bool started_{}, bound_{}, stopping_{};
};

}  // namespace sbk::edge::net_agent::dhcp_lab
