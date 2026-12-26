// OP01 / Chặng 2A: HistoryIngest thật + FeedPublisher qua Unix datagram socket thật + HistoryStore thật + EventJournal thật.
// Chỉ cổng MountedStore được thay bằng test double (nb02_fake_storage_volume.cpp). Đồng hồ giả điều khiển được:
// nhảy tức thì khi mọi cửa sổ đã được seal (rỗng), hoặc tăng dần tối đa 400 ms mỗi lần gọi để worker không coi là nhảy giờ.
// Usage: sbk-edge-op01-ingest-tests <case> <scratch-parent>
// Cases: invalid_policy_rejected quota_full_automatic_recovery_via_ingest scheduled_age_retention_via_ingest
//        concurrent_status_and_shutdown_tsan
#include <sbk_edge/manager/history_ingest.hpp>

#include "nb02_fake_storage_volume.hpp"

#include <sqlite3.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace sbk::edge;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

using SteadyClock = std::chrono::steady_clock;
constexpr std::int64_t epoch = 1'800'000'000'000;  // căn đúng phút
constexpr auto store_id = "op01-ingest-fixture";
constexpr unsigned devices = 12;                   // 12 thiết bị x 16 điểm = 192 chuỗi (đúng max_series)
constexpr unsigned points_per_device = 16;
constexpr std::uint64_t samples_per_minute = 2ULL * devices * points_per_device;

void check(bool condition, const std::string& reason) {
    if (!condition) { throw std::runtime_error(reason); }
}

template<class F>
void eventually(F condition, const std::string& message, std::chrono::seconds timeout = 20s) {
    const auto deadline = SteadyClock::now() + timeout;
    while (SteadyClock::now() < deadline) {
        if (condition()) { return; }
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("timeout: " + message);
}

std::int64_t mono_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now().time_since_epoch()).count();
}

// ---- Đồng hồ giả -------------------------------------------------------------------------------------------------
namespace fake {
std::mutex mutex;
std::int64_t extra = 0, target = 0;
std::atomic<std::uint64_t> calls{0};

manager::HistoryClock clock() noexcept {
    const auto mono = mono_now();
    ++calls;
    std::lock_guard lock(mutex);
    if (extra != target) { extra += std::clamp<std::int64_t>(target - extra, -400, 400); }
    return {mono, mono + extra};
}
void jump_to(std::int64_t utc) {  // chỉ gọi khi worker đang rảnh và mọi cửa sổ đã seal
    std::lock_guard lock(mutex);
    extra = target = utc - mono_now();
}
void ramp_to(std::int64_t utc) {
    std::lock_guard lock(mutex);
    target = utc - mono_now();
}
bool idle() {
    std::lock_guard lock(mutex);
    return extra == target;
}
void wait_iterations(std::uint64_t count) {
    const auto start = calls.load();
    eventually([&] { return calls.load() >= start + count; }, "worker iterations", 30s);
}
}  // namespace fake

