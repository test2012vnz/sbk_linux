#include <sbk_edge/net_agent/network_apply.hpp>

#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>

#include <algorithm>
#include <charconv>
#include <utility>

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

std::optional<NetworkPlan> match_ports(const domain::HardwareProfile& profile, const mc::Projection& projection) {
    const auto& inventory = profile.inventory().ethernet_ports;
    const auto* network = mc::ethernet(projection);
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

ApplyStatus apply_plan(const NetworkPlan& plan, const NetworkV2Plan* v2, NetworkBackend& backend,
                       const OperationWindow& window, ApplyResult& result, std::size_t& attempted,
                       ApplyStatus& phase_error) {
    if (!window.live()) { return ApplyStatus::cancelled; }
    auto* ipsec = backend.ipsec_lifecycle();
    if (v2 ? !ipsec : (ipsec && !ipsec->permits_legacy())) { return ApplyStatus::preflight_failed; }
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
    result.undo = std::move(*assembled);
    if (v2) { result.ipsec_undo = ipsec->begin(*v2); }
    phase_error = ApplyStatus::write_failed;
    if (result.ipsec_undo && (!result.ipsec_undo->close(window) || !result.ipsec_undo->reconcile(window))) {
        return window.live() ? ApplyStatus::write_failed : ApplyStatus::cancelled;
    }
    for (const auto& change : result.undo) {
        if (!window.live()) { return ApplyStatus::cancelled; }
        ++attempted;
        const auto written = change->write(window);
        if (!window.live()) { return ApplyStatus::cancelled; }
        if (!written) { return ApplyStatus::write_failed; }
    }
    if (result.ipsec_undo && !result.ipsec_undo->configure(window)) {
        return window.live() ? ApplyStatus::write_failed : ApplyStatus::cancelled;
    }
    phase_error = ApplyStatus::readback_failed;
    if (!window.live()) { return ApplyStatus::cancelled; }
    const bool verified = backend.verify(result.undo, window) &&
        (!result.ipsec_undo || result.ipsec_undo->verify(window));
    if (!window.live()) { return ApplyStatus::cancelled; }
    return verified ? ApplyStatus::applied : ApplyStatus::readback_failed;
}

ApplyResult apply(const NetworkPlan& plan, const NetworkV2Plan* v2, NetworkBackend& backend,
                  const OperationWindow& window) {
    ApplyResult result;
    std::size_t attempted{};
    auto phase_error = ApplyStatus::preflight_failed;
    try {
        result.status = apply_plan(plan, v2, backend, window, result, attempted, phase_error);
    } catch (...) {
        result.status = window.live() ? phase_error : ApplyStatus::cancelled;
    }
    if (result.status != ApplyStatus::applied) {
        result.undo.resize(attempted);
        result.restore = restore_apply(result);
    }
    return result;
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
    if (!std::holds_alternative<mc::Network>(projection.payload)) { return {}; }
    return match_ports(profile, projection);
}

std::optional<NetworkV2Plan> build_network_v2_plan(const domain::HardwareProfile& profile, const mc::Delivery& delivery) {
    const auto* network = std::get_if<mc::NetworkV2>(&delivery.projection.payload);
    if (!network || delivery.key.digest != delivery.projection.digest) { return {}; }
    auto ethernet = match_ports(profile, delivery.projection);
    if (!ethernet) { return {}; }
    return NetworkV2Plan{std::move(*ethernet), delivery.key, network->policy};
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
    return apply(plan, nullptr, backend, window);
}

ApplyResult apply_network(const NetworkV2Plan& plan, NetworkBackend& backend, const OperationWindow& window) {
    if (plan.key.deadline_ns <= ipc::limits::age_guard_ns) { return {}; }
    auto bounded = window;
    const auto deadline = Clock::time_point(std::chrono::nanoseconds(plan.key.deadline_ns - ipc::limits::age_guard_ns));
    bounded.deadline = std::min(bounded.deadline, deadline);
    return apply(plan.ethernet, &plan, backend, bounded);
}

ApplyResult::ApplyResult() = default;
ApplyResult::~ApplyResult() = default;
ApplyResult::ApplyResult(ApplyResult&&) noexcept = default;
ApplyResult& ApplyResult::operator=(ApplyResult&&) noexcept = default;

RestoreStatus restore_apply(ApplyResult& result) noexcept {
    const bool ipsec_changed = static_cast<bool>(result.ipsec_undo);
    bool safe = true;
    if (ipsec_changed) {
        const OperationWindow cleanup{{}, Clock::now() + std::chrono::seconds(1), nullptr, {}};
        safe = result.ipsec_undo->contain(cleanup);
    }
    const auto ports = safe ? restore_network(result.undo) : RestoreStatus::failed;
    const bool contained = ipsec_changed && safe && ports != RestoreStatus::failed;
    if (contained) {
        const OperationWindow recovery{{}, Clock::now() + std::chrono::seconds(1), nullptr, {}};
        result.ipsec_undo->restore_lan(recovery);
    }
    result.ipsec_undo.reset();
    result.undo.clear();
    return contained ? RestoreStatus::contained : ports;
}

}  // namespace sbk::edge::net_agent
