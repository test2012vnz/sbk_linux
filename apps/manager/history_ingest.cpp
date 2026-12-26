#include <sbk_edge/manager/history_ingest.hpp>
#include <sbk_edge/observability/event_journal.hpp>

#include <cmath>
#include <stdexcept>
#include <cstdio>
#include <map>
#include <stop_token>
#include <sys/statvfs.h>
#include <sys/timex.h>
#include <utility>

namespace sbk::edge::manager {
namespace {

using namespace std::chrono_literals;
using namespace history;
using platform::linux::MountedStore;
using Steady = std::chrono::steady_clock;
constexpr std::int64_t max_age_ms = 5'000;
constexpr std::int64_t min_utc_ms = 1'577'836'800'000;
constexpr std::int64_t seal_delay_ms = 500;
constexpr auto max_series = 192U;
constexpr auto max_samples = 1202U;
constexpr std::uint64_t min_userdata_free = 8 * 1024 * 1024;

struct Window {
    std::int64_t start{};
    std::uint64_t last_sequence{};
    std::int64_t last_mono{};
    std::vector<Observation> observations;
};

bool admitted_journal(const std::filesystem::path& path) {
    struct statvfs fs{};
    return ::statvfs(path.c_str(), &fs) == 0 && static_cast<std::uint64_t>(fs.f_bavail) * fs.f_frsize >= min_userdata_free;
}

}  // namespace

HistoryClock history_clock() noexcept {
    const auto mono = std::chrono::duration_cast<std::chrono::milliseconds>(Steady::now().time_since_epoch()).count();
    const auto utc = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    timex status{};
    const auto result = ::adjtimex(&status);
    const bool trusted = result >= 0 && result != TIME_ERROR && !(status.status & (STA_UNSYNC | STA_CLOCKERR)) && utc >= min_utc_ms;
    return {mono, trusted ? std::optional{utc} : std::nullopt};
}

class HistoryIngest::Worker {
public:
    Worker(HistoryIngestOptions options)
        : feed(options.socket, options.runtime_uid), history_media(std::move(options.history_volume), "history"),
          journal_media(std::move(options.journal_volume), "journal"), identity(std::move(options.store_id)),
          clock(options.clock), confirmed_revision(std::move(options.confirmed_revision)),
          limits(options.database_limits), retention(options.retention), prune_interval(options.prune_interval),
          thread([this](std::stop_token stop) { run(stop); }) {}

    HistoryIngestStatus status() const noexcept {
        return {online.load(), accepted.load(), dropped.load(), committed.load(), recorded_gaps.load(),
            pruned_by_age.load(), pruned_by_quota.load(), quota_recoveries.load()};
    }

private:
    void journal_event(bool ready, std::int64_t utc) {
        const auto revision = confirmed_revision ? confirmed_revision->exchange(0) : 0;
        if (journal_state == ready && !revision) { return; }
        const auto media = journal_media.locate();
        if (!media || !admitted_journal(media->directory) || utc < min_utc_ms) { return; }
        if (journal_location && !journal_media.matches(*journal_location)) { journal.reset(); journal_location.reset(); }
        if (!journal) {
            const auto path = media->directory / "events.db";
            auto next = std::make_unique<observability::EventJournal>();
            const auto mode = std::filesystem::exists(path) ? observability::JournalOpenMode::open_existing :
                observability::JournalOpenMode::create_new;
            if (next->open(path, mode, {1024, 256}) != observability::JournalError::none ||
                !journal_media.matches(*media)) { return; }
            journal_location = media;
            journal = std::move(next);
        }
        std::array<observability::Event, 2> events{};
        std::size_t count = 0;
        if (journal_state != ready) {
            events[count++] = {observability::EventSource::manager,
                ready ? observability::EventCode::resource_recovered : observability::EventCode::resource_unavailable,
                ready ? observability::Severity::info : observability::Severity::warning, utc, {}, {}, {}};
        }
        if (revision) {
            events[count++] = {observability::EventSource::manager, observability::EventCode::config_applied,
                observability::Severity::info, utc, revision, {}, {}};
        }
        observability::AppendReceipt receipt{};
        if (journal->append(std::span{events}.first(count), receipt) != observability::JournalError::none) {
            journal.reset();
            journal_location.reset();
        } else {
            journal_state = ready;
        }
    }

    void discard_windows() {
        for (const auto& [key, window] : windows) {
            (void)key;
            dropped += window.observations.size();
        }
        windows.clear();
    }

    void close_history(std::int64_t utc) {
        if (online.exchange(false)) {
            if (utc > 0 && !offline_since) { offline_since = utc; }
        }
        discard_windows();
        writer.reset();
        location.reset();
    }

