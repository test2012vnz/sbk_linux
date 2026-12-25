#pragma once
#include <sbk_edge/update/trial_health.hpp>
#include <memory>
#include <string_view>

namespace sbk::edge::update::development {
struct ServiceContext {
    Digest hardware{}, config{}, data{};
    bool operator==(const ServiceContext&) const = default;
};
// Metadata extraction is NOT admission, authentication or compatibility proof.
// Only the trusted development composition may prepare a lab Backend from it.
[[nodiscard]] std::optional<ServiceContext> service_context(std::string_view);
[[nodiscard]] std::optional<Digest> decode_health_plan_digest(std::string_view);
enum class ServiceProjectionState { fresh, duplicate, unhealthy, invalid, context_mismatch, replay };
struct ServiceProjection {
    ServiceProjectionState state{ServiceProjectionState::invalid};
    // Missing only for a healthy duplicate: caller must tick the owner, not
    // re-observe its old proof. Every rejection carries a negative proof.
    std::optional<TrialHealthProof> proof;
};
// Serial adapter for a trusted local supervisor snapshot (max 16 KiB).
// No socket, file reader, job admission or direct Backend access.
class ServiceHealthAdapter final {
public:
    ServiceHealthAdapter(TrialBinding, TrialPolicy, std::optional<Digest> fallback_source_plan = {});
    ~ServiceHealthAdapter();
    ServiceHealthAdapter(const ServiceHealthAdapter&) = delete;
    ServiceHealthAdapter& operator=(const ServiceHealthAdapter&) = delete;
    [[nodiscard]] ServiceProjection capture(std::string_view, ClockPair);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
