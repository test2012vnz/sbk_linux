#pragma once

#include <sbk_edge/platform/runtime_identity.hpp>

#include <cstddef>
#include <memory>
#include <span>

namespace sbk::edge::platform::linux {

struct EntropyReadResult { std::ptrdiff_t bytes{}; int error_number{}; };
class EntropySource {
public:
    virtual ~EntropySource() = default;
    [[nodiscard]] virtual EntropyReadResult read(std::span<std::uint8_t> bytes) const noexcept = 0;
};

enum class EntropyWaitMode { fail_if_unavailable, retry_until_deadline };

class LinuxRuntimeEpochProvider final : public RuntimeEpochProvider {
public:
    explicit LinuxRuntimeEpochProvider(EntropyWaitMode mode = EntropyWaitMode::fail_if_unavailable);
    explicit LinuxRuntimeEpochProvider(std::shared_ptr<const EntropySource> source,
        EntropyWaitMode mode = EntropyWaitMode::fail_if_unavailable);
    [[nodiscard]] EpochResult create(const ResourceOperation& operation) const override;
private:
    std::shared_ptr<const EntropySource> source_;
    EntropyWaitMode mode_;
};

}  // namespace sbk::edge::platform::linux
