#pragma once

#include <sbk_edge/domain/runtime_identity.hpp>
#include <sbk_edge/platform/resource_resolver.hpp>

namespace sbk::edge::platform {

enum class EpochError { entropy_unavailable, invalid_epoch, deadline_exceeded, cancelled, invalid_operation };
struct EpochResult {
    std::optional<domain::RuntimeEpoch> epoch;
    std::optional<EpochError> error;
    [[nodiscard]] bool successful() const noexcept { return epoch && epoch->valid() && !error; }
};
class RuntimeEpochProvider {
public:
    virtual ~RuntimeEpochProvider() = default;
    [[nodiscard]] virtual EpochResult create(const ResourceOperation& operation) const = 0;
};

}  // namespace sbk::edge::platform
