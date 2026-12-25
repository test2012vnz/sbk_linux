#pragma once

#include <sbk_edge/iec104/evn_archive_store.hpp>
#include <sbk_edge/iec104/evn_archive_catalog.hpp>
#include <sbk_edge/iec104/evn_listener_ports.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>

namespace sbk::edge::iec104 {

class EvnArchiveWorker final : public EvnArchiveFeed {
public:
    using Clock = std::chrono::steady_clock;
    using Sample = iec104::EvnArchiveSample;
    using Error = iec104::ArchiveError;
    struct Config {
        std::filesystem::path file;
        iec104::EvnArchiveStation station;
        iec104::ArchiveLimits limits;
        UtcSource utc_now;
        std::uint64_t retention_ms;
        std::int16_t offset_minutes;
        bool record_live{true};
        std::chrono::milliseconds capture_interval{std::chrono::seconds(30)};
        std::chrono::milliseconds flush_interval{std::chrono::minutes(2)};
        std::shared_ptr<ArchiveLineageSource> lineage_source{};
        ArchiveLineageId catalog_producer{}; // zero disables owner catalog capture.
    };
    struct Report {
        iec104::ArchiveState state;
        unsigned faults{};
        bool quota_observed{};
        std::optional<ArchiveLineage> lineage{};
        bool record_limit_reached{};
    };

    explicit EvnArchiveWorker(Config config) : config_(std::move(config)), catalog_(config_.catalog_producer) {
        if (!config_.utc_now || !config_.retention_ms || config_.capture_interval.count() <= 0 ||
            config_.flush_interval.count() <= 0) { ++faults_; return; }
        const auto opened = config_.lineage_source ? store_.open(config_.file, config_.station, config_.limits, *config_.lineage_source) :
            store_.open(config_.file, config_.station, config_.limits);
        if (opened != Error::none || store_.lineage(lineage_) != Error::none ||
            !update_state()) { ++faults_; return; }
        if (const auto before = cutoff(); before && !maintain({}, *before)) { return; }
        refresh_head();
        catalog_.start();
        running_.store(true);
        worker_ = std::jthread([this](std::stop_token stop) {
            try { run(stop); }
            catch (...) { ++faults_; }
            running_.store(false);
            catalog_.close();
        });
    }

    ~EvnArchiveWorker() override { stop(); }
    // Controller-thread lifecycle; may race with inspect_catalog, not with
    // another stop/destruction. Never call from the archive worker itself.
    void stop() noexcept {
        running_.store(false);
        catalog_.close();
        worker_.request_stop();
        if (worker_.joinable()) { worker_.join(); }
    }
    [[nodiscard]] ArchiveCatalogSubmission inspect_catalog(ArchiveCatalogRequest request) {
        return catalog_.submit(std::move(request));
    }

    [[nodiscard]] EvnArchiveStation station() const noexcept override { return config_.station; }

    [[nodiscard]] std::optional<std::uint64_t> cutoff() const override {
        if (!config_.utc_now) { return {}; }
        const auto utc = config_.utc_now();
        if (!utc) { return {}; }
        return *utc > config_.retention_ms ? *utc - config_.retention_ms : 0;
    }

    [[nodiscard]] bool capture_due(Clock::time_point now) const noexcept override {
        // One producer honors this gate. Keep its previous sample until the
        // worker consumes it, including after a worker stall/process suspend.
        return config_.record_live && running_.load() && !record_limit_reached_.load() && now >= capture_due_ && !capture_.load();
    }

    void capture(const northbound::EvnProjection& snapshot, Clock::time_point now) override {
        capture_due_ = now + config_.capture_interval;
        const auto utc = config_.utc_now();
        if (!utc) { return; }
        const auto record = capture_evn_archive(config_.station, 1, snapshot, {utc, config_.offset_minutes});
        if (!record || capture_.exchange(std::make_shared<const Sample>(*record))) { ++faults_; }
    }

    [[nodiscard]] std::shared_ptr<const Sample> head() const noexcept override { return head_.load(); }
    void accepted(std::uint64_t sequence) noexcept override { receipt_.store(sequence); }

    [[nodiscard]] Report report() const {
        const auto view = state_.load();
        return {view ? *view : iec104::ArchiveState{}, faults_.load(), quota_observed_.load(), lineage_, record_limit_reached_.load()};
    }

private:
    bool update_state() {
        iec104::ArchiveState state;
        if (store_.state(state) != Error::none) { ++faults_; return false; }
        state_.store(std::make_shared<const iec104::ArchiveState>(state));
        return true;
    }

