#pragma once
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <span>

namespace sbk::edge::ipc::manager_config {
enum class ConsumerState { disconnected, bootstrapping, observing, desynced, maintenance, unsupported, stopped };
class ConsumerResources;
class ConfigConsumer;
class ConfigViewLease final {
public:
    ConfigViewLease() = default;
    ConfigViewLease(ConfigViewLease&&) noexcept = default;
    ConfigViewLease& operator=(ConfigViewLease&&) noexcept = default;
    ConfigViewLease(const ConfigViewLease&) = delete;
    ConfigViewLease& operator=(const ConfigViewLease&) = delete;
    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(value_); }
    [[nodiscard]] const Desired& view() const noexcept { return *value_; }
private:
    std::shared_ptr<const Desired> value_;
    friend class ConfigConsumer;
};
struct ConsumerView { ConsumerState state; ConfigViewLease lease; };
class ConsumerResources final {
public:
    ConsumerResources();
    ~ConsumerResources();
    ConsumerResources(const ConsumerResources&) = delete;
    ConsumerResources& operator=(const ConsumerResources&) = delete;
private:
    struct State;
    std::shared_ptr<State> state_;
    friend class ConfigConsumer;
};
struct ConsumerOptions {
    ClientOptions connection;
    ProjectionKind projection{ProjectionKind::site};
    ProfileHash hardware;
    std::vector<std::string> ethernet_ids;
    std::shared_ptr<ConsumerResources> resources;
};
class ConfigConsumer final {
public:
    explicit ConfigConsumer(ConsumerOptions);
    ~ConfigConsumer();
    [[nodiscard]] ConsumerView view();
    void stop() noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
