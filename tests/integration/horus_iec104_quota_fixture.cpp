#include <sbk_edge/iec104/evn_archive_store.hpp>
#include <sbk_edge/iec104/evn_archive_worker.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace sbk::edge::iec104;

constexpr ArchiveLimits horus_limits{256, 128};
constexpr EvnArchiveStation fixture_station{{1, 2, 3}, 4660};
constexpr std::uint64_t utc = 1'788'393'600'000;

void require(bool match, const char* description) {
    if (!match) { throw std::runtime_error(description); }
}

unsigned number(std::string_view value, int base = 10) {
    unsigned result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, base);
    require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size(), "invalid number");
    return result;
}

ArchiveState state(EvnArchiveStore& store) {
    ArchiveState result;
    require(store.state(result) == ArchiveError::none, "read archive state");
    return result;
}

EvnArchiveSample sample(EvnArchiveStation station, std::uint64_t time) {
    EvnArchiveSample row{station, 1, time, 420, 1};
    row.values.front() = 2.5F;
    return row;
}

void fill(EvnArchiveStore& store, EvnArchiveStation station, unsigned count, std::uint64_t time) {
    const auto initial = state(store);
    require(!initial.cursor && !initial.expired && initial.records <= count, "unexpected replay or retention history");
    std::array<EvnArchiveSample, EvnArchiveStore::max_batch> batch;
    batch.fill(sample(station, time));
    for (auto left = count - initial.records; left;) {
        const auto size = std::min<std::size_t>(left, batch.size());
        require(store.append(std::span(batch).first(size), 0) == ArchiveError::none, "seed transaction failed");
        left -= size;
    }
    const auto after = state(store);
    require(after.records == count && after.last_sequence == initial.last_sequence + count - initial.records &&
        after.cursor == initial.cursor && after.expired == initial.expired, "seed state changed unexpectedly");
}

void probe(const std::filesystem::path& directory) {
    for (const auto count : {1U, 2U}) {
        const auto path = directory / (count == 1 ? "one.db" : "two.db");
        EvnArchiveStore store;
        require(!std::filesystem::exists(path) && store.open(path, fixture_station, horus_limits) == ArchiveError::none,
            "open probe database");
        fill(store, fixture_station, 255, utc);
        const std::array batch{sample(fixture_station, utc + 1), sample(fixture_station, utc + 2)};
        const auto result = store.append(std::span(batch).first(count), 0);
        require(result == (count == 1 ? ArchiveError::none : ArchiveError::quota), "unexpected batch result");
        const auto after = state(store);
        const auto expected = count == 1 ? 256U : 255U;
        require(after.records == expected && after.last_sequence == expected && !after.cursor && !after.expired,
            "archive state changed on quota refusal");
        std::cout << "seed=255 batch=" << count << " result=" << (count == 1 ? "appended" : "quota")
                  << " records=" << after.records << " last_sequence=" << after.last_sequence
                  << " cursor=" << after.cursor << " expired=" << after.expired << '\n';
    }
}

void probe_worker(const std::filesystem::path& directory, bool expect_fault) {
    using namespace std::chrono_literals;
    using namespace sbk::edge::iec104;
    using Clock = EvnArchiveWorker::Clock;
    const auto path = directory / "worker.db";
    {
        EvnArchiveStore store;
        require(!std::filesystem::exists(path) && store.open(path, fixture_station, horus_limits) == ArchiveError::none,
                "open worker probe database");
        fill(store, fixture_station, 255, utc);
    }
    EvnArchiveWorker::Config cfg{path, fixture_station, horus_limits,
        [] { return std::optional<std::uint64_t>{utc + 3}; }, 864'000'000, 420};
    cfg.capture_interval = 20ms;
    cfg.flush_interval = 750ms;
    EvnArchiveWorker worker(std::move(cfg));
    require(worker.report().faults == 0, "worker started with a fault");
    const sbk::edge::northbound::EvnProjection projection{};
    const auto capture_until = Clock::now() + 650ms;
    for (auto remaining = 2U; remaining; --remaining) {
        while (!worker.capture_due(Clock::now()) && Clock::now() < capture_until) { std::this_thread::sleep_for(5ms); }
        require(Clock::now() < capture_until, "worker capture missed the flush boundary");
        worker.capture(projection, Clock::now());
    }
    const auto deadline = Clock::now() + 2s;
    auto report = worker.report();
    while ((!report.quota_observed || (expect_fault && !report.faults)) && Clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
        report = worker.report();
    }
    require(report.quota_observed && (!expect_fault || report.faults > 0) && report.state.records == 255 &&
        report.state.last_sequence == 255 && !report.state.cursor && !report.state.expired, "worker did not report quota");
    std::cout << "worker batch=2 quota_observed=true faults=" << report.faults << " records=" << report.state.records
              << " cursor=" << report.state.cursor << " expired=" << report.state.expired << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (argc == 3 && (mode == "probe" || mode == "probe-legacy")) {
        probe(argv[2]);
        probe_worker(argv[2], mode == "probe-legacy");
        return 0;
    }
    require(argc == 6 && mode == "seed", "usage: probe[-legacy] DIRECTORY | seed DB STATION_HEX ADDRESS COUNT");
    const std::string_view identity(argv[3]);
    const auto address = number(argv[4]);
    const auto count = number(argv[5]);
    require(identity.size() == 32 && address > 0 && address <= 65535 && count < horus_limits.max_records &&
        std::filesystem::is_regular_file(argv[2]), "invalid VMware seed input");
    EvnArchiveStation station{{}, static_cast<std::uint16_t>(address)};
    for (std::size_t i = 0; i < station.identity.size(); ++i) {
        station.identity[i] = static_cast<std::uint8_t>(number(identity.substr(i * 2U, 2), 16));
    }
    EvnArchiveStore store;
    require(store.open(argv[2], station, horus_limits) == ArchiveError::none, "open VMware seed copy");
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    require(now > 0, "seed clock unavailable");
    fill(store, station, count, static_cast<std::uint64_t>(now));
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