    void assess_media(std::int64_t utc) {
        if (location && !history_media.matches(*location)) { close_history(utc); }
        if (writer) { return; }
        const auto media = history_media.locate();
        if (!media) {
            if (!offline_since && utc > 0) {
                offline_since = utc;
            }
            return;
        }
        if (failed_mount == media->mount_id) { return; }
        const auto path = media->directory / "history.db";
        auto [opened, error] = HistoryStore::open(path, identity,
            std::filesystem::exists(path) ? OpenMode::read_write : OpenMode::create_new, limits);
        if (error != Error::none || !history_media.matches(*media)) { return; }
        writer = std::move(opened);
        location = media;
        online = true;
    }

    void flush(std::int64_t utc) {
        if (!writer || (pending.empty() && (!offline_since || utc <= *offline_since))) { return; }
        if (!history_media.matches(*location)) { pending.clear(); close_history(utc); return; }
        const auto gap = offline_since && utc > *offline_since ?
            std::optional{Gap{std::nullopt, *offline_since, utc, GapReason::writer_unavailable, 0}} : std::nullopt;
        const auto outcome = append_with_retention(*writer, pending, gap ? std::span{&*gap, 1} : std::span<const Gap>{},
            utc, retention);
        pruned_by_quota += outcome.pruned_by_quota;
        if (outcome.recovered_from_full) { ++quota_recoveries; }
        const auto result = outcome.error;
        if (result == Error::none) {
            if (gap) { offline_since.reset(); ++recorded_gaps; }
            committed += pending.size();
            pending.clear();
        } else if (result == Error::commit_unknown) {
            // Keep the same keys and the same gap endpoint until retry has resolved the commit.
            if (gap) { retry_gap = gap; offline_since.reset(); }
            writer.reset();
            location.reset();
            online = false;
        } else if (result == Error::full) {
            dropped += pending.size();
            pending.clear();
            if (!offline_since) { offline_since = utc; }
        } else if (result != Error::busy) {
            dropped += pending.size();
            pending.clear();
            failed_mount = location->mount_id;
            close_history(utc);
        }
    }

    void finish(const Segment& key, Window& window, std::optional<Observation> boundary) {
        if (boundary) { window.observations.push_back(*boundary); }
        if (!window.observations.empty()) {
            const auto minute = summarize_minute(key, window.start, max_age_ms, window.observations);
            if (minute && pending.size() < max_batch_rows - 1) { pending.push_back(*minute); }
            else { ++dropped; }
        }
        window.observations.clear();
    }

    void accept(const FeedBatch& batch, const HistoryClock& now) {
        if (!writer || retry_gap || !now.utc_ms) { dropped += batch.count; return; }
        const auto& binding = batch.stamp.binding;
        for (const auto& item : std::span{batch.points}.first(batch.count)) {
            if (item.monotonic_ms > now.monotonic_ms || now.monotonic_ms - item.monotonic_ms > max_age_ms) {
                ++dropped;
                continue;
            }
            const auto utc = *now.utc_ms - (now.monotonic_ms - item.monotonic_ms);
            const auto start = utc - utc % minute_ms;
            if (*now.utc_ms - (start + minute_ms) > seal_delay_ms) { ++dropped; continue; }
            Segment key{{binding.device_id, binding.identity_generation, item.key, 1}, binding.runtime_epoch,
                binding.config_revision};
            auto found = windows.find(key);
            if (found == windows.end()) {
                if (windows.size() >= max_series) { ++dropped; continue; }
                found = windows.try_emplace(key).first;
                found->second.start = start;
                found->second.observations.reserve(max_samples + 1);
            }
            auto& window = found->second;
            auto& samples = window.observations;
            const Observation observation{utc, batch.stamp.sequence, item.quality, item.value};
            if (start < window.start || item.monotonic_ms <= window.last_mono || batch.stamp.sequence <= window.last_sequence ||
                (start == window.start && !samples.empty() && utc <= samples.back().utc_ms)) {
                ++dropped;
                continue;
            }
            if (start != window.start) {
                const auto prev = samples.empty() ? std::optional<Observation>{} : std::optional{samples.back()};
                finish(key, window, utc == window.start + minute_ms ? std::optional{observation} : std::nullopt);
                window.start = start;
                if (prev && start - prev->utc_ms < max_age_ms) { samples.push_back(*prev); }
            }
            if (samples.size() >= max_samples) { ++dropped; continue; }
            samples.push_back(observation);
            window.last_mono = item.monotonic_ms;
            window.last_sequence = batch.stamp.sequence;
            ++accepted;
        }
    }

