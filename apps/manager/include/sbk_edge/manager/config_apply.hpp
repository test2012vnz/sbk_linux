#pragma once
#include <sbk_edge/config/site_config.hpp>
#include <sbk_edge/storage/file_config_store.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace sbk::edge::manager {
using OwnerId = std::array<char, 32>;
[[nodiscard]] std::optional<OwnerId> parse_owner_id(std::string_view text) noexcept;
[[nodiscard]] bool valid_owner_id(const OwnerId& id) noexcept;
[[nodiscard]] std::string_view id_text(const OwnerId& id) noexcept;
enum class Participant { site, network };
enum class ReceiptOutcome { accepted, applied, failed };
enum class ApplyPhase { unknown, pending, applying, applied, failed, unavailable };
enum class ApplyReason { none, missing_session, dispatch_busy, participant_failed, expired, cancelled, session_changed, invalid_receipt };
struct ParticipantSession { Participant participant{Participant::site}; OwnerId epoch{}; };
struct ApplyReceipt {
    OwnerId manager_instance{};
    OwnerId apply_id{};
    storage::ConfigVersion version;
    Participant participant{Participant::site};
    OwnerId session_epoch{};
    std::uint64_t sequence{};
    ReceiptOutcome outcome{ReceiptOutcome::accepted};
};
struct ParticipantEvidence {
    Participant participant{Participant::site};
    OwnerId session_epoch{};
    std::uint64_t sequence{};
    ApplyPhase phase{ApplyPhase::unknown};
    ApplyReason reason{ApplyReason::none};
    std::chrono::steady_clock::time_point received_at{};
};
class ConfigOwner;
namespace detail { class ParticipantLifetime; }
class ApplyEnvelope final {
public:
    [[nodiscard]] OwnerId manager_instance() const noexcept { return instance_; }
    [[nodiscard]] OwnerId apply_id() const noexcept { return apply_id_; }
    [[nodiscard]] Participant participant() const noexcept { return participant_; }
    [[nodiscard]] OwnerId session_epoch() const noexcept { return session_; }
    [[nodiscard]] const storage::ConfigVersion& version() const noexcept { return snapshot_->version; }
    [[nodiscard]] std::chrono::steady_clock::time_point deadline() const noexcept { return deadline_; }
    [[nodiscard]] const config::SiteConfig* site() const noexcept { return participant_ == Participant::site ? &bundle_->site() : nullptr; }
    [[nodiscard]] const config::NetworkConfig* network() const noexcept { return participant_ == Participant::network ? &bundle_->network() : nullptr; }
    ApplyEnvelope(const ApplyEnvelope&) = delete;
    ApplyEnvelope& operator=(const ApplyEnvelope&) = delete;
private:
    ApplyEnvelope() = default;
    OwnerId instance_{};
    OwnerId apply_id_{};
    Participant participant_{};
    OwnerId session_{};
    std::chrono::steady_clock::time_point deadline_{};
    std::array<std::shared_ptr<const detail::ParticipantLifetime>, 2> lifetimes_;
    std::shared_ptr<const config::ValidatedSiteBundle> bundle_;
    std::shared_ptr<const storage::FileConfigSnapshot> snapshot_;
    friend class ConfigOwner;
};
class ApplyLease final {
public:
    ApplyLease() = default;
    ApplyLease(ApplyLease&&) noexcept = default;
    ApplyLease& operator=(ApplyLease&&) noexcept = default;
    ApplyLease(const ApplyLease&) = delete;
    ApplyLease& operator=(const ApplyLease&) = delete;
    [[nodiscard]] explicit operator bool() const noexcept { return envelope_ != nullptr; }
    [[nodiscard]] const ApplyEnvelope& envelope() const { return *envelope_; }
private:
    std::shared_ptr<const ApplyEnvelope> envelope_;
    friend class ConfigOwner;
};
}  // namespace sbk::edge::manager
