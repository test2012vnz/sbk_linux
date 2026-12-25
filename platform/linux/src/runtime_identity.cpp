#include <sbk_edge/platform/linux/runtime_identity.hpp>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <mutex>
#include <sys/random.h>

namespace sbk::edge::platform::linux {
namespace {
class OsEntropySource final : public EntropySource {
public:
    EntropyReadResult read(std::span<std::uint8_t> bytes) const noexcept override {
        const auto count = ::getrandom(bytes.data(), bytes.size(), GRND_NONBLOCK);
        return {count, count < 0 ? errno : 0};
    }
};
EpochResult interrupted(domain::ResourceErrorCode error) {
    if (error == domain::ResourceErrorCode::resolution_contract_violation) {
        return {std::nullopt, EpochError::invalid_operation};
    }
    return {std::nullopt, error == domain::ResourceErrorCode::resource_operation_cancelled
        ? EpochError::cancelled : EpochError::deadline_exceeded};
}
}  // namespace

LinuxRuntimeEpochProvider::LinuxRuntimeEpochProvider(EntropyWaitMode mode)
    : LinuxRuntimeEpochProvider(std::make_shared<OsEntropySource>(), mode) {}
LinuxRuntimeEpochProvider::LinuxRuntimeEpochProvider(std::shared_ptr<const EntropySource> source, EntropyWaitMode mode)
    : source_(std::move(source)), mode_(mode) {}

EpochResult LinuxRuntimeEpochProvider::create(const ResourceOperation& operation) const {
    if (!source_) { return {std::nullopt, EpochError::entropy_unavailable}; }
    domain::RuntimeEpoch epoch;
    std::size_t filled = 0;
    const unsigned max_entropy_calls = mode_ == EntropyWaitMode::retry_until_deadline ? 64 : 32;
    using namespace std::chrono_literals;
    auto retry_delay = 10ms;
    std::mutex mutex;
    std::condition_variable_any wake;
    for (unsigned attempt = 0; attempt < max_entropy_calls && filled < epoch.bytes.size(); ++attempt) {
        if (const auto error = operation.interruption()) { return interrupted(*error); }
        const auto result = source_->read(std::span(epoch.bytes).subspan(filled));
        const auto count = result.bytes;
        if (count < 0) {
            if (result.error_number == EINTR) { continue; }
            if (result.error_number == EAGAIN && mode_ == EntropyWaitMode::retry_until_deadline) {
                const auto remaining = operation.deadline - operation.clock.now();
                using Duration = std::chrono::steady_clock::duration;
                if (remaining > Duration::zero()) {
                    std::unique_lock lock(mutex);
                    wake.wait_for(lock, operation.cancellation, std::min(Duration(retry_delay), remaining),
                                  [] { return false; });
                }
                retry_delay = std::min(100ms, 2 * retry_delay);
                continue;
            }
            return {std::nullopt, EpochError::entropy_unavailable};
        }
        if (count == 0) { return {std::nullopt, EpochError::entropy_unavailable}; }
        if (static_cast<std::size_t>(count) > epoch.bytes.size() - filled) { return {std::nullopt, EpochError::invalid_epoch}; }
        filled += static_cast<std::size_t>(count);
    }
    if (const auto error = operation.interruption()) { return interrupted(*error); }
    if (filled != epoch.bytes.size()) { return {std::nullopt, EpochError::entropy_unavailable}; }
    if (!epoch.valid()) { return {std::nullopt, EpochError::invalid_epoch}; }
    return {epoch, std::nullopt};
}

}  // namespace sbk::edge::platform::linux
