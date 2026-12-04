#pragma once
#include <sbk_edge/storage/file_config_store.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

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
struct RootJobRecordRead : RootJobRecordResult {
    RootJobRecordState state{RootJobRecordState::unused_bytes};
    std::string payload;
};
// Entries follow the immutable request's sorted keys. This value owns its bytes
// and carries no admission/grant authority. Capture is bounded by declared sizes.
struct RootJobRecordSnapshot : RootJobRecordResult { std::vector<RootJobRecordRead> records; };
namespace detail { struct RootRecordState; struct RootRecordOwner; }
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
    [[nodiscard]] RootJobRecordSnapshot capture(std::size_t maximum_payload_bytes, storage::FileOperation = {});
    // One physical write; exact retries confirm existing bytes/durability only.
    [[nodiscard]] RootJobRecordResult put(std::string_view key, std::string_view payload, storage::FileOperation = {});
private:
    friend struct detail::RootRecordOwner;
    explicit RootJobRecordSession(std::shared_ptr<detail::RootRecordState>);
    std::shared_ptr<detail::RootRecordState> state_;
};
struct RootJobRecordOpen : RootJobRecordResult { std::shared_ptr<RootJobRecordSession> session; };
// Trusted serial coordinator. Container is provisioned/private/locked already;
// one active session. Retained and partial jobs count; no implicit GC or repair.
class RootJobRecordStore final {
public:
    explicit RootJobRecordStore(std::unique_ptr<platform::DurableFiles>, std::size_t maximum_jobs = 4,
        std::uint64_t free_floor_bytes = 64U * 1024U);
    ~RootJobRecordStore();
    [[nodiscard]] RootJobRecordOpen create(const RootJobRecordRequest&, storage::FileOperation = {});
    [[nodiscard]] RootJobRecordOpen open(const RootJobRecordRequest&, storage::FileOperation = {});
    // Owner thread only; invalidates extant handles and closes all resources.
    void stop() noexcept;
private:
    std::unique_ptr<detail::RootRecordOwner> owner_;
};
}
