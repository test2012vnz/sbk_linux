#pragma once

#include <sbk_edge/iec104/evn_archive_store.hpp>

#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>

namespace sbk::edge::iec104 {

struct ArchiveCatalogRequest {
    std::chrono::steady_clock::time_point deadline;
    std::stop_token cancellation;
    std::optional<ArchiveLineageId> expected_branch;
};

// Immutable owner metadata, not an authority token or a physical generation pin.
// A missing lineage explicitly describes an unverified legacy database.
struct ArchiveCatalogSample {
    const ArchiveLineageId producer;
    const std::uint64_t sequence;
    const std::chrono::steady_clock::time_point sampled_at;
    const std::chrono::steady_clock::time_point valid_until; // Original request deadline; never renewed.
    const EvnArchiveStation station;
    const std::uint32_t data_schema;
    const std::optional<ArchiveLineage> lineage;
};

enum class ArchiveCatalogError {
    none, invalid, unavailable, busy, expired, conflict, storage_error, capacity, sequence_exhausted
};
struct ArchiveCatalogResult {
    ArchiveCatalogError error{ArchiveCatalogError::unavailable};
    std::shared_ptr<const ArchiveCatalogSample> sample;
};
struct ArchiveCatalogSubmission {
    ArchiveCatalogError error{ArchiveCatalogError::unavailable};
    // Rejections have no future. Accepted futures never wait in their destructor.
    std::future<ArchiveCatalogResult> completion;
};

class EvnArchiveWorker;
class ArchiveCatalogSampler final {
public:
    static constexpr unsigned max_outstanding = 4; // pending + in-flight + retained samples
    static constexpr auto max_window = std::chrono::milliseconds(500);
    explicit ArchiveCatalogSampler(ArchiveLineageId producer);
    ~ArchiveCatalogSampler();
    ArchiveCatalogSampler(const ArchiveCatalogSampler&) = delete;
    ArchiveCatalogSampler& operator=(const ArchiveCatalogSampler&) = delete;
    [[nodiscard]] ArchiveCatalogSubmission submit(ArchiveCatalogRequest);

private:
    friend class EvnArchiveWorker;
    void start();
    void service(EvnArchiveStore&, EvnArchiveStation);
    void close() noexcept;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sbk::edge::iec104