// ---- Fixture -----------------------------------------------------------------------------------------------------
struct Scratch {
    explicit Scratch(const fs::path& parent) {
        auto pattern = (parent / "op01-ingest-XXXXXX").string();
        check(::mkdtemp(pattern.data()) != nullptr, "scratch directory");
        root = pattern;
        fs::create_directories(root / "sd/history");
        fs::create_directories(root / "data/journal");
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    fs::path root;
    [[nodiscard]] fs::path socket() const { return root / "history.sock"; }
    [[nodiscard]] fs::path history_db() const { return root / "sd/history/history.db"; }
    [[nodiscard]] fs::path events_db() const { return root / "data/journal/events.db"; }
};

manager::HistoryIngestOptions make_options(const Scratch& scratch) {
    manager::HistoryIngestOptions options;
    options.socket = scratch.socket();
    options.runtime_uid = ::geteuid();
    options.history_volume = {scratch.root / "sd", "/dev/fake-sd"};
    options.journal_volume = {scratch.root / "data", "/dev/fake-data"};
    options.store_id = store_id;
    options.clock = fake::clock;
    return options;
}

std::shared_ptr<const domain::DeviceSnapshot> make_snapshot(std::uint32_t device, std::uint64_t sequence) {
    domain::RuntimeEpoch runtime;
    runtime.bytes[0] = 1;
    const auto now = SteadyClock::now();
    std::vector<domain::PointSample> samples;
    for (unsigned p = 1; p <= points_per_device; ++p) {
        samples.push_back({{static_cast<domain::PointId>(p), 0}, {domain::PointQuality::good, 10.0 + device, now}});
    }
    const auto built = domain::build_device_snapshot({1, {runtime, device, 1, 1}, sequence}, now, now,
        std::move(samples), points_per_device);
    check(built.snapshot != nullptr, "build snapshot");
    return built.snapshot;
}

// Mỗi phút: nhảy tới giây 55 (cửa sổ rỗng), gửi 2 vòng snapshot qua socket thật, rồi tăng dần qua mốc seal.
class Driver {
public:
    explicit Driver(const fs::path& socket) : publisher_(socket) {}
    void minute(manager::HistoryIngest& ingest, std::int64_t start_utc) {
        fake::jump_to(start_utc + 55'000);
        fake::wait_iterations(4);
        const auto before = ingest.status().accepted;
        for (int round = 0; round < 2; ++round) {
            for (std::uint32_t device = 1; device <= devices; ++device) {
                eventually([&] { return publisher_.offer(*make_snapshot(device, ++sequence_)); }, "offer snapshot", 10s);
            }
            std::this_thread::sleep_for(5ms);
        }
        eventually([&] { return ingest.status().accepted >= before + samples_per_minute; }, "accepted samples");
        fake::ramp_to(start_utc + 62'000);
        eventually([] { return fake::idle(); }, "clock ramp", 30s);
        fake::wait_iterations(4);
    }

private:
    history::FeedPublisher publisher_;
    std::uint64_t sequence_{0};
};

std::int64_t minute_start(unsigned index) { return epoch + static_cast<std::int64_t>(index) * history::minute_ms; }

// ---- Kiểm chứng sau khi HistoryIngest đã dừng ---------------------------------------------------------------------------
std::string quick_check(const fs::path& path) {
    sqlite3* raw{};
    check(sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "open " + path.string());
    sqlite3_stmt* stmt{};
    std::string result;
    if (sqlite3_prepare_v2(raw, "PRAGMA quick_check", -1, &stmt, nullptr) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
        result = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    }
    sqlite3_finalize(stmt);
    sqlite3_close(raw);
    return result;
}
int count_rows(const fs::path& path, const char* query) {
    sqlite3* raw{};
    if (sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(raw);
        return -1;
    }
    sqlite3_stmt* stmt{};
    int count = -1;
    if (sqlite3_prepare_v2(raw, query, -1, &stmt, nullptr) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    sqlite3_close(raw);
    return count;
}
std::unique_ptr<history::HistoryStore> open_reader(const Scratch& scratch) {
    auto [reader, error] = history::HistoryStore::open(scratch.history_db(), store_id, history::OpenMode::read_only);
    check(reader != nullptr && error == history::Error::none, "open history.db read-only");
    return std::move(reader);
}
history::Series series_of(std::uint32_t device) {
    return {device, 1, {domain::PointId::current_l1, 0}, 1};
}

// ---- Ca 1 --------------------------------------------------------------------------------------------------------------
void invalid_policy_rejected(const fs::path& parent) {
    Scratch scratch(parent);
    auto expect_rejected = [&](const char* what, auto mutate) {
        auto options = make_options(scratch);
        mutate(options);
        bool thrown = false;
        try {
            manager::HistoryIngest ingest(std::move(options));
        } catch (const std::invalid_argument& error) {
            thrown = std::string(error.what()) == "history_retention_policy";
        }
        check(thrown, std::string("rejected: ") + what);
        check(!fs::exists(scratch.socket()), std::string("no socket after rejection: ") + what);
        check(!fs::exists(scratch.history_db()) && !fs::exists(scratch.events_db()), std::string("no database: ") + what);
    };
    expect_rejected("zero retention window", [](auto& o) { o.retention.retention_window_ms = 0; });
    expect_rejected("negative retention window", [](auto& o) { o.retention.retention_window_ms = -1; });
    expect_rejected("zero prune batch", [](auto& o) { o.retention.max_prune_batch = 0; });
    expect_rejected("prune batch above max_batch_rows", [](auto& o) { o.retention.max_prune_batch = history::max_batch_rows + 1; });
    expect_rejected("zero prune rounds", [](auto& o) { o.retention.max_prune_rounds = 0; });
    expect_rejected("quota step below one minute", [](auto& o) { o.retention.quota_prune_step_ms = history::minute_ms - 1; });
    expect_rejected("zero prune interval", [](auto& o) { o.prune_interval = 0ms; });
    expect_rejected("negative prune interval", [](auto& o) { o.prune_interval = -5ms; });

    // Mặc định production hợp lệ và socket thật được tạo.
    {
        fake::jump_to(epoch + 55'000);
        manager::HistoryIngest ingest(make_options(scratch));
        check(fs::exists(scratch.socket()), "valid options bind the socket");
        const auto status = ingest.status();
        check(status.pruned_by_age == 0 && status.pruned_by_quota == 0 && status.quota_recoveries == 0, "counters start at zero");
    }
    const manager::HistoryIngestOptions defaults{};
    check(defaults.database_limits.max_database_pages == 30'208 && defaults.database_limits.wal_checkpoint_bytes == 4 * 1024 * 1024 &&
        defaults.prune_interval == std::chrono::minutes(1) && defaults.retention.retention_window_ms == 7LL * 24 * 60 * history::minute_ms,
        "production defaults unchanged");
}

// ---- Ca 2 --------------------------------------------------------------------------------------------------------------
void quota_full_automatic_recovery_via_ingest(const fs::path& parent) {
    Scratch scratch(parent);
    auto options = make_options(scratch);
    options.database_limits = {64, 64 * 1024};
    options.retention.quota_prune_step_ms = 60 * 1000;
    options.prune_interval = 10s;
    unsigned minutes = 0;
    std::uint64_t committed_at_recovery = 0;
    manager::HistoryIngestStatus final_status;
    {
        fake::jump_to(epoch + 55'000);
        manager::HistoryIngest ingest(std::move(options));
        eventually([&] { return ingest.status().online; }, "history online");
        Driver driver(scratch.socket());
        while (ingest.status().quota_recoveries == 0) {
            check(minutes < 60, "quota never reached within 60 minutes");
            driver.minute(ingest, minute_start(minutes++));
            fake::wait_iterations(4);
        }
        committed_at_recovery = ingest.status().committed;
        for (int extra = 0; extra < 4; ++extra) { driver.minute(ingest, minute_start(minutes++)); }
        fake::wait_iterations(6);
        final_status = ingest.status();
        check(final_status.online, "history stays online after recovery");
    }
    check(final_status.quota_recoveries >= 1, "quota_recoveries >= 1");
    check(final_status.pruned_by_quota > 0, "pruned_by_quota > 0");
    check(final_status.committed > committed_at_recovery, "committed keeps growing after the quota was hit");
    check(final_status.pruned_by_age == 0, "age retention does not run in the quota case");

    const auto reader = open_reader(scratch);
    const auto [stats, stats_error] = reader->stats();
    check(stats_error == history::Error::none && stats.oldest_minute_utc_ms && stats.newest_minute_utc_ms, "stats readable");
    const auto newest_start = minute_start(minutes - 1);
    check(*stats.newest_minute_utc_ms == newest_start, "newest window is the last minute driven");
    check(*stats.oldest_minute_utc_ms > epoch, "oldest windows were retired by the quota recovery");
    for (std::uint32_t device : {1U, 7U, 12U}) {
        const auto page = reader->read(series_of(device), newest_start - 2 * history::minute_ms, newest_start + history::minute_ms, 16);
        check(page.error == history::Error::none && !page.rows.empty(), "newest windows readable for device");
        check(page.rows.back().start_utc_ms == newest_start && page.rows.back().mean && *page.rows.back().mean == 10.0 + device,
            "newest window carries the exact value");
    }
    check(quick_check(scratch.history_db()) == "ok", "history.db quick_check");
    check(quick_check(scratch.events_db()) == "ok", "events.db quick_check");
    check(count_rows(scratch.events_db(), "SELECT count(*) FROM op02_event") >= 1, "journal kept its events");
    std::cout << "recoveries=" << final_status.quota_recoveries << " pruned_by_quota=" << final_status.pruned_by_quota
              << " committed=" << final_status.committed << " minutes=" << minutes << std::endl;
}

// ---- Ca 3 --------------------------------------------------------------------------------------------------------------
void scheduled_age_retention_via_ingest(const fs::path& parent) {
    Scratch scratch(parent);
    auto options = make_options(scratch);
    options.retention.retention_window_ms = 5 * history::minute_ms;
    options.prune_interval = 50ms;
    manager::HistoryIngestStatus final_status;
    {
        fake::jump_to(epoch + 55'000);
        manager::HistoryIngest ingest(std::move(options));
        eventually([&] { return ingest.status().online; }, "history online");
        Driver driver(scratch.socket());
        for (unsigned minute = 1; minute <= 3; ++minute) { driver.minute(ingest, minute_start(minute)); }
        eventually([&] { return ingest.status().committed >= 3 * devices * points_per_device; }, "minutes 1..3 committed");
        check(ingest.status().pruned_by_age == 0, "nothing is older than the window yet");
        driver.minute(ingest, minute_start(10));
        eventually([&] { return ingest.status().pruned_by_age > 0; }, "scheduled age pruning");
        fake::wait_iterations(10);
        final_status = ingest.status();
    }
    check(final_status.pruned_by_age >= 3 * devices * points_per_device, "all rows of minutes 1..3 were pruned by age");
    check(final_status.pruned_by_quota == 0 && final_status.quota_recoveries == 0, "quota path untouched");
    const auto reader = open_reader(scratch);
    for (std::uint32_t device : {1U, 6U, 12U}) {
        const auto old_rows = reader->read(series_of(device), minute_start(0), minute_start(5), 16);
        check(old_rows.error == history::Error::none && old_rows.rows.empty(), "minutes 1..3 are gone");
        const auto fresh = reader->read(series_of(device), minute_start(10), minute_start(11), 16);
        check(fresh.error == history::Error::none && fresh.rows.size() == 1 && fresh.rows[0].mean &&
            *fresh.rows[0].mean == 10.0 + device, "minute 10 is intact");
    }
    const auto [stats, error] = reader->stats();
    check(error == history::Error::none && stats.oldest_minute_utc_ms && *stats.oldest_minute_utc_ms == minute_start(10), "oldest row is minute 10");
    check(quick_check(scratch.history_db()) == "ok", "history.db quick_check");
    std::cout << "pruned_by_age=" << final_status.pruned_by_age << " committed=" << final_status.committed << std::endl;
}

// ---- Ca 4 --------------------------------------------------------------------------------------------------------------
// Pha A: trần nhỏ nên quota đầy và tự phục hồi trong lúc luồng đọc status chạy liên tục. Pha B: mở lại chính store đó với
// cửa sổ tuổi 5 phút và prune_interval 50 ms, vẫn có luồng đọc status, nên backlog cũ bị cắt theo tuổi. Mỗi pha dừng sạch
// (~HistoryIngest) trước khi mở reader để kiểm chứng.
struct PhaseResult {
    manager::HistoryIngestStatus status;
    std::uint64_t reads{};
    bool monotonic{true};
};

PhaseResult run_phase(const Scratch& scratch, manager::HistoryIngestOptions options, unsigned first_minute, unsigned count) {
    PhaseResult result;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0};
    std::atomic<bool> monotonic{true};
    fake::jump_to(minute_start(first_minute) + 55'000);
    {
        manager::HistoryIngest ingest(std::move(options));
        eventually([&] { return ingest.status().online; }, "history online");
        std::thread reader([&] {
            std::uint64_t last_committed = 0, last_accepted = 0;
            while (!stop.load()) {
                const auto status = ingest.status();
                if (status.committed < last_committed || status.accepted < last_accepted) { monotonic = false; }
                last_committed = status.committed;
                last_accepted = status.accepted;
                ++reads;
            }
        });
        std::exception_ptr failure;
        std::thread sender([&] {
            try {
                Driver driver(scratch.socket());
                for (unsigned minute = first_minute; minute < first_minute + count; ++minute) {
                    driver.minute(ingest, minute_start(minute));
                }
            } catch (...) { failure = std::current_exception(); }
        });
        sender.join();
        stop = true;
        reader.join();
        if (failure) { std::rethrow_exception(failure); }
        fake::wait_iterations(6);
        result.status = ingest.status();
    }  // ~HistoryIngest: dừng sạch
    result.reads = reads.load();
    result.monotonic = monotonic.load();
    return result;
}

void concurrent_status_and_shutdown_tsan(const fs::path& parent) {
    Scratch scratch(parent);
    auto quota = make_options(scratch);
    quota.database_limits = {64, 64 * 1024};
    quota.retention.quota_prune_step_ms = 60 * 1000;
    quota.prune_interval = 50ms;
    const auto a = run_phase(scratch, std::move(quota), 1, 26);
    check(a.monotonic && a.reads > 0, "phase A: status counters monotonic under concurrent reads");
    check(a.status.committed > 0 && a.status.quota_recoveries >= 1 && a.status.pruned_by_quota > 0, "phase A: quota recovery ran");
    check(quick_check(scratch.history_db()) == "ok", "phase A: history.db quick_check after clean shutdown");

    auto age = make_options(scratch);
    age.database_limits = {64, 64 * 1024};
    age.retention.retention_window_ms = 5 * history::minute_ms;
    age.prune_interval = 50ms;
    const auto b = run_phase(scratch, std::move(age), 30, 8);
    check(b.monotonic && b.reads > 0, "phase B: status counters monotonic under concurrent reads");
    check(b.status.committed > 0 && b.status.pruned_by_age > 0, "phase B: age retention ran on the reopened store");
    check(quick_check(scratch.history_db()) == "ok", "phase B: history.db quick_check after clean shutdown");
    check(quick_check(scratch.events_db()) == "ok", "events.db quick_check after clean shutdown");
    const auto reader = open_reader(scratch);
    const auto [stats, error] = reader->stats();
    check(error == history::Error::none && stats.newest_minute_utc_ms && *stats.newest_minute_utc_ms == minute_start(37),
        "newest window is minute 37");
    check(stats.oldest_minute_utc_ms && *stats.oldest_minute_utc_ms >= minute_start(32), "windows older than the age cutoff are gone");
    std::cout << "reads=" << a.reads + b.reads << " quota_recoveries=" << a.status.quota_recoveries << " pruned_by_quota="
              << a.status.pruned_by_quota << " pruned_by_age=" << b.status.pruned_by_age << " committed=" << a.status.committed
              << "+" << b.status.committed << std::endl;
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc != 3) { throw std::runtime_error("usage: <case> <scratch-parent>"); }
    const std::string name = argv[1];
    const fs::path parent = argv[2];
    nb02_fake_volume::reset();
    if (name == "invalid_policy_rejected") { invalid_policy_rejected(parent); }
    else if (name == "quota_full_automatic_recovery_via_ingest") { quota_full_automatic_recovery_via_ingest(parent); }
    else if (name == "scheduled_age_retention_via_ingest") { scheduled_age_retention_via_ingest(parent); }
    else if (name == "concurrent_status_and_shutdown_tsan") { concurrent_status_and_shutdown_tsan(parent); }
    else { throw std::runtime_error("unknown case " + name); }
    std::cout << "OP01 INGEST " << name << " PASS" << std::endl;
    return 0;
} catch (const std::exception& error) {
    std::cerr << "OP01 INGEST FAIL " << error.what() << '\n';
    return 1;
}
