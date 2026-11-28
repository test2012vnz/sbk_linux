#pragma once

#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <memory>

namespace sbk::edge::platform::linux_net {

struct ViciLabReply;

// Executor-owned client for a root-only charon socket in a pinned lab namespace.
class ViciLab final {
public:
    ViciLab(NamespaceId, std::filesystem::path socket);
    ~ViciLab();

    [[nodiscard]] bool connect(const Continue&);
    void disconnect() noexcept;
    [[nodiscard]] std::uint64_t epoch() const noexcept;
    [[nodiscard]] std::uint64_t peer_epoch() const noexcept;
    [[nodiscard]] std::unique_ptr<ViciLabReply> request(const char* command, const nlohmann::json& request,
                                                       const Continue&, const char* event = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::platform::linux_net
