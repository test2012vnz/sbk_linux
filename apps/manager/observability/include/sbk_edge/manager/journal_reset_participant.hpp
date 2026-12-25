#pragma once

#include <sbk_edge/manager/factory_reset.hpp>

#include <filesystem>
#include <functional>
#include <stop_token>
#include <string_view>

namespace sbk::edge::manager {
class ConfirmedJournalService;
class OwnerView;

inline constexpr std::string_view journal_reset_id = "observability_store";

enum class JournalResetCut { before_quiesce, before_purge, before_sync, after_sync, after_verify };

// Development reset composition. The caller must own the dedicated journal
// directory exclusively. Fault barriers run on the lifecycle worker only.
class JournalResetParticipant final : public ResetParticipant {
public:
    using LabBarrier = std::function<bool(JournalResetCut, std::stop_token)>;

    JournalResetParticipant(std::filesystem::path directory, OwnerId session, LabBarrier lab_barrier = {});
    ~JournalResetParticipant() override;

    [[nodiscard]] bool bind_admission(const ResetAdmissionRequest& request,
                                     std::shared_ptr<const AdmissionLease> lease);
    void admit_view(const OwnerView& view);
    [[nodiscard]] std::shared_ptr<ConfirmedJournalService> service() const noexcept;

    [[nodiscard]] OwnerId session_epoch() const noexcept override;
    [[nodiscard]] std::optional<ResetStepReceipt> step(const ResetStepRequest& request) const override;
    void finish_attempt(ResetDisposition disposition) const noexcept override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::manager