    void seal(std::int64_t utc) {
        for (auto it = windows.begin(); it != windows.end();) {
            auto& window = it->second;
            if (utc > window.start + minute_ms + seal_delay_ms) {
                finish(it->first, window, std::nullopt);
                it = windows.erase(it);
            } else { ++it; }
        }
    }

    void run(std::stop_token stop) noexcept {
        auto next_media = Steady::time_point{};
        auto next_prune = Steady::time_point{};
        std::optional<std::int64_t> offset;
        while (!stop.stop_requested()) {
            try {
                const auto stamp = clock();
                auto utc = stamp.utc_ms.value_or(0);
                if (utc > 0) {
                    const auto delta = utc - stamp.monotonic_ms;
                    if (offset && std::abs(delta - *offset) > seal_delay_ms) {
                        discard_windows();
                        utc = 0;
                    }
                    offset = delta;
                } else if (offset) {
                    discard_windows();
                    offset.reset();
                }
                const auto now = Steady::now();
                if (now >= next_media) {
                    assess_media(utc);
                    journal_event(online.load(), utc);
                    next_media = now + 250ms;
                }
                for (unsigned i = 0; i < 16; ++i) {
                    FeedBatch batch{};
                    const auto result = feed.take(batch);
                    if (result == FeedReceiver::Result::empty) { break; }
                    if (result == FeedReceiver::Result::sample) {
                        const auto receipt = clock();
                        const auto received_utc = receipt.utc_ms.value_or(0);
                        const auto shift = (received_utc - receipt.monotonic_ms) - (utc - stamp.monotonic_ms);
                        if (utc <= 0 || received_utc <= 0 || std::abs(shift) > seal_delay_ms) { dropped += batch.count; }
                        else { accept(batch, receipt); }
                    }
                    else { ++dropped; }
                }
                if (writer && retry_gap && location && history_media.matches(*location)) {
                    const auto result = writer->append(pending, std::span{&*retry_gap, 1});
                    if (result == Error::none) {
                        ++recorded_gaps;
                        committed += pending.size();
                        retry_gap.reset();
                        pending.clear();
                    } else if (result != Error::busy) {
                        failed_mount = location->mount_id;
                        close_history(utc);
                    }
                }
                if (writer && !retry_gap && utc > 0) {
                    seal(utc);
                    flush(utc);
                    if (writer && now >= next_prune && utc > retention.retention_window_ms) {
                        const auto outcome = enforce_age_retention(*writer, utc, retention);
                        pruned_by_age += outcome.pruned_by_age;
                        const bool backlog = outcome.error == Error::none &&
                            outcome.pruned_by_age >= retention.max_prune_batch * retention.max_prune_rounds;
                        next_prune = now + (backlog ? std::chrono::milliseconds(100) : prune_interval);
                    }
                }
            } catch (...) {
                online = false;
                writer.reset();
                location.reset();
                ++dropped;
            }
            std::this_thread::sleep_for(10ms);
        }
    }

    FeedReceiver feed;
    MountedStore history_media, journal_media;
    std::string identity;
    HistoryClock (*clock)() noexcept;
    std::shared_ptr<std::atomic<std::uint64_t>> confirmed_revision;
    Limits limits;
    RetentionPolicy retention;
    std::chrono::milliseconds prune_interval;
    std::optional<MountedStore::Location> location, journal_location;
    std::optional<bool> journal_state;
    std::unique_ptr<HistoryStore> writer;
    std::unique_ptr<observability::EventJournal> journal;
    std::map<Segment, Window> windows;
    std::vector<Minute> pending;
    std::optional<std::int64_t> offline_since;
    std::optional<Gap> retry_gap;
    std::uint64_t failed_mount{};
    std::atomic_bool online{};
    std::atomic<std::uint64_t> accepted{}, dropped{}, committed{}, recorded_gaps{};
    std::atomic<std::uint64_t> pruned_by_age{}, pruned_by_quota{}, quota_recoveries{};
    std::jthread thread;
};

namespace {
HistoryIngestOptions validated(HistoryIngestOptions options) {
    if (!history::valid(options.retention) || options.prune_interval <= std::chrono::milliseconds::zero()) {
        throw std::invalid_argument("history_retention_policy");
    }
    return options;
}
}  // namespace

HistoryIngest::HistoryIngest(HistoryIngestOptions options)
    : worker_(std::make_unique<Worker>(validated(std::move(options)))) {}
HistoryIngest::~HistoryIngest() = default;
HistoryIngestStatus HistoryIngest::status() const noexcept { return worker_->status(); }

}  // namespace sbk::edge::manager
