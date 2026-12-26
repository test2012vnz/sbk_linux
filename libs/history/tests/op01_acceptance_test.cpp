// OP01 acceptance and storage benchmark for sbk::edge::history. Dependency-free runner: it builds
// standalone (libs/history) and inside the main tree. Usage: op01_acceptance_test <case> <scratch>
// [--scale N]. Cases: quality_and_gaps retention_age_pruning quota_full_and_recovery
// reboot_wal_and_concurrent_readers foreign_and_corrupt_fail_closed storage_benchmark.
#include <sbk_edge/history/history_store.hpp>
#include <sbk_edge/history/retention.hpp>

#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace history;
using domain::PointId;
using domain::PointQuality;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr std::int64_t base = 1'800'000'000'000;
constexpr std::int64_t day_ms = 24LL * 60 * minute_ms;
constexpr auto site = "op01-acceptance";

void expect(bool condition, std::string_view message) {
    if (!condition) { throw std::runtime_error(std::string{message}); }
}

struct Scratch {
    explicit Scratch(const fs::path& parent) {
        auto pattern = (parent / "op01-acceptance-XXXXXX").string();
        const auto* name = mkdtemp(pattern.data());
        expect(name != nullptr, "mkdtemp");
        path = name;
    }
    ~Scratch() { std::error_code ignored; fs::remove_all(path, ignored); }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    fs::path path;
};

