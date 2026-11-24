#pragma once
#include <sbk_edge/ipc/status.hpp>
#include <memory>
#include <variant>

namespace sbk::edge::ipc::transport {
// Pure state machine. Caller must establish transport authentication, Hello
// negotiation/correlation and a live OS ClockGuard; this class grants no role.
class StatusState final {
public:
    StatusState(Uuid boot, ClockIdentity clock) : boot_(boot), clock_(std::move(clock)) {}
    [[nodiscard]] bool hello(const Message&, std::int64_t now);
    [[nodiscard]] bool snapshot(Message, std::int64_t now);
    [[nodiscard]] bool event(Message, std::int64_t now);
    void rpc_error(ErrorCode);
    void invalidate(bool hello_required, ConsumerState state = ConsumerState::desynced);
    void tick(std::int64_t now);
    [[nodiscard]] ConsumerView read(std::int64_t now);
    [[nodiscard]] bool hello_required() const noexcept { return hello_needed_; }
    [[nodiscard]] bool due(std::int64_t now) const noexcept { return now >= next_attempt_ns_; }
    [[nodiscard]] std::int64_t next_attempt_ns() const noexcept { return next_attempt_ns_; }
    void attempt_started(std::int64_t now);
    void attempt_completed(bool success, std::int64_t now, unsigned jitter_ms);
    [[nodiscard]] std::size_t buffered_events() const noexcept { return buffered_ ? 1U : 0U; }
private:
    [[nodiscard]] bool local(const Message&, Channel, std::int64_t now) const;
    using EventCandidate = std::variant<Message, std::shared_ptr<const Message>>;
    [[nodiscard]] bool apply_event(EventCandidate, std::int64_t now, std::int64_t received);
    [[nodiscard]] bool same_sample(const Message&) const;
    Uuid boot_; ClockIdentity clock_;
    std::optional<Uuid> server_;
    std::optional<ViewIdentity> view_;
    std::uint32_t rpc_minor_{};
    std::uint64_t cursor_{};
    std::shared_ptr<const Message> last_, buffered_;
    std::optional<std::int64_t> origin_ns_, last_pub_ns_;
    std::int64_t next_attempt_ns_{};
    std::int64_t buffered_received_ns_{};
    unsigned failures_{};
    bool hello_needed_{true}, snapshot_needed_{true}, silence_latched_{false};
    ConsumerState state_{ConsumerState::disconnected};
};
}  // namespace sbk::edge::ipc::transport
