#pragma once
#include <sbk_edge/storage/file_config_store.hpp>
#include <sbk_edge/storage/config_branch_abandonment.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::storage {class BranchAbandonmentIndex;}
namespace sbk::edge::update {
inline constexpr std::size_t root_job_record_limit = 127;
inline constexpr std::uint64_t root_job_record_header_bytes = 80;
enum class RootJobRecordError { none, invalid_request, busy, capacity, recovery_required, io_failed, unsupported, cancelled, closed, conflict };
struct RootJobRecordScope {
    std::string reservation_id, job_id, installation_operation, source_slot, target_slot, release_sha256, reset_epoch;
    std::uint64_t generation{}, reset_generation{};
    bool operator==(const RootJobRecordScope&) const = default;
};
struct RootJobRecordSpec {
    std::string key;
    std::uint64_t maximum_payload_bytes{};
    bool operator==(const RootJobRecordSpec&) const = default;
};
struct RootJobRecordRequest {
    RootJobRecordScope scope;
    std::vector<RootJobRecordSpec> records;
    bool operator==(const RootJobRecordRequest&) const = default;
};
struct RootJobRecordResult {
    RootJobRecordError error{RootJobRecordError::none};
    platform::FileError file_error{platform::FileError::none};
    [[nodiscard]] bool ok() const noexcept { return error == RootJobRecordError::none; }
};
enum class RootJobRecordState { unused_bytes, complete_bytes };
enum class RootJobRecordCapture { contents, verify_unused_extents };
// Completion/recovery may use already allocated records after headroom is lost.
// This does not grant an effect or permit new files, replacement or allocation.
enum class RootJobRecordSpace { preserve_floor, reserved_only };
struct RootJobRecordRead : RootJobRecordResult {
    RootJobRecordState state{RootJobRecordState::unused_bytes};
    std::string payload;
};
// Entries follow the immutable request's sorted keys. This value owns its bytes
// and carries no admission/grant authority. Capture is bounded by declared sizes.
struct RootJobRecordSnapshot : RootJobRecordResult { std::vector<RootJobRecordRead> records; };
using RootJobRecordRetentionBinding=storage::BranchRecordReservationPin;
struct RootJobRecordRetentionResult : RootJobRecordResult { std::optional<RootJobRecordRetentionBinding> binding; };
struct RootJobRecordRetirement {
    std::string reservation_id;
    RootJobRecordRetentionBinding binding;
};
namespace detail { struct RootRecordState; struct RootRecordOwner; }
// Session-owned preimage from a strict capture. It conveys no write authority.
class RootJobRecordCapturePin final {
public:
    [[nodiscard]] const RootJobRecordSnapshot& snapshot() const noexcept { return snapshot_; }
private:
    friend class RootJobRecordSession;
    RootJobRecordCapturePin(std::weak_ptr<detail::RootRecordState> owner, RootJobRecordSpace space,
        RootJobRecordSnapshot snapshot, std::vector<std::string> envelopes);
    const std::weak_ptr<detail::RootRecordState> owner_;
    const RootJobRecordSpace space_;
    const RootJobRecordSnapshot snapshot_;
    const std::vector<std::string> envelopes_;
};
struct RootJobRecordPinnedCapture : RootJobRecordResult { std::shared_ptr<const RootJobRecordCapturePin> pin; };
// Resource storage only, never an install/activation/no-grant proof. Serial I/O;
// immutable request/inventory live with this handle. valid() does no I/O.
class RootJobRecordSession final {
public:
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] const RootJobRecordRequest& request() const noexcept;
    [[nodiscard]] const platform::RecordReservationInventory& inventory() const noexcept;
    [[nodiscard]] RootJobRecordResult check(storage::FileOperation = {});
    // Read-only observation, no sync/allocation; unused_bytes is not an extent
    // guarantee. check() validates actual future capacity at admission.
    [[nodiscard]] RootJobRecordRead read(std::string_view key, storage::FileOperation = {});
    [[nodiscard]] RootJobRecordSnapshot capture(std::size_t maximum_payload_bytes, storage::FileOperation = {},
        RootJobRecordCapture = RootJobRecordCapture::contents, RootJobRecordSpace = RootJobRecordSpace::preserve_floor);
    [[nodiscard]] RootJobRecordPinnedCapture pin_capture(std::size_t maximum_payload_bytes, storage::FileOperation = {},
        RootJobRecordSpace = RootJobRecordSpace::preserve_floor);
    // Recheck exact record bytes, unused extents and owner/layout on each use.
    [[nodiscard]] RootJobRecordResult verify_capture(const RootJobRecordCapturePin&, storage::FileOperation = {});
    // Re-measures the manifest, physical identity and all record contents under
    // the original container and reservation leases. Read-only on a retained session.
    [[nodiscard]] RootJobRecordRetentionResult inspect_retention_binding(storage::FileOperation = {});
    // One physical write; exact retries confirm existing bytes/durability only.
    [[nodiscard]] RootJobRecordResult put(std::string_view key, std::string_view payload, storage::FileOperation = {},
        RootJobRecordSpace = RootJobRecordSpace::preserve_floor);
private:
    friend struct detail::RootRecordOwner;
    explicit RootJobRecordSession(std::shared_ptr<detail::RootRecordState>);
    RootJobRecordSnapshot capture_impl(std::size_t maximum, storage::FileOperation, RootJobRecordCapture,
        RootJobRecordSpace, std::vector<std::string>* envelopes);
    std::shared_ptr<detail::RootRecordState> state_;
};
struct RootJobRecordOpen : RootJobRecordResult { std::shared_ptr<RootJobRecordSession> session; };
struct RootJobRecordHistory : RootJobRecordResult { std::vector<std::shared_ptr<RootJobRecordSession>> sessions; };
struct RootJobRecordInventoryRow {
    std::string reservation_id;
    std::optional<RootJobRecordScope> scope;
    std::uint64_t reserved_bytes{};
    std::optional<RootJobRecordRetentionBinding> retention_binding{};
    bool retiring{};
};
struct RootJobRecordInventory : RootJobRecordResult {
    std::size_t limit{};
    std::vector<RootJobRecordInventoryRow> jobs;
};
// Trusted serial coordinator. Container is provisioned/private/locked already;
// one active session. Retained and partial jobs count; no implicit GC or repair.
class RootJobRecordStore final {
public:
    explicit RootJobRecordStore(std::unique_ptr<platform::DurableFiles>, std::size_t maximum_jobs = 4,
        std::uint64_t free_floor_bytes = 64U * 1024U,std::shared_ptr<storage::BranchAbandonmentIndex> abandonment={});
    ~RootJobRecordStore();
    [[nodiscard]] std::shared_ptr<storage::BranchAbandonmentIndex> abandonment_index() const noexcept {return abandonment_;}
    [[nodiscard]] RootJobRecordOpen create(const RootJobRecordRequest&, storage::FileOperation = {});
    [[nodiscard]] RootJobRecordOpen open(const RootJobRecordRequest&, storage::FileOperation = {},
        RootJobRecordSpace = RootJobRecordSpace::preserve_floor);
    // Observe every other existing reservation under the same container
    // lock. An empty current ID includes all reservations with no active writer.
    // Returned sessions are read-only and must be released before create.
    // A detached directory is skipped only with an exact binding supplied from
    // the committed lineage checkpoint.
    [[nodiscard]] RootJobRecordHistory open_retained(std::string_view current_reservation, storage::FileOperation = {},
        std::span<const RootJobRecordRetirement> committed_retirements = {});
    // Charges every directory. A missing scope leaves its reservation opaque
    // until recovery establishes the original manifest, inodes and extents.
    [[nodiscard]] RootJobRecordInventory inspect_inventory(storage::FileOperation = {});
    // Read the namespace budget before another store reserves resources.
    // Conflict means the caller must reopen the existing ID with its exact request.
    [[nodiscard]] RootJobRecordResult probe_reservation(std::string_view,storage::FileOperation = {});
    // Maintenance only, under the global owner lock after checkpoint commit.
    // Rechecks the entire attached job before detaching. An interrupted purge
    // charges quota and can resume against the same identity.
    [[nodiscard]] RootJobRecordResult reclaim_retired(const RootJobRecordRetirement&, storage::FileOperation = {});
    // Owner thread only; invalidates extant handles and closes all resources.
    void stop() noexcept;
private:
    std::shared_ptr<storage::BranchAbandonmentIndex> abandonment_;
    std::unique_ptr<detail::RootRecordOwner> owner_;
};
}
