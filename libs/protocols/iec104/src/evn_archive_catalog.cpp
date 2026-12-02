#include <sbk_edge/iec104/evn_archive_catalog.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace sbk::edge::iec104 {
namespace {
using Clock = std::chrono::steady_clock;
bool nonzero(const ArchiveLineageId& id) {
    return std::any_of(id.begin(), id.end(), [](auto byte) { return byte != 0; });
}
bool expired(const ArchiveCatalogRequest& request) {
    return request.cancellation.stop_requested() || Clock::now() >= request.deadline;
}
struct Credits { std::atomic<unsigned> used{}; };
struct Lease {
    explicit Lease(std::shared_ptr<Credits> value) : credits(std::move(value)) {}
    ~Lease() { credits->used.fetch_sub(1); }
    std::shared_ptr<Credits> credits;
};
struct Job {
    ArchiveCatalogRequest request;
    std::shared_ptr<Lease> lease;
    std::promise<ArchiveCatalogResult> result;
};
struct OwnedSample {
    std::shared_ptr<Lease> lease;
    ArchiveCatalogSample value;
};
}

class ArchiveCatalogSampler::Impl final {
public:
    explicit Impl(ArchiveLineageId producer) : producer_(producer) {}
    ~Impl() { close(); }

    void start() {
        std::lock_guard lock(mutex_);
        if (!closed_ && nonzero(producer_)) { accepting_ = true; }
    }

    ArchiveCatalogSubmission submit(ArchiveCatalogRequest request) {
        const auto now = Clock::now();
        if (request.deadline > now + max_window || (request.expected_branch && !nonzero(*request.expected_branch))) {
            return {ArchiveCatalogError::invalid, {}};
        }
        if (expired(request)) { return {ArchiveCatalogError::expired, {}}; }
        {
            std::lock_guard lock(mutex_);
            if (!accepting_) { return {ArchiveCatalogError::unavailable, {}}; }
        }
        auto used = credits_->used.load();
        do {
            if (used >= max_outstanding) { return {ArchiveCatalogError::busy, {}}; }
        } while (!credits_->used.compare_exchange_weak(used, used + 1));

        std::shared_ptr<Lease> lease;
        try { lease = std::make_shared<Lease>(credits_); }
        catch (const std::bad_alloc&) { credits_->used.fetch_sub(1); return {ArchiveCatalogError::capacity, {}}; }
        try {
            auto job = std::make_shared<Job>(Job{std::move(request), std::move(lease), {}});
            auto future = job->result.get_future();
            std::lock_guard lock(mutex_);
            if (!accepting_) { return {ArchiveCatalogError::unavailable, {}}; }
            if (expired(job->request)) { return {ArchiveCatalogError::expired, {}}; }
            // Credits already bound queued + in-flight + completed/retained jobs.
            if (queued_ == pending_.size()) { return {ArchiveCatalogError::busy, {}}; }
            pending_[(head_ + queued_) % pending_.size()] = std::move(job);
            ++queued_;
            return {ArchiveCatalogError::none, std::move(future)};
        } catch (const std::bad_alloc&) { return {ArchiveCatalogError::capacity, {}}; }
    }

    void service(EvnArchiveStore& store, EvnArchiveStation station) {
        std::shared_ptr<Job> job;
        {
            std::lock_guard lock(mutex_);
            if (!accepting_ || !queued_) { return; }
            job = std::move(pending_[head_]);
            head_ = (head_ + 1) % pending_.size();
            --queued_;
        }
        ArchiveCatalogResult result;
        if (expired(job->request)) { result.error = ArchiveCatalogError::expired; }
        else if (sequence_ == std::numeric_limits<std::uint64_t>::max()) { result.error = ArchiveCatalogError::sequence_exhausted; }
        else {
            const auto sampled = Clock::now(); // Original worker timestamp, before SQLite I/O.
            std::optional<ArchiveLineage> lineage;
            const auto error = store.lineage(lineage);
            if (error != ArchiveError::none) { result.error = ArchiveCatalogError::storage_error; }
            else if (job->request.expected_branch && (!lineage || lineage->branch != *job->request.expected_branch)) {
                result.error = ArchiveCatalogError::conflict;
            } else {
                try {
                    auto owned = std::make_shared<OwnedSample>(OwnedSample{job->lease,
                        {producer_, sequence_ + 1, sampled, job->request.deadline, station, EvnArchiveStore::data_schema_version, std::move(lineage)}});
                    const auto* sample = &owned->value;
                    result.sample = std::shared_ptr<const ArchiveCatalogSample>(std::move(owned), sample);
                    result.error = ArchiveCatalogError::none;
                    ++sequence_;
                } catch (const std::bad_alloc&) { result.error = ArchiveCatalogError::capacity; }
            }
        }
        // No SQLite, allocation or user callback in this lock. std::future has
        // no inline continuations; completion linearizes with submit/close.
        std::lock_guard lock(mutex_);
        if (!accepting_) { result = {ArchiveCatalogError::unavailable, {}}; }
        else if (expired(job->request)) { result = {ArchiveCatalogError::expired, {}}; }
        job->result.set_value(std::move(result));
    }

    void close() noexcept {
        std::array<std::shared_ptr<Job>, max_outstanding> retired;
        {
            std::lock_guard lock(mutex_);
            accepting_ = false; closed_ = true; queued_ = 0;
            retired.swap(pending_);
        }
        for (const auto& job : retired) {
            if (job) { job->result.set_value({expired(job->request) ? ArchiveCatalogError::expired : ArchiveCatalogError::unavailable, {}}); }
        }
    }

private:
    const ArchiveLineageId producer_;
    const std::shared_ptr<Credits> credits_{std::make_shared<Credits>()};
    std::mutex mutex_;
    std::array<std::shared_ptr<Job>, max_outstanding> pending_;
    std::size_t head_{}, queued_{};
    bool accepting_{}, closed_{};
    std::uint64_t sequence_{}; // Serial worker only.
};

ArchiveCatalogSampler::ArchiveCatalogSampler(ArchiveLineageId producer) {
    if (nonzero(producer)) { impl_ = std::make_unique<Impl>(producer); }
}
ArchiveCatalogSampler::~ArchiveCatalogSampler() = default;
ArchiveCatalogSubmission ArchiveCatalogSampler::submit(ArchiveCatalogRequest request) {
    return impl_ ? impl_->submit(std::move(request)) : ArchiveCatalogSubmission{};
}
void ArchiveCatalogSampler::start() { if (impl_) { impl_->start(); } }
void ArchiveCatalogSampler::service(EvnArchiveStore& store, EvnArchiveStation station) { if (impl_) { impl_->service(store, station); } }
void ArchiveCatalogSampler::close() noexcept { if (impl_) { impl_->close(); } }
}
