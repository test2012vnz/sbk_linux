#include <sbk_edge/net_agent/network_apply.hpp>

#include <sbk_edge/ipc/manager_config/codec.hpp>

#include <algorithm>
#include <charconv>

namespace sbk::edge::net_agent {
namespace {
namespace mc = ipc::manager_config;

std::optional<ipc::ProfileHash> profile_hash(std::string_view hex) {
    ipc::ProfileHash result{};
    if (hex.size() != 2 * result.size()) { return {}; }
    for (auto& value : result) {
        const auto* end = hex.data() + 2;
        const auto parsed = std::from_chars(hex.data(), end, value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end) { return {}; }
        hex.remove_prefix(2);
    }
    return result;
}

ApplyStatus apply_ports(const NetworkPlan& plan, NetworkBackend& backend, const OperationWindow& window,
                        NetworkChanges& baseline, std::size_t& attempted, ApplyStatus& phase_error) {
    if (!window.live()) { return ApplyStatus::cancelled; }
    auto prepared = backend.prepare(plan, window);
    if (!window.live()) { return ApplyStatus::cancelled; }
    if (!prepared || prepared->size() != plan.size() ||
        std::any_of(prepared->begin(), prepared->end(), [](const auto& change) { return !change; })) {
        return ApplyStatus::preflight_failed;
    }
    auto assembled = backend.assemble(plan, std::move(*prepared), window);
    if (!window.live()) { return ApplyStatus::cancelled; }
    if (!assembled || std::any_of(assembled->begin(), assembled->end(), [](const auto& change) { return !change; })) {
        return ApplyStatus::preflight_failed;
    }
    baseline = std::move(*assembled);
    phase_error = ApplyStatus::write_failed;
    for (const auto& change : baseline) {
        if (!window.live()) { return ApplyStatus::cancelled; }
        ++attempted;
        const auto written = change->write(window);
        if (!window.live()) { return ApplyStatus::cancelled; }
        if (!written) { return ApplyStatus::write_failed; }
    }
    phase_error = ApplyStatus::readback_failed;
    if (!window.live()) { return ApplyStatus::cancelled; }
    const bool verified = backend.verify(baseline, window);
    if (!window.live()) { return ApplyStatus::cancelled; }
    return verified ? ApplyStatus::applied : ApplyStatus::readback_failed;
}
}  // namespace

bool PortState::operator==(const PortState& rhs) const {
    if (role != rhs.role || ipv4.index() != rhs.ipv4.index()) { return false; }
    if (const auto* address = std::get_if<mc::StaticIpv4>(&ipv4)) {
        const auto& other = std::get<mc::StaticIpv4>(rhs.ipv4);
        return address->address == other.address && address->prefix == other.prefix &&
            address->gateway == other.gateway && address->dns == other.dns;
    }
    return true;
}

std::optional<NetworkPlan> build_network_plan(const domain::HardwareProfile& profile, const mc::Projection& projection) {
    const auto& inventory = profile.inventory().ethernet_ports;
    const auto* network = std::get_if<mc::Network>(&projection.payload);
    const auto hash = profile_hash(profile.sha256());
    if (!network || !hash || inventory.size() != network->ports.size()) { return {}; }
    std::vector<std::string> ids;
    ids.reserve(inventory.size());
    for (const auto& binding : inventory) { ids.push_back(binding.id); }
    if (!mc::matches_inventory(projection, *hash, ids)) { return {}; }

    NetworkPlan plan;
    plan.reserve(inventory.size());
    for (const auto& binding : inventory) {
        const auto desired = std::find_if(network->ports.begin(), network->ports.end(),
            [&](const auto& port) { return port.port_id == binding.id; });
        plan.push_back({binding, {desired->role, desired->ipv4}});
    }
    std::sort(plan.begin(), plan.end(), [](const auto& a, const auto& b) { return a.binding.id < b.binding.id; });
    return plan;
}

bool OperationWindow::live() const noexcept {
    if (stop.stop_requested() || shutdown.stop_requested()) { return false; }
    const auto now = Clock::now();
    return now < deadline && (!lease_until || now < lease_until->load());
}

std::optional<NetworkChanges> NetworkBackend::assemble(const NetworkPlan&, NetworkChanges&& prepared,
                                                        const OperationWindow&) {
    return std::move(prepared);
}

bool NetworkBackend::verify(const NetworkChanges& changes, const OperationWindow& window) {
    for (const auto& change : changes) {
        if (!window.live() || !change->verify(window)) { return false; }
    }
    return true;
}

RestoreStatus restore_network(const NetworkChanges& baseline) noexcept {
    if (baseline.empty()) { return RestoreStatus::not_needed; }
    auto budget = std::chrono::milliseconds(1000);
    for (const auto& change : baseline) { budget = std::max(budget, change->restore_budget()); }
    const OperationWindow cleanup{{}, Clock::now() + budget, nullptr, {}};
    auto result = RestoreStatus::restored;
    for (auto it = baseline.rbegin(); it != baseline.rend(); ++it) {
        if (!cleanup.live()) { return RestoreStatus::failed; }
        try {
            if (!(*it)->restore(cleanup) || !cleanup.live()) {
                result = RestoreStatus::failed;
            }
        } catch (...) { result = RestoreStatus::failed; }
    }
    return result;
}

ApplyResult apply_network(const NetworkPlan& plan, NetworkBackend& backend, const OperationWindow& window) {
    ApplyResult result;
    std::size_t attempted{};
    auto phase_error = ApplyStatus::preflight_failed;
    try {
        result.status = apply_ports(plan, backend, window, result.undo, attempted, phase_error);
    } catch (...) {
        result.status = window.live() ? phase_error : ApplyStatus::cancelled;
    }
    if (result.status != ApplyStatus::applied) {
        result.undo.resize(attempted);
        result.restore = restore_network(result.undo);
        result.undo.clear();
    }
    return result;
}

}  // namespace sbk::edge::net_agent
