#include <sbk_edge/history/history_store.hpp>

#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace sbk::edge;
using namespace history;
using domain::PointId;
using domain::PointQuality;
using Clock = std::chrono::steady_clock;
constexpr std::int64_t base = 1'800'000'000'000;
constexpr auto site = "op01-fixture";

void expect(bool condition, std::string_view message) {
    if (!condition) { throw std::runtime_error(std::string{message}); }
}

struct Scratch {
    explicit Scratch(const std::filesystem::path& parent) {
        auto pattern = (parent / "op01-history-XXXXXX").string();
        const auto* name = mkdtemp(pattern.data());
        expect(name != nullptr, "mkdtemp");
        path = name;
    }
    ~Scratch() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    std::filesystem::path path;
};

Segment segment(PointId point = PointId::active_power_total, std::uint32_t device = 1) {
    domain::RuntimeEpoch epoch;
    epoch.bytes[0] = 1;
    return {{device, 1, {point, 0}, 1}, epoch, 3};
}

Minute gauge(Segment binding = segment(), std::int64_t start = base, double value = 12) {
    const std::array samples{Observation{start, 1, PointQuality::good, value}};
    const auto row = summarize_minute(binding, start, minute_ms, samples);
    expect(row.has_value(), "gauge fixture");
    return *row;
}

std::unique_ptr<HistoryStore> open(const std::filesystem::path& path, OpenMode mode, Limits limits = {}) {
    auto [db, error] = HistoryStore::open(path, site, mode, limits);
    if (!db) {
        throw std::runtime_error("open fixture: " + std::to_string(static_cast<int>(error)));
    }
    return db;
}