// ---- minimal SHA-256 (FIPS 180-4) so the file-isolation checks need no crypto dependency ----
std::string sha256_hex(const std::string& data) {
    static constexpr std::array<std::uint32_t, 64> k{
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    std::array<std::uint32_t, 8> h{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string message = data;
    message.push_back(static_cast<char>(0x80));
    while (message.size() % 64 != 56) { message.push_back('\0'); }
    const auto bits = static_cast<std::uint64_t>(data.size()) * 8;
    for (int shift = 56; shift >= 0; shift -= 8) { message.push_back(static_cast<char>((bits >> shift) & 0xff)); }
    const auto rotr = [](std::uint32_t v, unsigned n) { return (v >> n) | (v << (32 - n)); };
    for (std::size_t offset = 0; offset < message.size(); offset += 64) {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) {
            for (std::size_t b = 0; b < 4; ++b) {
                w[i] = (w[i] << 8) | static_cast<std::uint8_t>(message[offset + i * 4 + b]);
            }
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        auto v = h;
        for (std::size_t i = 0; i < 64; ++i) {
            const auto s1 = rotr(v[4], 6) ^ rotr(v[4], 11) ^ rotr(v[4], 25);
            const auto ch = (v[4] & v[5]) ^ (~v[4] & v[6]);
            const auto t1 = v[7] + s1 + ch + k[i] + w[i];
            const auto s0 = rotr(v[0], 2) ^ rotr(v[0], 13) ^ rotr(v[0], 22);
            const auto maj = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
            const auto t2 = s0 + maj;
            v = {t1 + t2, v[0], v[1], v[2], v[3] + t1, v[4], v[5], v[6]};
        }
        for (std::size_t i = 0; i < 8; ++i) { h[i] += v[i]; }
    }
    std::ostringstream out;
    for (const auto word : h) { out << std::hex << std::setw(8) << std::setfill('0') << word; }
    return out.str();
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    expect(in.good(), "slurp open");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void spit(const fs::path& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << data;
    expect(out.good(), "spit");
}

std::string sha256_file(const fs::path& path) { return sha256_hex(slurp(path)); }

// ---- fixtures ----
Segment segment(PointId point = PointId::active_power_total, std::uint32_t device = 1) {
    domain::RuntimeEpoch epoch;
    epoch.bytes[0] = 1;
    return {{device, 1, {point, 0}, 1}, epoch, 3};
}

Minute gauge(const Segment& binding, std::int64_t start, double value) {
    const std::array samples{Observation{start, 1, PointQuality::good, value}};
    const auto row = summarize_minute(binding, start, minute_ms, samples);
    expect(row.has_value(), "gauge fixture");
    return *row;
}

std::unique_ptr<HistoryStore> open(const fs::path& path, OpenMode mode, Limits limits = {}) {
    auto [db, error] = HistoryStore::open(path, site, mode, limits);
    if (!db) { throw std::runtime_error("open fixture: " + std::to_string(static_cast<int>(error))); }
    return db;
}

// Independent read-only integrity check on a separate raw connection.
std::string quick_check(const fs::path& path) {
    sqlite3* raw{};
    expect(sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "quick_check open");
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    sqlite3_stmt* stmt{};
    expect(sqlite3_prepare_v2(db.get(), "PRAGMA quick_check", -1, &stmt, nullptr) == SQLITE_OK, "quick_check prepare");
    std::string result;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        result += reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    }
    sqlite3_finalize(stmt);
    return result;
}

std::int64_t raw_scalar(const fs::path& path, const char* sql) {
    sqlite3* raw{};
    expect(sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "raw open");
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    sqlite3_stmt* stmt{};
    expect(sqlite3_prepare_v2(db.get(), sql, -1, &stmt, nullptr) == SQLITE_OK, "raw prepare");
    expect(sqlite3_step(stmt) == SQLITE_ROW, "raw step");
    const auto value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}

std::size_t count_rows(const HistoryStore& store, const Series& series, std::int64_t begin, std::int64_t end) {
    std::size_t rows = 0;
    std::optional<Cursor> cursor;
    do {
        const auto page = store.read(series, begin, end, max_page_rows, cursor);
        expect(page.error == Error::none, "count_rows read");
        rows += page.rows.size();
        cursor = page.next;
    } while (cursor);
    return rows;
}

// ---- 1. quality_and_gaps ----
void quality_and_gaps(const fs::path& parent) {
    const auto binding = segment();
    const auto now = Clock::now();
    const auto snapshot = domain::build_device_snapshot({1,
        {binding.epoch, binding.series.device, binding.config_revision, binding.series.identity_generation}, 7},
        now, now, {{binding.series.point, {PointQuality::good, 0.0, now}}}, 3);
    expect(static_cast<bool>(snapshot.snapshot), "domain snapshot");
    const auto zero = observe(*snapshot.snapshot, binding, now, std::chrono::seconds(10), base);
    expect(zero && zero->quality == PointQuality::good && zero->value == 0, "measured zero stays a real zero");
    const auto stale = observe(*snapshot.snapshot, binding, now + std::chrono::seconds(30), std::chrono::seconds(10), base);
    expect(stale && stale->quality == PointQuality::stale && !stale->value, "stale never becomes a value");
    expect(!observe(*snapshot.snapshot, binding, now, std::chrono::seconds(10), -5), "untrusted UTC rejected");

    // Quality matrix: only GOOD finite samples contribute.
    const std::array matrix{
        Observation{base, 1, PointQuality::good, 10.0},
        Observation{base + 10'000, 2, PointQuality::stale, 900.0},
        Observation{base + 20'000, 3, PointQuality::communication_error, 800.0},
        Observation{base + 30'000, 4, PointQuality::unknown, 700.0},
        Observation{base + 40'000, 5, PointQuality::invalid_value, std::nan("")},
        Observation{base + 50'000, 6, PointQuality::good, std::numeric_limits<double>::infinity()}};
    const auto mixed = summarize_minute(binding, base, 15'000, matrix);
    expect(mixed && mixed->good_samples == 1 && mixed->covered_ms == 10'000 &&
        mixed->minimum == 10 && mixed->maximum == 10 && mixed->mean == 10 && mixed->last == 10,
        "bad/stale/uncertain/non-finite never reach the aggregate");

    const std::array all_bad{Observation{base, 1, PointQuality::stale, 5.0},
        Observation{base + 20'000, 2, PointQuality::communication_error, std::nullopt},
        Observation{base + 40'000, 3, PointQuality::unknown, 0.0}};
    const auto unknown = summarize_minute(binding, base + minute_ms, minute_ms, std::array{
        Observation{base + minute_ms, 1, PointQuality::stale, 5.0},
        Observation{base + minute_ms + 20'000, 2, PointQuality::communication_error, std::nullopt},
        Observation{base + minute_ms + 40'000, 3, PointQuality::unknown, 0.0}});
    (void)all_bad;
    expect(unknown && unknown->covered_ms == 0 && unknown->good_samples == 0 && !unknown->minimum &&
        !unknown->maximum && !unknown->last && !unknown->mean, "all-bad window is null, not zero");

    const auto counter_binding = segment(PointId::total_energy_generated);
    const std::array counter_reset{Observation{base, 1, PointQuality::good, 100.0},
        Observation{base + 30'000, 2, PointQuality::good, 3.0},
        Observation{base + minute_ms, 3, PointQuality::good, 50.0}};
    const auto reset = summarize_minute(counter_binding, base, 30'000, counter_reset);
    expect(reset && reset->discontinuity && !reset->delta, "counter reset is a discontinuity without delta");
    const std::array counter_ok{Observation{base + minute_ms, 1, PointQuality::good, 100.0},
        Observation{base + 2 * minute_ms, 2, PointQuality::good, 112.0}};
    const auto delta = summarize_minute(counter_binding, base + minute_ms, minute_ms, counter_ok);
    expect(delta && !delta->discontinuity && delta->delta == 12, "complete counter delta");

    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    auto writer = open(path, OpenMode::create_new);
    const std::array batch{*mixed, *unknown, *reset, *delta};
    const std::array gaps{
        Gap{binding.series, base - minute_ms, base, GapReason::source_missing, 3},
        Gap{std::nullopt, base - 2 * minute_ms, base - minute_ms, GapReason::utc_untrusted, 0},
        Gap{counter_binding.series, base, base + minute_ms, GapReason::late_samples, 12},
        Gap{std::nullopt, base + minute_ms, base + 2 * minute_ms, GapReason::restart, 1}};
    expect(writer->append(batch, gaps) == Error::none, "rows and gaps commit together");
    expect(writer->append(batch, gaps) == Error::none, "repeat is idempotent");
    const auto [stats, stats_error] = writer->stats();
    expect(stats_error == Error::none && stats.minute_rows == 4 && stats.gap_rows == 4,
        "no duplicate rows after idempotent repeat");

    const auto page = writer->read(binding.series, base, base + 3 * minute_ms, 8);
    expect(page.error == Error::none && page.rows.size() == 2, "gauge series read-back");
    expect(page.rows[0].mean == 10 && page.rows[0].good_samples == 1, "stored mean");
    expect(!page.rows[1].mean && !page.rows[1].minimum && !page.rows[1].last && page.rows[1].covered_ms == 0,
        "stored unknown window stays null");
    const auto counter_page = writer->read(counter_binding.series, base, base + 3 * minute_ms, 8);
    expect(counter_page.error == Error::none && counter_page.rows.size() == 2, "counter series read-back");
    expect(counter_page.rows[0].discontinuity && !counter_page.rows[0].delta, "stored discontinuity has no delta");
    expect(!counter_page.rows[1].discontinuity && counter_page.rows[1].delta == 12, "stored counter delta");
    expect(raw_scalar(path, "SELECT count(*) FROM aggregate_1m WHERE discontinuity=1 AND delta IS NULL") == 1,
        "discontinuity stored without delta");
    expect(raw_scalar(path, "SELECT count(*) FROM history_gaps WHERE series_id IS NULL") == 2, "global gaps");
    expect(raw_scalar(path, "SELECT lost_samples FROM history_gaps WHERE reason=4 "
        "AND series_id IS NOT NULL") == 12, "gap lost_samples");
    expect(raw_scalar(path, "SELECT count(DISTINCT reason) FROM history_gaps") == 4, "gap reasons");

    const std::array conflicting{Gap{binding.series, base - minute_ms, base, GapReason::source_missing, 9}};
    expect(writer->append({}, conflicting) == Error::conflict, "gap with different lost_samples conflicts");
    const std::array bad_gaps{Gap{binding.series, base, base, GapReason::restart, 0},
        Gap{binding.series, base, base + 1, static_cast<GapReason>(0), 0},
        Gap{binding.series, base, base + 1, static_cast<GapReason>(99), 0},
        Gap{binding.series, 0, base, GapReason::restart, 0}};
    for (const auto& gap : bad_gaps) {
        expect(writer->append({}, std::span{&gap, 1}) == Error::invalid, "invalid gap rejected");
    }
    auto bad_gauge = gauge(binding, base + 5 * minute_ms, 1.0);
    bad_gauge.minimum = 5;  // minimum above last violates the aggregate invariant
    expect(writer->append(std::array{bad_gauge}) == Error::invalid, "inconsistent aggregate rejected");
    auto nan_gauge = gauge(binding, base + 5 * minute_ms, 1.0);
    nan_gauge.mean = std::nan("");
    expect(writer->append(std::array{nan_gauge}) == Error::invalid, "NaN aggregate rejected");
}

// ---- 2. retention_age_pruning ----
void retention_age_pruning(const fs::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    auto writer = open(path, OpenMode::create_new);
    constexpr std::uint32_t devices = 5;
    constexpr std::int64_t windows_per_day = 6;
    std::vector<Series> all_series;
    for (std::uint32_t id = 1; id <= devices; ++id) { all_series.push_back(segment(PointId::active_power_total, id).series); }
    // Days 0..9 are the history, day 10 starts exactly at "now" and models data that is not old yet.
    for (std::int64_t day = 0; day <= 10; ++day) {
        std::vector<Minute> rows;
        for (std::int64_t w = 0; w < windows_per_day; ++w) {
            for (std::uint32_t id = 1; id <= devices; ++id) {
                rows.push_back(gauge(segment(PointId::active_power_total, id), base + day * day_ms + w * minute_ms,
                    static_cast<double>(day * 100 + w)));
            }
        }
        const std::array gaps{Gap{all_series[0], base + day * day_ms + minute_ms, base + day * day_ms + 2 * minute_ms,
            GapReason::source_missing, 1}};
        expect(writer->append(rows, gaps) == Error::none, "load day");
    }
    const auto now = base + 10 * day_ms;
    const auto [before, before_error] = writer->stats();
    expect(before_error == Error::none && before.minute_rows == 11 * windows_per_day * devices &&
        before.gap_rows == 11 && before.oldest_minute_utc_ms == base, "loaded 11 days");

    // Invalid policies never touch the store.
    const std::array bad_policies{RetentionPolicy{0}, RetentionPolicy{-1}, RetentionPolicy{7 * day_ms, 0},
        RetentionPolicy{7 * day_ms, max_batch_rows + 1}, RetentionPolicy{7 * day_ms, 16, 0},
        RetentionPolicy{7 * day_ms, 16, 4, minute_ms - 1}};
    const std::array probe{gauge(segment(), base + 11 * day_ms, 1.0)};
    for (const auto& bad : bad_policies) {
        expect(enforce_age_retention(*writer, now, bad).error == Error::invalid, "invalid policy");
        expect(append_with_retention(*writer, probe, {}, now, bad).error == Error::invalid, "invalid policy on append");
    }
    expect(enforce_age_retention(*writer, 0).error == Error::invalid, "invalid now");
    const auto [untouched, untouched_error] = writer->stats();
    expect(untouched_error == Error::none && untouched.minute_rows == before.minute_rows &&
        untouched.gap_rows == before.gap_rows, "invalid policy leaves rows intact");

    // Bounded work per call: at most 2 batches of 16 rows.
    const RetentionPolicy bounded{7 * day_ms, 16, 2, 60 * minute_ms};
    const std::size_t expected_old = 3 * windows_per_day * devices + 3;  // days 0..2 minutes plus their gaps
    std::size_t total = 0;
    int calls = 0;
    for (; calls < 64; ++calls) {
        const auto outcome = enforce_age_retention(*writer, now, bounded);
        expect(outcome.error == Error::none, "bounded retention");
        expect(outcome.pruned_by_age <= 32, "per-call work bound");
        expect(outcome.pruned_by_quota == 0 && !outcome.recovered_from_full, "age pass is not a quota pass");
        total += outcome.pruned_by_age;
        if (outcome.pruned_by_age == 0) { break; }
        expect(outcome.checkpoint_ran, "WAL is truncated after pruning");
    }
    expect(calls > 1 && calls < 64, "retention needs several bounded calls");
    expect(total == expected_old, "exactly the rows older than 7 days were removed");

    const auto [after, after_error] = writer->stats();
    expect(after_error == Error::none && after.minute_rows == 8 * windows_per_day * devices && after.gap_rows == 8,
        "stats match the rows that remain");
    expect(after.oldest_minute_utc_ms == base + 3 * day_ms && after.newest_minute_utc_ms == base + 10 * day_ms +
        (windows_per_day - 1) * minute_ms, "oldest/newest bounds");
    for (std::int64_t day = 0; day <= 10; ++day) {
        const auto rows = count_rows(*writer, all_series[0], base + day * day_ms, base + (day + 1) * day_ms);
        expect(rows == (day < 3 ? 0U : static_cast<std::size_t>(windows_per_day)), "per-day retention result");
    }
    const auto boundary = writer->read(all_series[1], base + 3 * day_ms, base + 3 * day_ms + minute_ms, 4);
    expect(boundary.rows.size() == 1 && boundary.rows[0].last == 300, "window exactly at the cutoff is kept");
    expect(writer->append(std::array{gauge(segment(), base + day_ms, 1.0)}) == Error::conflict,
        "expired window cannot come back");
    expect(enforce_age_retention(*writer, now, bounded).pruned_by_age == 0, "retention is idempotent");
    expect(enforce_age_retention(*writer, now - 5 * day_ms, bounded).pruned_by_age == 0 &&
        count_rows(*writer, all_series[0], base + 3 * day_ms, base + 11 * day_ms) == 8 * windows_per_day,
        "moving the clock backwards never deletes newer data");
    expect(quick_check(path) == "ok", "quick_check after retention");
}

// ---- 3. quota_full_and_recovery ----
struct FillResult { std::int64_t next_window{}; std::size_t rows{}; };

FillResult fill_until_full(HistoryStore& store, std::int64_t first_window) {
    constexpr std::uint32_t devices = 10;
    std::int64_t window = first_window;
    std::size_t rows = 0;
    for (int guard = 0; guard < 20'000; ++guard, ++window) {
        std::vector<Minute> batch;
        for (std::uint32_t id = 1; id <= devices; ++id) {
            batch.push_back(gauge(segment(PointId::active_power_total, id), base + window * minute_ms,
                static_cast<double>(window)));
        }
        const auto error = store.append(batch);
        if (error == Error::full) { return {window, rows}; }
        expect(error == Error::none, "fill append");
        rows += batch.size();
    }
    throw std::runtime_error("quota was never reached");
}

void quota_full_and_recovery(const fs::path& parent) {
    Scratch scratch(parent);
    const auto config = scratch.path / "config.json";
    spit(config, std::string(4096, 'c') + "{\"site\":\"op01\"}");
    const auto config_sha = sha256_file(config);
    const auto path = scratch.path / "history.db";
    const Limits tight{64, 64 * 1024};
    auto writer = open(path, OpenMode::create_new, tight);

    auto filled = fill_until_full(*writer, 0);
    expect(filled.rows > 0 && filled.next_window > 1, "quota reached after real data");
    expect(count_rows(*writer, segment().series, base + filled.next_window * minute_ms,
        base + (filled.next_window + 1) * minute_ms) == 0, "failed batch left no partial row");
    expect(quick_check(path) == "ok", "quick_check at full");
    expect(sha256_file(config) == config_sha, "config untouched while history fills");
    // History being full must not stop the configuration file from being replaced.
    spit(scratch.path / "config.json.tmp", std::string(4096, 'd') + "{\"site\":\"op01-v2\"}");
    fs::rename(scratch.path / "config.json.tmp", config);
    const auto new_config_sha = sha256_file(config);
    expect(new_config_sha != config_sha, "configuration is still writable while history is full");

    for (int cycle = 0; cycle < 5; ++cycle) {
        const auto [full_stats, full_error] = writer->stats();
        expect(full_error == Error::none && full_stats.page_count >= 60 && full_stats.page_count <= 64,
            "page quota is enforced");
        std::vector<Minute> fresh;
        for (std::uint32_t id = 1; id <= 10; ++id) {
            fresh.push_back(gauge(segment(PointId::active_power_total, id), base + filled.next_window * minute_ms,
                1000.0 + static_cast<double>(cycle * 100) + static_cast<double>(id)));
        }
        const RetentionPolicy policy{7 * day_ms, 64, 16, 10 * minute_ms};
        const auto now = base + filled.next_window * minute_ms;
        const auto outcome = append_with_retention(*writer, fresh, {}, now, policy);
        expect(outcome.error == Error::none && outcome.recovered_from_full && outcome.pruned_by_quota > 0,
            "recovered from full by pruning the oldest data");
        expect(outcome.checkpoint_ran && outcome.pruned_by_age == 0, "outcome bookkeeping");
        for (std::uint32_t id = 1; id <= 10; ++id) {
            const auto page = writer->read(fresh[id - 1].segment.series, base + filled.next_window * minute_ms,
                base + (filled.next_window + 1) * minute_ms, 2);
            expect(page.error == Error::none && page.rows.size() == 1 &&
                page.rows[0].last == 1000.0 + static_cast<double>(cycle * 100) + static_cast<double>(id), "new data exact");
        }
        const auto [after, after_error] = writer->stats();
        expect(after_error == Error::none && after.newest_minute_utc_ms == base + filled.next_window * minute_ms,
            "newest stored window is the batch just written");
        expect(quick_check(path) == "ok", "quick_check after recovery");
        expect(sha256_file(config) == new_config_sha, "config file untouched by recovery");
        // Refill to the quota so the next cycle starts from a full store again.
        filled = fill_until_full(*writer, filled.next_window + 1);
    }

    const std::array probe{gauge(segment(), base, 1.0)};
    expect(append_with_retention(*writer, probe, {}, base + minute_ms, RetentionPolicy{0}).error == Error::invalid,
        "invalid policy on a full store");

    // The batch can never fit: tiny quota, batch of unique series, old data exists to prune.
    const auto tiny_path = scratch.path / "tiny.db";
    {
        auto tiny = open(tiny_path, OpenMode::create_new, Limits{16, 64 * 1024});
        std::vector<Minute> seed;
        for (std::int64_t w = 0; w < 6; ++w) {
            seed.push_back(gauge(segment(PointId::active_power_total, 1), base + w * minute_ms, 7.0 + static_cast<double>(w)));
        }
        expect(tiny->append(seed) == Error::none, "tiny seed");
        std::vector<Minute> huge;
        for (std::uint32_t id = 2; id <= max_batch_rows + 1; ++id) {
            huge.push_back(gauge(segment(PointId::active_power_total, id), base + 10 * minute_ms, 1.0));
        }
        const RetentionPolicy small_step{7 * day_ms, 16, 4, minute_ms};
        const auto outcome = append_with_retention(*tiny, huge, {}, base + 10 * minute_ms, small_step);
        expect(outcome.error == Error::full && !outcome.recovered_from_full, "impossible batch returns full");
        expect(outcome.pruned_by_quota > 0, "old data was retired while trying");
        expect(quick_check(tiny_path) == "ok", "quick_check after impossible recovery");
        expect(tiny->read(huge.front().segment.series, base, base + 20 * minute_ms, 1).rows.empty(), "no partial batch");
        const auto newest = tiny->read(segment().series, base, base + 20 * minute_ms, 8);
        expect(newest.error == Error::none && !newest.rows.empty() && newest.rows.back().last == 12.0,
            "the newest stored window survives a failed recovery");
        expect(tiny->append(std::array{gauge(segment(PointId::active_power_total, 1), base + 11 * minute_ms, 5.0)}) ==
            Error::none, "store stays usable after the failure");
    }
    const auto no_room = scratch.path / "empty-tiny.db";
    {
        auto tiny = open(no_room, OpenMode::create_new, Limits{16, 64 * 1024});
        std::vector<Minute> huge;
        for (std::uint32_t id = 1; id <= max_batch_rows; ++id) {
            huge.push_back(gauge(segment(PointId::active_power_total, id), base, 1.0));
        }
        const auto outcome = append_with_retention(*tiny, huge, {}, base + minute_ms);
        expect(outcome.error == Error::full && outcome.pruned_by_quota == 0, "empty store has nothing to prune");
        expect(quick_check(no_room) == "ok", "quick_check on empty tiny store");
    }
    expect(sha256_file(config) == new_config_sha, "config file untouched at the end");
}

// ---- 4. reboot_wal_and_concurrent_readers ----
void reboot_wal(const fs::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    constexpr std::int64_t batches = 24;
    constexpr std::uint32_t devices = 20;
    { auto created = open(path, OpenMode::create_new); }
    const auto child = fork();
    expect(child >= 0, "fork");
    if (child == 0) {
        // Simulated power loss: commit batches and leave without closing, checkpointing or flushing.
        try {
            auto writer = open(path, OpenMode::read_write);
            for (std::int64_t b = 0; b < batches; ++b) {
                std::vector<Minute> rows;
                for (std::uint32_t id = 1; id <= devices; ++id) {
                    rows.push_back(gauge(segment(PointId::active_power_total, id), base + b * minute_ms,
                        static_cast<double>(b) + static_cast<double>(id) / 100.0));
                }
                if (writer->append(rows) != Error::none) { _exit(3); }
            }
            const auto stats = writer->stats();
            if (stats.second != Error::none || stats.first.wal_bytes == 0) { _exit(4); }
            _exit(0);  // inside the scope: the writer destructor must not run (that would be a clean close)
        } catch (...) {
            _exit(5);
        }
    }
    int status{};
    expect(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "crash writer child");
    {
        std::error_code wal_error;
        const auto wal_size = fs::file_size(path.string() + "-wal", wal_error);
        expect(!wal_error && wal_size > 0, "unclean exit left committed data in the WAL: " + wal_error.message());
    }

    {
        auto writer = open(path, OpenMode::read_write);
        expect(writer->committed_through().first == base + batches * minute_ms, "committed_through after reboot");
        const auto [stats, error] = writer->stats();
        expect(error == Error::none && stats.minute_rows == static_cast<std::uint64_t>(batches) * devices,
            "all committed rows survive an unclean exit");
        for (std::uint32_t id = 1; id <= devices; ++id) {
            const auto page = writer->read(segment(PointId::active_power_total, id).series, base,
                base + batches * minute_ms, 512);
            expect(page.error == Error::none && page.rows.size() == static_cast<std::size_t>(batches), "rows per series");
            for (std::size_t i = 0; i < page.rows.size(); ++i) {
                expect(page.rows[i].last == static_cast<double>(i) + static_cast<double>(id) / 100.0, "value after reboot");
            }
        }
        expect(quick_check(path) == "ok", "quick_check after WAL recovery");
        expect(writer->append(std::array{gauge(segment(), base + batches * minute_ms, 99.0)}) == Error::none,
            "writer continues after reopen");
        expect(writer->committed_through().first == base + (batches + 1) * minute_ms, "watermark advances after reopen");
    }
    {
        // Second restart, this time after a clean close.
        auto again = open(path, OpenMode::read_only);
        expect(again->committed_through().first == base + (batches + 1) * minute_ms, "clean reopen watermark");
        expect(again->stats().first.minute_rows == static_cast<std::uint64_t>(batches) * devices + 1, "clean reopen rows");
    }
}

// SQLite keeps its WAL index in shared memory and reads it lock-free by design (walIndexTryHdr against
// walIndexWriteHdr, ordered by its own memory barriers). ThreadSanitizer cannot model that protocol and
// reports it as a data race inside sqlite3.c even though no first-party code is involved. The project
// forbids suppressions, so under TSan the same-process threads take turns (the verification there is for
// first-party state); real overlap is covered by the forked reader process below and by all other
// variants, where the threads run unserialised.
#if defined(__SANITIZE_THREAD__)
constexpr bool serialize_sqlite_access = true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
constexpr bool serialize_sqlite_access = true;
#else
constexpr bool serialize_sqlite_access = false;
#endif
#else
constexpr bool serialize_sqlite_access = false;
#endif

struct Turn {
    explicit Turn(std::mutex& gate) { if (serialize_sqlite_access) { lock = std::unique_lock{gate}; } }
    std::unique_lock<std::mutex> lock;
};

// A separate reader process reads while this process writes and prunes. The processes share only the
// database files, exactly like Manager readers next to the writer, and TSan does not span the boundary.
void process_reader(const fs::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    const auto stop_file = scratch.path / "stop";
    auto writer = open(path, OpenMode::create_new);
    expect(writer->append(std::array{gauge(segment(), base, 0.0)}) == Error::none, "process reader seed");
    const auto child = fork();
    expect(child >= 0, "fork reader");
    if (child == 0) {
        try {
            auto reader = open(path, OpenMode::read_only);
            std::uint64_t reads = 0;
            while (!fs::exists(stop_file)) {
                const auto page = reader->read(segment().series, base, base + 400 * minute_ms, 64);
                if (page.error != Error::none && page.error != Error::busy) { _exit(10); }
                for (const auto& row : page.rows) {
                    if (row.last != static_cast<double>((row.start_utc_ms - base) / minute_ms)) { _exit(11); }
                }
                const auto [stats, error] = reader->stats();
                if (error != Error::none && error != Error::busy) { _exit(12); }
                (void)stats;
                ++reads;
            }
            _exit(reads > 0 ? 0 : 13);
        } catch (...) {
            _exit(14);
        }
    }
    const RetentionPolicy policy{60 * minute_ms, 64, 4, 60 * minute_ms};
    std::size_t pruned = 0;
    for (std::int64_t w = 1; w < 300; ++w) {
        std::vector<Minute> rows;
        for (std::uint32_t id = 1; id <= 4; ++id) {
            rows.push_back(gauge(segment(PointId::active_power_total, id), base + w * minute_ms, static_cast<double>(w)));
        }
        const auto outcome = append_with_retention(*writer, rows, {}, base + w * minute_ms, policy);
        expect(outcome.error == Error::none || outcome.error == Error::busy, "writer under reader process");
        if (w % 10 == 0) {
            const auto aged = enforce_age_retention(*writer, base + w * minute_ms, policy);
            expect(aged.error == Error::none || aged.error == Error::busy, "retention under reader process");
            pruned += aged.pruned_by_age;
        }
    }
    spit(stop_file, "stop");
    int status{};
    expect(waitpid(child, &status, 0) == child && WIFEXITED(status), "reader process finished");
    expect(WEXITSTATUS(status) == 0, "reader process saw only consistent pages: exit " + std::to_string(WEXITSTATUS(status)));
    expect(pruned > 0, "retention ran while the reader process was active");
    expect(quick_check(path) == "ok", "quick_check after process reader");
}

void concurrent_readers(const fs::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    auto writer = open(path, OpenMode::create_new);
    expect(writer->append(std::array{gauge(segment(), base, 1.0)}) == Error::none, "seed");
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0}, busy{0}, bad{0};
    std::mutex failure_mutex;
    std::mutex gate;
    std::string failure;
    const auto reader_main = [&] {
        try {
            std::unique_ptr<HistoryStore> reader;
            for (int attempt = 0; attempt < 50 && !reader; ++attempt) {
                const Turn turn(gate);
                auto [db, error] = HistoryStore::open(path, site, OpenMode::read_only);
                if (db) { reader = std::move(db); }
                else if (error != Error::busy) { throw std::runtime_error("reader open"); }
                else { std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
            }
            expect(reader != nullptr, "reader opened");
            while (!stop.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));  // let the writer take its turn
                const Turn turn(gate);
                const auto page = reader->read(segment().series, base, base + 400 * minute_ms, 64);
                if (page.error == Error::busy) { busy.fetch_add(1); }
                else if (page.error != Error::none) { bad.fetch_add(1); }
                else {
                    for (std::size_t i = 1; i < page.rows.size(); ++i) {
                        if (page.rows[i - 1].start_utc_ms >= page.rows[i].start_utc_ms) { bad.fetch_add(1); }
                    }
                }
                const auto [stats, stats_error] = reader->stats();
                if (stats_error == Error::busy) { busy.fetch_add(1); }
                else if (stats_error != Error::none || stats.page_size != 4096 ||
                    stats.total_bytes != stats.db_bytes + stats.wal_bytes + stats.shm_bytes) { bad.fetch_add(1); }
                reads.fetch_add(1);
            }
        } catch (const std::exception& error) {
            const std::lock_guard lock(failure_mutex);
            failure = error.what();
            bad.fetch_add(1);
        }
    };
    std::thread first(reader_main), second(reader_main);
    std::size_t pruned = 0;
    std::string writer_failure;
    try {
        const RetentionPolicy policy{60 * minute_ms, 64, 4, 60 * minute_ms};
        for (std::int64_t w = 1; w < 300; ++w) {
            std::vector<Minute> rows;
            for (std::uint32_t id = 1; id <= 4; ++id) {
                rows.push_back(gauge(segment(PointId::active_power_total, id), base + w * minute_ms, static_cast<double>(w)));
            }
            const auto now = base + w * minute_ms;
            const Turn turn(gate);
            const auto outcome = append_with_retention(*writer, rows, {}, now, policy);
            expect(outcome.error == Error::none || outcome.error == Error::busy, "writer append under readers");
            if (w % 10 == 0) {
                const auto aged = enforce_age_retention(*writer, now, policy);
                expect(aged.error == Error::none || aged.error == Error::busy, "writer retention under readers");
                pruned += aged.pruned_by_age;
            }
        }
    } catch (const std::exception& error) {
        writer_failure = error.what();
    }
    stop.store(true, std::memory_order_release);
    first.join();
    second.join();
    expect(writer_failure.empty(), writer_failure);
    expect(failure.empty(), failure);
    expect(bad.load() == 0, "readers saw only consistent pages (none/busy)");
    expect(reads.load() > 0, "readers made progress");
    expect(pruned > 0, "retention ran concurrently with readers");
    expect(quick_check(path) == "ok", "quick_check after concurrent run");
    std::cout << "concurrent_reads=" << reads.load() << " busy_retries=" << busy.load() << " pruned_rows=" << pruned << '\n';
}

void reboot_wal_and_concurrent_readers(const fs::path& parent) {
    reboot_wal(parent);  // forks: must run before any thread exists
    process_reader(parent);
    concurrent_readers(parent);
}

// ---- 5. foreign_and_corrupt_fail_closed ----
void overwrite(const fs::path& path, std::uint64_t offset, const std::string& bytes) {
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    expect(file.good(), "overwrite open");
    file.seekp(static_cast<std::streamoff>(offset));
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    expect(file.good(), "overwrite write");
}

void create_clean_store(const fs::path& path) {
    auto writer = open(path, OpenMode::create_new);
    std::vector<Minute> rows;
    for (std::int64_t w = 0; w < 40; ++w) {
        for (std::uint32_t id = 1; id <= 5; ++id) {
            rows.push_back(gauge(segment(PointId::active_power_total, id), base + w * minute_ms, static_cast<double>(w)));
        }
    }
    for (std::size_t offset = 0; offset < rows.size(); offset += 100) {
        expect(writer->append(std::span{rows}.subspan(offset, std::min<std::size_t>(100, rows.size() - offset))) == Error::none,
            "clean store rows");
    }
    expect(writer->checkpoint() == Error::none, "checkpoint before close");
}

void foreign_and_corrupt_fail_closed(const fs::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    create_clean_store(path);
    expect(HistoryStore::open(path, "other-site", OpenMode::read_write).second == Error::foreign_store, "wrong store id");
    expect(HistoryStore::open(path, "other-site", OpenMode::read_only).second == Error::foreign_store, "wrong store id (reader)");
    expect(HistoryStore::open(path, site, OpenMode::create_new).second == Error::conflict, "create_new never overwrites");
    expect(HistoryStore::open("relative.db", site, OpenMode::create_new).second == Error::invalid, "relative path rejected");
    expect(HistoryStore::open(scratch.path / "missing.db", site, OpenMode::read_write).second == Error::io, "missing store");

    // A database from someone else: wrong application_id and wrong schema version.
    const auto alien = scratch.path / "alien.db";
    {
        sqlite3* raw{};
        expect(sqlite3_open(alien.c_str(), &raw) == SQLITE_OK, "alien create");
        expect(sqlite3_exec(raw, "CREATE TABLE t(x); PRAGMA application_id=1234", nullptr, nullptr, nullptr) == SQLITE_OK, "alien ddl");
        sqlite3_close(raw);
    }
    const auto alien_sha = sha256_file(alien);
    expect(HistoryStore::open(alien, site, OpenMode::read_write).second == Error::foreign_store, "alien app id");
    expect(sha256_file(alien) == alien_sha, "foreign database not modified");
    const auto future = scratch.path / "future.db";
    {
        sqlite3* raw{};
        expect(sqlite3_open(future.c_str(), &raw) == SQLITE_OK, "future create");
        expect(sqlite3_exec(raw, "CREATE TABLE t(x); PRAGMA application_id=1396787249; PRAGMA user_version=2",
            nullptr, nullptr, nullptr) == SQLITE_OK, "future ddl");
        sqlite3_close(raw);
    }
    expect(HistoryStore::open(future, site, OpenMode::read_write).second == Error::foreign_store, "newer schema version");

    // Not a database at all: fail closed, never reformat.
    const auto text = scratch.path / "notes.db";
    spit(text, std::string("this is not a sqlite database ") + std::string(8192, 'x'));
    const auto text_sha = sha256_file(text);
    expect(HistoryStore::open(text, site, OpenMode::read_write).second == Error::damaged, "plain text file is damaged");
    expect(sha256_file(text) == text_sha, "text file not reformatted");

    // Header damage.
    const auto header = scratch.path / "header.db";
    fs::copy_file(path, header);
    overwrite(header, 0, "NOT A SQLITE HEAD");
    const auto header_sha = sha256_file(header);
    expect(HistoryStore::open(header, site, OpenMode::read_write).second == Error::damaged, "header damage (writer)");
    expect(HistoryStore::open(header, site, OpenMode::read_only).second == Error::damaged, "header damage (reader)");
    expect(sha256_file(header) == header_sha, "damaged header not repaired");

    // Metadata page damage: whole body overwritten.
    const auto body = scratch.path / "body.db";
    fs::copy_file(path, body);
    overwrite(body, 4096, std::string(fs::file_size(body) - 4096, '\xff'));
    const auto body_sha = sha256_file(body);
    expect(HistoryStore::open(body, site, OpenMode::read_write).second == Error::damaged, "body damage");
    expect(sha256_file(body) == body_sha, "damaged body not repaired");

    // Aggregate table root damaged: open succeeds, data access fails closed.
    const auto leaf = scratch.path / "leaf.db";
    fs::copy_file(path, leaf);
    const auto root = raw_scalar(leaf, "SELECT rootpage FROM sqlite_schema WHERE name='aggregate_1m'");
    expect(root >= 2, "aggregate root page");
    overwrite(leaf, static_cast<std::uint64_t>(root - 1) * 4096, std::string(64, '\xff'));
    const auto leaf_sha = sha256_file(leaf);
    {
        auto [reader, open_error] = HistoryStore::open(leaf, site, OpenMode::read_only);
        expect(open_error == Error::none && reader, "metadata still readable");
        const auto page = reader->read(segment().series, base, base + 40 * minute_ms, 64);
        expect(page.error == Error::damaged && page.rows.empty(), "damaged aggregate page fails closed");
        auto [writer, writer_error] = HistoryStore::open(leaf, site, OpenMode::read_write);
        expect(writer_error == Error::none && writer, "writer opens (metadata intact)");
        const std::array row{gauge(segment(), base + 100 * minute_ms, 1.0)};
        expect(writer->append(row) != Error::none, "append into damaged table refused");
        expect(append_with_retention(*writer, row, {}, base + 100 * minute_ms).error != Error::none,
            "retention append into damaged table refused");
    }
    expect(sha256_file(leaf) == leaf_sha, "damaged table not repaired");

    // The clean copy is still fully usable: nothing above touched it.
    auto healthy = open(path, OpenMode::read_write);
    expect(healthy->stats().first.minute_rows == 200, "healthy store untouched");
    expect(healthy->checkpoint() == Error::none, "checkpoint on a writer");
    auto reader = open(path, OpenMode::read_only);
    expect(reader->checkpoint() == Error::invalid, "reader cannot checkpoint");
}

// ---- 6. storage_benchmark ----
std::string number(double value, int digits = 2) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(digits) << value;
    return out.str();
}

void storage_benchmark(const fs::path& parent, std::int64_t scale) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    // 10,000 devices x 3 points = 30,000 series, one aggregate row per series and minute.
    constexpr std::uint32_t devices = 10'000;
    const std::array points{PointId::active_power_total, PointId::internal_temperature, PointId::total_energy_generated};
    const std::int64_t windows = 3 * scale;
    auto writer = open(path, OpenMode::create_new, Limits{1'000'000, 8 * 1024 * 1024});
    const auto value_of = [](std::uint32_t id, std::size_t point, std::int64_t window) {
        return static_cast<double>(id) * 10.0 + static_cast<double>(point) + static_cast<double>(window) / 8.0;
    };
    const auto make_row = [&](std::uint32_t id, std::size_t point, std::int64_t window) {
        const auto start = base + window * minute_ms;
        const auto binding = segment(points[point], id);
        const auto value = value_of(id, point, window);
        if (point == 2) {
            const std::array counter{Observation{start, 1, PointQuality::good, value},
                Observation{start + minute_ms, 2, PointQuality::good, value + 5.0}};
            const auto row = summarize_minute(binding, start, minute_ms, counter);
            expect(row && row->delta == 5.0, "benchmark counter row");
            return *row;
        }
        return gauge(binding, start, value);
    };
    std::int64_t write_ns = 0;
    std::uint64_t rows = 0;
    std::uint64_t db_after_first_window = 0;
    std::uint64_t rows_first_window = 0;
    std::vector<Minute> batch;
    batch.reserve(max_batch_rows);
    const auto flush = [&] {
        if (batch.empty()) { return; }
        const auto started = Clock::now();
        expect(writer->append(batch) == Error::none, "benchmark append");
        write_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
        rows += batch.size();
        batch.clear();
    };
    for (std::int64_t window = 0; window < windows; ++window) {
        for (std::uint32_t id = 1; id <= devices; ++id) {
            for (std::size_t point = 0; point < points.size(); ++point) {
                batch.push_back(make_row(id, point, window));
                if (batch.size() == max_batch_rows) { flush(); }
            }
        }
        flush();
        if (window == 0) {
            expect(writer->checkpoint() == Error::none, "checkpoint after first window");
            db_after_first_window = writer->stats().first.db_bytes;
            rows_first_window = rows;
        }
    }
    const auto [pre, pre_error] = writer->stats();
    expect(pre_error == Error::none && pre.minute_rows == rows, "stats match rows written");
    expect(writer->checkpoint() == Error::none, "final checkpoint");
    const auto [post, post_error] = writer->stats();
    expect(post_error == Error::none && post.wal_bytes == 0 && post.db_bytes > 0, "WAL truncated");

    const double elapsed_ms = static_cast<double>(write_ns) / 1e6;
    const double throughput = static_cast<double>(rows) / (elapsed_ms / 1000.0);
    const double bytes_per_row = static_cast<double>(pre.total_bytes) / static_cast<double>(rows);
    const double marginal = windows > 1 ?
        static_cast<double>(post.db_bytes - db_after_first_window) / static_cast<double>(rows - rows_first_window) :
        static_cast<double>(post.db_bytes) / static_cast<double>(rows);
    constexpr double series = 30'000.0;
    const double mb_day = marginal * series * 1440.0 / 1e6;
    const double mb_7d = mb_day * 7.0;
    constexpr double raw_mb_day = 6220.0;  // 300 devices x 100 points x 1 sample/10 s, plan section 8.2
    const double days_in_4gib = 4096.0 * 1024.0 * 1024.0 / (marginal * series * 1440.0);
    expect(bytes_per_row > 0 && marginal > 0 && throughput > 0, "benchmark numbers are positive");
    expect(quick_check(path) == "ok", "quick_check after benchmark");

    // Random read-back must reproduce the written values exactly.
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < 300; ++i) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        const auto id = static_cast<std::uint32_t>((state >> 33) % devices) + 1;
        const auto point = static_cast<std::size_t>((state >> 20) % points.size());
        const auto window = static_cast<std::int64_t>((state >> 8) % static_cast<std::uint64_t>(windows));
        const auto expected = make_row(id, point, window);
        const auto start = base + window * minute_ms;
        const auto page = writer->read(expected.segment.series, start, start + minute_ms, 2);
        expect(page.error == Error::none && page.rows.size() == 1, "sample read-back present");
        const auto& got = page.rows[0];
        expect(got.last == expected.last && got.mean == expected.mean && got.delta == expected.delta &&
            got.minimum == expected.minimum && got.maximum == expected.maximum &&
            got.covered_ms == expected.covered_ms, "sample read-back exact");
    }
    std::cout << "series=" << devices * points.size() << " windows=" << windows << " scale=" << scale << '\n'
              << "rows_written=" << rows << '\n'
              << "elapsed_ms=" << number(elapsed_ms) << '\n'
              << "throughput_rows_per_sec=" << number(throughput, 0) << '\n'
              << "db_bytes=" << pre.db_bytes << '\n'
              << "wal_bytes=" << pre.wal_bytes << '\n'
              << "shm_bytes=" << pre.shm_bytes << '\n'
              << "total_bytes=" << pre.total_bytes << '\n'
              << "db_bytes_after_checkpoint=" << post.db_bytes << '\n'
              << "bytes_per_minute_row=" << number(bytes_per_row) << '\n'
              << "marginal_bytes_per_minute_row=" << number(marginal) << '\n'
              << "estimated_mb_per_day_30k_series=" << number(mb_day, 1) << '\n'
              << "estimated_mb_7days_30k_series=" << number(mb_7d, 1) << '\n'
              << "compression_ratio_vs_raw_6_22gb_day=" << number(raw_mb_day / mb_day) << '\n'
              << "days_within_4gib_store_cap_30k_series=" << number(days_in_4gib) << '\n';
}

}  // namespace

int main(int argc, char** argv) try {
    expect(argc == 3 || argc == 5, "usage: op01_acceptance_test <case> <scratch> [--scale N]");
    const std::string_view name{argv[1]};
    const fs::path parent{argv[2]};
    std::int64_t scale = 1;
    if (argc == 5) {
        expect(std::string_view{argv[3]} == "--scale", "unknown option");
        scale = std::stoll(argv[4]);
        expect(scale >= 1 && scale <= 1000, "scale must be 1..1000");
    }
    if (name == "quality_and_gaps") { quality_and_gaps(parent); }
    else if (name == "retention_age_pruning") { retention_age_pruning(parent); }
    else if (name == "quota_full_and_recovery") { quota_full_and_recovery(parent); }
    else if (name == "reboot_wal_and_concurrent_readers") { reboot_wal_and_concurrent_readers(parent); }
    else if (name == "foreign_and_corrupt_fail_closed") { foreign_and_corrupt_fail_closed(parent); }
    else if (name == "storage_benchmark") { storage_benchmark(parent, scale); }
    else { throw std::runtime_error("unknown test case"); }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
