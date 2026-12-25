#include <sbk_edge/ipc/projection.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <sbk_edge/platform/hardware_registry_store.hpp>
#include <sbk_edge/runtime/runtime_core.hpp>
#include "internal.hpp"

#include <cmath>
#include <chrono>
#include <limits>
#include <new>

namespace sbk::edge::ipc {
namespace {
Result<std::int64_t> projected_age(domain::MonotonicTime now, domain::MonotonicTime observed) {
    if (observed < domain::MonotonicTime{} || now < observed) { return detail::fail<std::int64_t>(CodecError::invalid_message); }
    const auto raw = std::ceil(std::chrono::duration_cast<std::chrono::duration<long double, std::nano>>(now - observed).count());
    if (raw > static_cast<long double>(std::numeric_limits<std::int64_t>::max())) { return detail::fail<std::int64_t>(CodecError::resource_limit); }
    return seal_age(static_cast<std::int64_t>(raw), 0);
}
std::optional<FailureCode> failure_code(runtime::RuntimeError code) {
    using E = runtime::RuntimeError;
    switch (code) {
        case E::invalid_state: return FailureCode::invalid_state;
        case E::invalid_policy: return FailureCode::invalid_policy;
        case E::profile_failed: return FailureCode::profile_failed;
        case E::lab_required: return FailureCode::lab_required;
        case E::epoch_failed: return FailureCode::epoch_failed;
        case E::resolution_failed: return FailureCode::resolution_failed;
        case E::registry_failed: return FailureCode::registry_failed;
        case E::initialization_failed: return FailureCode::initialization_failed;
        case E::startup_timeout: return FailureCode::startup_timeout;
        case E::worker_failed: return FailureCode::worker_failed;
        case E::heartbeat_expired: return FailureCode::heartbeat_expired;
        case E::publish_failed: return FailureCode::publish_failed;
        case E::cancelled: return FailureCode::cancelled;
        case E::shutdown_timeout: return FailureCode::shutdown_timeout;
        case E::internal_error: return FailureCode::internal_error;
        case E::invalid_dependencies: return FailureCode::invalid_dependencies;
    }
    return std::nullopt;
}
Result<RuntimeFailure> project_failure(const runtime::RuntimeFailure& failure) {
    const auto code = failure_code(failure.code);
    if (!code || (failure.resource && !detail::key_valid(*failure.resource)) || !detail::reason_valid(failure.detail)) {
        return detail::fail<RuntimeFailure>(CodecError::invalid_message);
    }
    return {RuntimeFailure{*code, failure.resource, failure.detail}, std::nullopt};
}
int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
}
Result<Snapshot> project_snapshot(const platform::HardwareViewEnvelope& view, const CaptureSample& sample,
                                  bool production_ports, bool production_uart) noexcept {
    try {
        if (sample.wire_before_ns < 0 || sample.wire_after_ns < sample.wire_before_ns ||
            sample.wire_after_ns - sample.wire_before_ns > limits::capture_budget_ns) {
            return detail::fail<Snapshot>(CodecError::clock_unavailable);
        }
        const auto& registry = view.registry(); const auto& status = view.status();
        const auto& profile = registry.profile(); const auto& inventory = profile.inventory();
        if (registry.version() != status.version() || !registry.version().epoch.valid() || registry.version().generation == 0 ||
            inventory.environment != (production_ports ? domain::Environment::production : domain::Environment::lab) ||
            registry.entries().size() != status.resources().size() ||
            registry.entries().size() > limits::resources || profile.sha256().size() != 64) {
            return detail::fail<Snapshot>(CodecError::invalid_message);
        }
        const auto snapshot_age = projected_age(sample.domain_now, status.observed_at());
        if (!snapshot_age.successful()) { return detail::fail<Snapshot>(*snapshot_age.error); }
        Snapshot out; out.view.epoch = registry.version().epoch.bytes; out.view.generation = registry.version().generation;
        for (std::size_t i = 0; i < out.view.profile_hash.size(); ++i) {
            const auto hi = hex(profile.sha256()[i * 2]), lo = hex(profile.sha256()[i * 2 + 1]);
            if (hi < 0 || lo < 0) { return detail::fail<Snapshot>(CodecError::invalid_message); }
            out.view.profile_hash[i] = static_cast<std::uint8_t>((hi << 4) | lo);
        }
        out.profile_id = inventory.profile_id; out.profile_revision = inventory.profile_revision;
        out.profile_schema_version = inventory.schema_version; out.status_revision = status.revision(); out.lifecycle = status.lifecycle();
        out.snapshot_age_ns = *snapshot_age.value; out.resource_max_age_ns = sample.resource_max_age_ns;
        out.production_ports = production_ports;
        if (production_ports) { out.provenance = {false, false, false}; }
        out.resources.reserve(registry.entries().size());
        for (const auto& declaration : registry.entries()) {
            if (production_ports && declaration.key.kind != domain::ResourceKind::ethernet &&
                declaration.key.kind != domain::ResourceKind::rs485) { continue; }
            const auto* observed = status.find(declaration.key);
            if (!observed) { return detail::fail<Snapshot>(CodecError::invalid_message); }
            const auto age = projected_age(sample.domain_now, observed->observed_at);
            if (!age.successful()) { return detail::fail<Snapshot>(*age.error); }
            ResourceRecord record; record.key = declaration.key; record.required = declaration.required;
            record.resolution = declaration.outcome; record.resolution_reason = declaration.reason;
            record.availability = observed->availability; record.health = observed->health; record.status_reason = observed->reason;
            record.observation_age_ns = *age.value; record.simulated_link = observed->simulated_link;
            if (production_ports && observed->ethernet) {
                record.admin_up = observed->ethernet->admin_up;
                record.observed_carrier = observed->ethernet->carrier;
            }
            if (production_uart && record.key.kind == domain::ResourceKind::rs485) {
                if (observed->health == domain::ResourceHealth::healthy && declaration.binding &&
                    declaration.binding->linux_uart) { record.node_present = true; }
                else if (observed->reason == domain::ResourceErrorCode::resource_not_found) {
                    record.node_present = false;
                }
            }
            if (observed->last_progress_at) {
                const auto progress = projected_age(sample.domain_now, *observed->last_progress_at);
                if (!progress.successful()) { return detail::fail<Snapshot>(*progress.error); }
                record.last_progress_age_ns = *progress.value;
            }
            out.resources.push_back(std::move(record));
        }
        if (!detail::snapshot_valid(out, production_uart)) { return detail::fail<Snapshot>(CodecError::invalid_message); }
        return {std::move(out), std::nullopt};
    } catch (const std::bad_alloc&) { return detail::fail<Snapshot>(CodecError::allocation_failed); }
    catch (...) { return detail::fail<Snapshot>(CodecError::invalid_message); }
}
Result<ServiceStatus> project_service_status(const runtime::RuntimeDiagnostics& diagnostics) noexcept {
    try {
        ServiceStatus out; out.lifecycle = diagnostics.lifecycle; out.startup_finished = diagnostics.startup_finished;
        out.cleanup_complete = diagnostics.cleanup_complete;
        out.provenance = {diagnostics.simulated, diagnostics.resources_verified, diagnostics.ready_for_control};
        if (diagnostics.failure) {
            auto failure = project_failure(*diagnostics.failure);
            if (!failure.successful()) { return detail::fail<ServiceStatus>(*failure.error); }
            out.failure = std::move(failure.value);
        }
        if (diagnostics.cleanup_failure) {
            auto failure = project_failure(*diagnostics.cleanup_failure);
            if (!failure.successful()) { return detail::fail<ServiceStatus>(*failure.error); }
            out.cleanup_failure = std::move(failure.value);
        }
        if (!detail::service_valid(out)) { return detail::fail<ServiceStatus>(CodecError::invalid_message); }
        return {std::move(out), std::nullopt};
    } catch (const std::bad_alloc&) { return detail::fail<ServiceStatus>(CodecError::allocation_failed); }
    catch (...) { return detail::fail<ServiceStatus>(CodecError::invalid_message); }
}
}  // namespace sbk::edge::ipc