void aggregate() {
    const auto binding = segment();
    const auto now = Clock::now();
    const auto snapshot = domain::build_device_snapshot({1,
        {binding.epoch, binding.series.device, binding.config_revision, binding.series.identity_generation}, 20},
        now, now, {{binding.series.point, {PointQuality::good, 0.0, now}}}, 3);
    expect(static_cast<bool>(snapshot.snapshot), "domain snapshot");
    const auto good_zero = observe(*snapshot.snapshot, binding, now, std::chrono::seconds(10), base);
    expect(good_zero && good_zero->value == 0 && good_zero->source_sequence == 20, "valid measured zero");
    expect(!observe(*snapshot.snapshot, segment(PointId::active_power_total, 2), now, std::chrono::seconds(10), base),
        "reject stale identity binding");
    expect(!observe(*snapshot.snapshot, binding, now, std::chrono::seconds(10), 0), "reject unknown UTC");
    const auto stale = observe(*snapshot.snapshot, binding, now + std::chrono::seconds(11), std::chrono::seconds(10), base);
    expect(stale && stale->quality == PointQuality::stale && !stale->value, "stale point does not become zero");

    const std::array samples{*good_zero, Observation{base + 10'000, 21, PointQuality::good, 60.0},
        Observation{base + 40'000, 22, PointQuality::stale, 900.0}};
    const auto minute = summarize_minute(binding, base, 20'000, samples);
    expect(minute && minute->covered_ms == 30'000 && minute->good_samples == 2 &&
        minute->minimum == 0 && minute->maximum == 60 && minute->last == 60 && minute->mean == 40,
        "time-weighted gauge with stale gap");
    const auto empty = summarize_minute(binding, base, 20'000, std::span{samples}.last(1));
    expect(empty && empty->covered_ms == 0 && !empty->mean, "unknown gauge is null");
    const std::array duplicate{samples[0], samples[0]};
    expect(!summarize_minute(binding, base, minute_ms, duplicate), "duplicate observation rejected");
    const std::array held{Observation{base - 10'000, 19, PointQuality::good, -1}};
    const auto carried = summarize_minute(binding, base, 15'000, held);
    expect(carried && carried->covered_ms == 5'000 && carried->last == -1, "bounded carry from prior window");

    const auto counter = segment(PointId::total_energy_generated);
    std::array energy{Observation{base, 1, PointQuality::good, 100}, Observation{base + 30'000, 2, PointQuality::good, 132},
        Observation{base + minute_ms, 3, PointQuality::good, 160}};
    const auto complete = summarize_minute(counter, base, 30'000, energy);
    expect(complete && complete->delta == 60 && complete->covered_ms == minute_ms && !complete->discontinuity, "counter delta");
    const auto short_window = summarize_minute(counter, base, 30'000, std::span{energy}.first(2));
    expect(short_window && !short_window->delta && short_window->discontinuity, "missing boundary delta withheld");
    energy[1].value = 2;
    const auto reset = summarize_minute(counter, base, 30'000, energy);
    expect(reset && !reset->delta && reset->discontinuity, "counter reset delta withheld");
    energy[0].utc_ms -= 5'000;
    const auto crossing = summarize_minute(counter, base, 40'000, energy);
    expect(crossing && !crossing->delta && crossing->covered_ms == 30'000, "counter is not prorated across a minute");
}

void lifecycle(const std::filesystem::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    auto writer = open(path, OpenMode::create_new);
    auto reader = open(path, OpenMode::read_only);
    expect(HistoryStore::open(path, "wrong-id", OpenMode::read_only).second == Error::foreign_store, "store identity");
    expect(HistoryStore::open(path, site, OpenMode::create_new).second == Error::conflict, "refuse duplicate create");
    const auto first = gauge();
    auto changed_binding = first.segment;
    changed_binding.epoch.bytes[0] = 2;
    const auto next_epoch = gauge(changed_binding, base, 25);
    const auto next_minute = gauge(first.segment, base + minute_ms);
    const std::array batch{first, next_epoch, next_minute};
    const std::array gaps{Gap{first.segment.series, base - minute_ms, base, GapReason::restart, 2}};
    expect(writer->append(batch, gaps) == Error::none, "commit batch and gap");
    expect(writer->append(batch, gaps) == Error::none, "idempotent repeat");
    expect(reader->append(batch) == Error::invalid, "reader is read-only");
    expect(reader->committed_through().first == base + 2 * minute_ms, "committed watermark");
    const auto page1 = reader->read(first.segment.series, base, base + 3 * minute_ms, 1);
    expect(page1.error == Error::none && page1.rows.size() == 1 && page1.next && page1.rows[0].last == 12, "page 1");
    const auto page2 = reader->read(first.segment.series, base, base + 3 * minute_ms, 1, page1.next);
    expect(page2.rows.size() == 1 && page2.next && page2.rows[0].last == 25 &&
        page2.rows[0].start_utc_ms == base, "page 2 same UTC different segment");
    const auto page3 = reader->read(first.segment.series, base, base + 3 * minute_ms, 1, page2.next);
    expect(page3.rows.size() == 1 && !page3.next && page3.rows[0].start_utc_ms == base + minute_ms, "page 3");
    const std::array conflict{gauge(first.segment, base + 2 * minute_ms), gauge(first.segment, base, 99)};
    expect(writer->append(conflict) == Error::conflict, "mutation of finalized window");
    expect(reader->read(first.segment.series, base, base + 3 * minute_ms, 4).rows.size() == 3, "rollback whole transaction");
    const std::array gap_conflict{Gap{first.segment.series, base - minute_ms, base, GapReason::restart, 7}};
    expect(writer->append({}, gap_conflict) == Error::conflict, "gap count mismatch");
    expect(writer->prune(base + minute_ms, 1) == std::pair{std::size_t{1}, Error::none}, "bounded deletion 1");
    expect(reader->read(first.segment.series, base, base + 3 * minute_ms, 4).rows.size() == 1, "retirement cutoff");
    expect(writer->append(batch) == Error::conflict, "expired batch cannot reappear");
    expect(writer->prune(base + minute_ms, 4) == std::pair{std::size_t{2}, Error::none}, "retention removes remaining minute and gap");
    writer.reset();
    reader.reset();
    const auto reopened = open(path, OpenMode::read_write);
    expect(reopened->read(first.segment.series, base, base + 3 * minute_ms, 4).rows.size() == 1, "reopen");
}

void wal_limits(const std::filesystem::path& parent) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    const std::array first{gauge()};
    {
        const auto writer = open(path, OpenMode::create_new, {16});
        expect(writer->append(first) == Error::none, "initial committed WAL");
    }
    const auto child = fork();
    expect(child >= 0, "fork");
    if (child == 0) {
        sqlite3* db{};
        if (sqlite3_open(path.c_str(), &db) != SQLITE_OK ||
            sqlite3_exec(db, "PRAGMA cache_size=1; BEGIN IMMEDIATE; UPDATE store_meta SET committed_through=1; "
                "UPDATE aggregate_1m SET last=999;", nullptr, nullptr, nullptr) != SQLITE_OK ||
            sqlite3_db_cacheflush(db) != SQLITE_OK) {
            _exit(5);
        }
        _exit(0);
    }
    int status{};
    expect(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "crash fixture");
    auto writer = open(path, OpenMode::read_write, {16});
    expect(writer->committed_through().first == base + minute_ms, "uncommitted WAL discarded");
    const auto recovered = writer->read(first[0].segment.series, base, base + minute_ms, 1);
    expect(recovered.rows.size() == 1 && recovered.rows[0].last == 12, "committed aggregate survived crash");
    std::vector<Minute> rows;
    for (std::uint32_t id = 2; id < 514; ++id) { rows.push_back(gauge(segment(PointId::active_power_total, id))); }
    expect(writer->append(rows) == Error::full, "database page quota is enforced");
    expect(writer->read(rows.front().segment.series, base, base + minute_ms, 1).rows.empty(), "full batch leaves no prefix");
    auto other = open(scratch.path / "wal.db", OpenMode::create_new, {65'536, 65'536});
    sqlite3* held_raw{};
    expect(sqlite3_open((scratch.path / "wal.db").c_str(), &held_raw) == SQLITE_OK, "hold fixture open");
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> held(held_raw, sqlite3_close);
    expect(sqlite3_exec(held.get(), "BEGIN; SELECT * FROM store_meta;", nullptr, nullptr, nullptr) == SQLITE_OK, "hold WAL reader");
    bool blocked = false;
    for (std::int64_t i = 0; i < 50; ++i) {
        const std::array batch{gauge(segment(), base + i * minute_ms)};
        const auto error = other->append(batch);
        if (error == Error::busy) { blocked = true; break; }
        expect(error == Error::none, "WAL batch");
    }
    expect(blocked, "bounded WAL rejects writes while reader pins checkpoint");
    expect(sqlite3_exec(held.get(), "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK, "release WAL reader");
    expect(other->append(first) == Error::none, "writer recovers after WAL checkpoint");
}

void benchmark(const std::filesystem::path& parent, std::int64_t days) {
    Scratch scratch(parent);
    const auto path = scratch.path / "history.db";
    auto writer = open(path, OpenMode::create_new, days > 7 ? Limits{200'000} : Limits{});
    const auto minutes = days * 1440;
    const std::array points{PointId::active_power_total, PointId::internal_temperature, PointId::total_energy_generated};
    std::vector<Minute> batch;
    batch.reserve(50 * points.size());
    std::int64_t size_peak{};
    std::uintmax_t wal_peak{};
    std::vector<double> page_times;
    std::vector<double> write_times;
    write_times.reserve(static_cast<std::size_t>(minutes));
    std::exception_ptr read_error;
    std::jthread read_worker([&](std::stop_token stop) {
        try {
            const auto reader = open(path, OpenMode::read_only);
            while (!stop.stop_requested()) {
                const auto started = Clock::now();
                const auto page = reader->read(segment().series, base, base + minutes * minute_ms, 128);
                expect(page.error == Error::none, "benchmark reader alongside writer");
                if (!page.rows.empty() && page_times.size() < 16'384) {
                    page_times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - started).count());
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        } catch (...) {
            read_error = std::current_exception();
        }
    });
    const auto started = Clock::now();
    for (std::int64_t minute = 0; minute < minutes; ++minute) {
        batch.clear();
        const auto start = base + minute * minute_ms;
        for (std::uint32_t id = 1; id <= 50; ++id) {
            for (const auto point : points) {
                std::array<Observation, 21> input;
                for (std::size_t i = 0; i < input.size(); ++i) {
                    input[i] = {start + static_cast<std::int64_t>(i) * 3000, i + 1,
                        PointQuality::good, static_cast<double>(minute * 20) + static_cast<double>(i)};
                }
                const auto row = summarize_minute(segment(point, id), start, 3000, input);
                expect(row.has_value(), "benchmark aggregate");
                batch.push_back(*row);
            }
        }
        const auto write_started = Clock::now();
        expect(writer->append(batch) == Error::none, "benchmark append");
        write_times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - write_started).count());
        const auto wal_bytes = std::filesystem::file_size(path.string() + "-wal");
        wal_peak = std::max(wal_peak, wal_bytes);
        if (minute % 60 == 0 || minute == minutes - 1) {
            const auto size = wal_bytes + std::filesystem::file_size(path) + std::filesystem::file_size(path.string() + "-shm");
            size_peak = std::max(size_peak, static_cast<std::int64_t>(size));
        }
    }
    const auto elapsed = std::chrono::duration<double>(Clock::now() - started).count();
    expect(writer->prune(base + minute_ms, max_batch_rows) == std::pair{std::size_t{150}, Error::none},
        "retention while benchmark reader active");
    read_worker.request_stop();
    read_worker.join();
    if (read_error) { std::rethrow_exception(read_error); }
    expect(!page_times.empty(), "benchmark must sample concurrent reads");
    writer.reset();
    const auto reopened = open(path, OpenMode::read_only);
    expect(reopened->committed_through().first == base + minutes * minute_ms, "benchmark watermark");
    std::size_t rows = 0;
    std::optional<Cursor> cursor;
    do {
        const auto page = reopened->read(segment().series, base, base + minutes * minute_ms, 512, cursor);
        expect(page.error == Error::none, "benchmark paging");
        rows += page.rows.size();
        cursor = page.next;
    } while (cursor);
    expect(rows == static_cast<std::size_t>(minutes - 1), "complete series after bounded retention");
    const auto p95 = [](std::vector<double>& values) {
        std::sort(values.begin(), values.end());
        return values[values.size() * 95 / 100];
    };
    std::cout << "days=" << days << " rows=" << minutes * 150 << " observations=" << minutes * 150 * 21 << " seconds=" << elapsed
              << " observations_per_second=" << static_cast<double>(minutes * 150 * 21) / elapsed
              << " sampled_peak_db_wal_shm_bytes=" << size_peak
              << " sampled_peak_wal_bytes=" << wal_peak << " rejected_batches=0"
              << " range_page_p95_ms=" << p95(page_times) << " write_batch_p95_ms=" << p95(write_times) << '\n';
}

void input_rate(const std::filesystem::path& parent) {
    Scratch scratch(parent);
    auto writer = open(scratch.path / "history.db", OpenMode::create_new);
    std::array<std::vector<Observation>, 150> inputs;
    constexpr std::size_t per_second = 20;
    constexpr std::size_t duration_seconds = 60;
    for (auto& input : inputs) { input.reserve(per_second * duration_seconds + 1); }
    const auto started = Clock::now();
    auto longest_feed = Clock::duration::zero();
    for (std::size_t second = 0; second < duration_seconds; ++second) {
        std::this_thread::sleep_until(started + std::chrono::seconds(second));
        const auto frame_begin = Clock::now();
        for (auto& input : inputs) {
            for (std::size_t index = 0; index < per_second; ++index) {
                const auto sequence = second * per_second + index;
                input.push_back({base + static_cast<std::int64_t>(sequence) * 50, sequence + 1,
                    PointQuality::good, static_cast<double>(sequence)});
            }
        }
        longest_feed = std::max(longest_feed, Clock::now() - frame_begin);
    }
    std::this_thread::sleep_until(started + std::chrono::seconds(duration_seconds));
    std::vector<Minute> batch;
    batch.reserve(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        auto& input = inputs[i];
        input.push_back({base + minute_ms, input.size() + 1, PointQuality::good, static_cast<double>(input.size())});
        const auto row = summarize_minute(segment(PointId::total_energy_generated, static_cast<std::uint32_t>(i + 1)),
            base, 50, input);
        expect(row && row->covered_ms == minute_ms && row->delta == 1200, "full-rate counter coverage");
        batch.push_back(*row);
    }
    expect(writer->append(batch) == Error::none, "full-rate append");
    std::cout << "duration_seconds=" << duration_seconds << " points_per_second=" << per_second * inputs.size()
              << " accepted_samples=" << duration_seconds * per_second * inputs.size() << " rejected_samples=0"
              << " feed_max_ms=" << std::chrono::duration<double, std::milli>(longest_feed).count() << '\n';
}

}  // namespace

int main(int argc, char** argv) try {
    expect(argc == 3, "test requires case and scratch parent");
    const std::string_view name{argv[1]};
    const std::filesystem::path parent{argv[2]};
    if (name == "aggregate") { aggregate(); }
    else if (name == "lifecycle") { lifecycle(parent); }
    else if (name == "wal_limits") { wal_limits(parent); }
    else if (name == "benchmark") { benchmark(parent, 7); }
    else if (name == "benchmark_30d") { benchmark(parent, 30); }
    else if (name == "input_rate") { input_rate(parent); }
    else { throw std::runtime_error("unknown test case"); }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
