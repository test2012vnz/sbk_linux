#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <thread>

namespace net_agent_test {
namespace na = sbk::edge::net_agent;
using namespace std::chrono_literals;

class MemoryBackend final : public na::NetworkBackend {
public:
    explicit MemoryBackend(const sbk::edge::domain::HardwareProfile& profile) {
        for (const auto& port : profile.inventory().ethernet_ports) { ports.emplace(port.id, na::PortState{}); }
    }

    std::optional<na::NetworkChanges> prepare(const na::NetworkPlan& plan,
                                              const na::OperationWindow& window) override {
        na::NetworkChanges changes;
        changes.reserve(plan.size());
        for (const auto& port : plan) {
            const auto before = read(port.binding, window);
            if (!before) { return {}; }
            changes.push_back(std::make_unique<Change>(*this, port, *before));
        }
        return changes;
    }

    void maintain(const na::OperationWindow&) override {
        ++maintenance_calls;
        maintenance_called_at = na::Clock::now();
        maintenance_due = na::Clock::time_point::max();
    }
    na::Clock::time_point maintenance_deadline() const noexcept override { return maintenance_due; }
    bool may_report_applied(const na::OperationWindow& window) override {
        ++receipt_checks;
        return window.live();
    }
    void commit(const sbk::edge::ipc::manager_config::Version&) noexcept override { ++commits; }

    // Inspect the map only after the apply worker is joined.
    std::map<std::string, na::PortState> ports;
    std::atomic<unsigned> writes{};
    unsigned restores{};
    unsigned maintenance_calls{}, commits{}, receipt_checks{};
    na::Clock::time_point maintenance_due{na::Clock::time_point::max()};
    na::Clock::time_point maintenance_called_at{};
    bool bad_readback{}, bad_write{}, bad_restore{}, block_second{}, blocked_once{};
    std::string missing;
    std::function<void()> on_block;

private:
    struct Change final : na::NetworkChange {
        Change(MemoryBackend& backend, const na::PortIntent& port, const na::PortState& before)
            : backend(backend), port(port), before(before) {}
        bool write(const na::OperationWindow& window) override {
            return backend.write(port.binding, port.desired, window);
        }
        bool verify(const na::OperationWindow& window) override {
            return backend.read(port.binding, window) == port.desired;
        }
        bool restore(const na::OperationWindow& window) override {
            return backend.restore(port.binding, before, window) && backend.read(port.binding, window) == before;
        }
        MemoryBackend& backend;
        na::PortIntent port;
        na::PortState before;
    };

    std::optional<na::PortState> read(const sbk::edge::domain::EthernetPort& port,
                                      const na::OperationWindow& window) {
        if (!window.live() || !ports.contains(port.id) || port.id == missing) { return {}; }
        if (bad_readback && writes.load() != 0 && restores == 0) { return na::PortState{}; }
        return ports.at(port.id);
    }

    bool write(const sbk::edge::domain::EthernetPort& port, const na::PortState& state,
               const na::OperationWindow& window) {
        if (!window.live()) { return false; }
        if (block_second && writes.load() == 1 && !blocked_once) {
            blocked_once = true;
            if (on_block) { on_block(); }
            while (window.live()) { std::this_thread::sleep_for(5ms); }
            return false;
        }
        ports.at(port.id) = state;
        ++writes;
        return !bad_write;
    }

    bool restore(const sbk::edge::domain::EthernetPort& port, const na::PortState& state,
                 const na::OperationWindow& window) {
        ++restores;
        if (!window.live() || bad_restore) { return false; }
        ports.at(port.id) = state;
        return true;
    }

};

}  // namespace net_agent_test
