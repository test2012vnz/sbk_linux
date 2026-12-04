#pragma once
#include <sbk_edge/storage/config_branch_selection.hpp>
#include <sbk_edge/storage/config_install_context.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace sbk::edge::update {
enum class RootConfigPublicationPhase {unavailable,incomplete,complete};
enum class RootMetadataRead {reconcile,read_only};
struct RootConfigPublicationRequest {
    std::string source_slot;
    std::uint64_t context_revision{},selection_revision{};
    storage::ConfigBranchSlotSelection target;
    bool operator==(const RootConfigPublicationRequest&) const = default;
};
class RootConfigReservation final {
public:
    [[nodiscard]] const std::string& id() const noexcept;
    [[nodiscard]] const RootConfigPublicationRequest& request() const noexcept;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool metadata_complete() const noexcept;
private:
    friend class RootConfigPublisher;
    struct State;
    explicit RootConfigReservation(std::shared_ptr<State>);
    const std::shared_ptr<State> state_;
};
struct RootConfigReservationResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const RootConfigReservation> reservation{};
};
struct RootConfigPublicationResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    RootConfigPublicationPhase phase{RootConfigPublicationPhase::unavailable};
    bool resumed_context_only{};
    std::shared_ptr<const storage::ConfigInstallContext> context{};
    std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection{};
};
// Trusted serial Root install-owner API, never RPC. Roots are private, already
// provisioned and locked in context->selection order. Does not create anchors.
// Caller supplies actual install/branch/reset/readers/journal evidence and keeps
// target disabled until its separate activation gate passes. Metadata-complete
// is not an install/boot/activation grant or whole-job registry reservation.
class RootConfigPublisher final {
public:
    RootConfigPublisher(std::unique_ptr<platform::DurableFiles> context,
        std::unique_ptr<platform::DurableFiles> selection,std::uint64_t free_floor_bytes=64U*1024U);
    // Job mode: publish requires a matching durable reservation. No fallback to
    // legacy allocation. Job root is distinct, private and provisioned already.
    RootConfigPublisher(std::unique_ptr<platform::DurableFiles> context,
        std::unique_ptr<platform::DurableFiles> selection,std::unique_ptr<platform::DurableFiles> jobs,
        std::uint64_t free_floor_bytes=64U*1024U);
    ~RootConfigPublisher();
    RootConfigPublisher(const RootConfigPublisher&)=delete;
    RootConfigPublisher& operator=(const RootConfigPublisher&)=delete;
    [[nodiscard]] RootConfigPublicationResult inspect(storage::FileOperation={},RootMetadataRead=RootMetadataRead::reconcile);
    [[nodiscard]] RootConfigPublicationResult publish(const RootConfigPublicationRequest&,storage::FileOperation={});
    // Trusted Root-only API; ID belongs to the reservation/activation attempt,
    // not the stable installation ID. Refresh invalidates older handles.
    [[nodiscard]] RootConfigReservationResult reserve_job(std::string_view,const RootConfigPublicationRequest&,
                                                        storage::FileOperation={});
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace sbk::edge::update
