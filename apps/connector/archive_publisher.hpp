#pragma once
#include <sbk_edge/iec104/evn_archive_worker.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <algorithm>
#include <limits>

namespace sbk::edge::connector {
// Main IPC owner thread only. One future, same Manager Client as time reads.
class ArchivePublisher final {
public:
    using Clock = std::chrono::steady_clock;
    ArchivePublisher(iec104::EvnArchiveWorker& worker, ipc::ProfileHash hardware,
        std::shared_ptr<const platform::linux::HostClockSource> source)
        : worker_(worker), hardware_(hardware), source_(std::move(source)) {}
    void poll(ipc::manager_config::Client& client) {
        namespace mc = ipc::manager_config;
        if (clock_failed_) { return; }
        if (Clock::now() < due_) { return; }
        if (!check_clock()) { pending_ = {}; return; }
        if (!pending_.valid()) {
            deadline_ = Clock::now() + std::chrono::milliseconds(500);
            auto submitted = worker_.inspect_catalog({deadline_, {}, {}});
            if (submitted.error != iec104::ArchiveCatalogError::none) { failed(); return; }
            pending_ = std::move(submitted.completion); return;
        }
        if (Clock::now() >= deadline_) { pending_ = {}; failed(); return; }
        if (pending_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) { return; }
        const auto result = pending_.get();
        if (result.error != iec104::ArchiveCatalogError::none || !result.sample) { failed(); return; }
        const auto& sample = *result.sample;
        mc::ArchiveCatalogData data{sample.producer, sample.sequence, nanos(sample.sampled_at), nanos(sample.valid_until),
            hardware_, sample.station.identity, sample.station.common_address, sample.data_schema, {}};
        if (sample.lineage) {
            data.lineage = mc::ArchiveLineageMetadata{sample.lineage->format, sample.lineage->branch,
                static_cast<mc::ArchiveOrigin>(sample.lineage->origin), {}};
            if (sample.lineage->origin == iec104::ArchiveLineageOrigin::adopted) { data.lineage->operation = sample.lineage->operation; }
        }
        const auto now = check_clock();
        if (!now || sample.valid_until != deadline_ || !mc::valid_archive_catalog(data, *now)) { failed(); return; }
        auto response = client.call(mc::ArchiveCatalogQuery{data}, deadline_);
        if (!check_clock()) { return; }
        const auto* reply = response.value ? std::get_if<mc::ArchiveCatalogReply>(&response.value->payload) : nullptr;
        const auto* ack = reply ? std::get_if<mc::ArchiveCatalogAck>(&reply->result) : nullptr;
        if (!ack || ack->producer != data.producer || ack->sequence != data.sequence || Clock::now() >= deadline_) { failed(); return; }
        published_ = ack->sequence; backoff_ = std::chrono::milliseconds(250); due_ = Clock::now() + backoff_;
    }
    std::uint64_t published() const noexcept { return published_; }
    std::uint64_t failures() const noexcept { return failures_; }
    bool clock_failed() const noexcept { return clock_failed_; }
    ipc::ClockFailure clock_failure() const noexcept { return clock_failure_; }
    bool pending() const noexcept { return pending_.valid(); }
private:
    iec104::EvnArchiveWorker& worker_;
    ipc::ProfileHash hardware_;
    std::shared_ptr<const platform::linux::HostClockSource> source_;
    std::future<iec104::ArchiveCatalogResult> pending_;
    Clock::time_point deadline_{}, due_{};
    std::chrono::milliseconds backoff_{250};
    ipc::ClockGuard guard_;
    std::optional<platform::linux::HostClockSample> identity_;
    bool clock_failed_{};
    ipc::ClockFailure clock_failure_{ipc::ClockFailure::none};
    std::uint64_t published_{}, failures_{};
    static std::int64_t nanos(Clock::time_point value) { return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count(); }
    void failed() {
        if (failures_ != std::numeric_limits<std::uint64_t>::max()) { ++failures_; }
        due_ = Clock::now() + backoff_; backoff_ = std::min(backoff_ * 2, std::chrono::milliseconds(2000));
    }
    std::optional<std::int64_t> check_clock() {
        if (clock_failed_) { return {}; }
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            const auto next = source_->sample();
            if (!next) { clock_failure_ = ipc::ClockFailure::sample_unavailable; continue; }
            if (next->boot == ipc::Uuid{} || !next->namespace_inode) {
                clock_failure_ = ipc::ClockFailure::identity; clock_failed_ = true; return {};
            }
            if (identity_ && (next->boot != identity_->boot || next->namespace_device != identity_->namespace_device ||
                next->namespace_inode != identity_->namespace_inode)) {
                clock_failure_ = ipc::ClockFailure::identity; clock_failed_ = true; return {};
            }
            if (identity_ && next->monotonic_before_ns < identity_->monotonic_after_ns) {
                clock_failure_ = ipc::ClockFailure::invalid_sample; clock_failed_ = true; return {};
            }
            if (next->monotonic_before_ns >= 0 && next->monotonic_after_ns >= next->monotonic_before_ns &&
                next->monotonic_after_ns - next->monotonic_before_ns > ipc::limits::bracket_ns) {
                clock_failure_ = ipc::ClockFailure::bracket_too_wide; continue;
            }
            if (const auto error = guard_.observe({next->monotonic_before_ns, next->boottime_ns, next->monotonic_after_ns})) {
                clock_failure_ = *error == ipc::CodecError::clock_discontinuity ? ipc::ClockFailure::discontinuity : ipc::ClockFailure::invalid_sample;
                clock_failed_ = true; return {};
            }
            clock_failure_ = ipc::ClockFailure::none; identity_ = *next; return next->monotonic_after_ns;
        }
        clock_failed_ = true; return {};
    }
};
}