    bool maintain(std::span<const Sample> batch, std::uint64_t before) {
        bool record_limit = false;
        const auto result = store_.append(batch, before, &record_limit);
        if (result == Error::quota) { quota_observed_ = true; }
        if (record_limit) {
            // Keep the bounded uncommitted batch. The verified catalog and
            // persisted records remain available for readers and replay.
            record_limit_reached_ = true;
            return false;
        }
        if (result != Error::none) { ++faults_; return false; }
        if (!batch.empty()) { record_limit_reached_ = false; }
        return update_state();
    }

    void refresh_head() {
        std::optional<Sample> oldest;
        if (store_.head(oldest) != Error::none) { ++faults_; head_.store(nullptr); return; }
        head_.store(oldest ? std::make_shared<const Sample>(*oldest) : nullptr);
    }

    void run(std::stop_token stop) {
        using namespace std::chrono_literals;
        std::array<Sample, iec104::EvnArchiveStore::max_batch> batch;
        std::size_t queued{};
        std::uint64_t pending_receipt{};
        auto flush_due = start_ + config_.flush_interval;
        auto prune_due = start_ + 30s;
        auto retry_due = start_;
        while (!stop.stop_requested()) {
            const auto now = Clock::now();
            if (const auto item = capture_.exchange(nullptr)) {
                if (queued < batch.size()) { batch[queued++] = *item; }
                else { ++faults_; }
            }
            if (!pending_receipt) { pending_receipt = receipt_.exchange(0); }
            if (pending_receipt && now >= retry_due) {
                const auto committed = store_.transport_accepted(pending_receipt);
                if (committed == Error::none || committed == Error::expired ||
                    (committed == Error::invalid && update_state() && report().state.cursor >= pending_receipt)) {
                    pending_receipt = 0;
                    update_state();
                    refresh_head();
                } else {
                    ++faults_;
                    retry_due = now + 500ms;
                }
            }
            const auto view = head();
            const auto before = cutoff();
            if (before && !pending_receipt && now >= retry_due && (now >= prune_due || (view && view->utc_milliseconds < *before))) {
                if (maintain({}, *before)) { refresh_head(); }
                prune_due = now + 30s;
                retry_due = now + 100ms;
            }
            if (queued && !pending_receipt && now >= flush_due) {
                const auto kept = std::remove_if(batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(queued),
                    [before](const Sample& sample) { return before && sample.utc_milliseconds < *before; });
                queued = static_cast<std::size_t>(kept - batch.begin());
                if (!queued) { record_limit_reached_ = false; }
                if (queued && maintain(std::span(batch).first(queued), before.value_or(0))) {
                    queued = 0;
                    refresh_head();
                }
                flush_due = now + config_.flush_interval;
            }
            catalog_.service(store_, config_.station);
            std::this_thread::sleep_for(10ms);
        }
        if (const auto sequence = pending_receipt ? pending_receipt : receipt_.exchange(0)) {
            const auto result = store_.transport_accepted(sequence);
            if (result != Error::none && result != Error::expired) { ++faults_; }
        }
        if (const auto item = capture_.exchange(nullptr); item && queued < batch.size()) { batch[queued++] = *item; }
        if (queued) { maintain(std::span(batch).first(queued), cutoff().value_or(0)); }
    }

    const Config config_;
    ArchiveCatalogSampler catalog_;
    // Immutable after construction. Diagnostic metadata, not worker progress,
    // a maintenance grant or a physical generation pin.
    std::optional<ArchiveLineage> lineage_;
    const Clock::time_point start_{Clock::now()};
    Clock::time_point capture_due_{start_ + config_.capture_interval};
    iec104::EvnArchiveStore store_;
    std::atomic<std::shared_ptr<const Sample>> capture_;
    std::atomic<std::shared_ptr<const Sample>> head_;
    std::atomic<std::shared_ptr<const iec104::ArchiveState>> state_;
    std::atomic<std::uint64_t> receipt_{};
    std::atomic<unsigned> faults_{};
    std::atomic_bool quota_observed_{};
    std::atomic_bool record_limit_reached_{};
    std::atomic_bool running_{};
    std::jthread worker_;
};

}  // namespace sbk::edge::iec104
