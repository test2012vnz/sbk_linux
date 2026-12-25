#include <sbk_edge/manager/history_ingest.hpp>
#include "telemetry_outbox.hpp"

#include <sqlite3.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <sys/mount.h>
#include <unistd.h>

using namespace sbk::edge;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::int64_t epoch = 1'800'000'000'000;
constexpr auto store = "storage-cp2-fixture";
constexpr auto point = domain::PointKey{domain::PointId::active_power_total, 0};
std::int64_t anchor{};

void check(bool condition, const char* reason) {
    if (!condition) { throw std::runtime_error(reason); }
}

template<class F>
void eventually(F condition, const char* message, std::chrono::seconds timeout = 8s) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (condition()) { return; }
        std::this_thread::sleep_for(30ms);
    }
    throw std::runtime_error(message);
}

manager::HistoryClock clock_sample() noexcept {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    return {now, epoch + (now - anchor)};
}

std::shared_ptr<const domain::DeviceSnapshot> snapshot(std::uint64_t seq) {
    domain::RuntimeEpoch runtime;
    runtime.bytes[0] = 1;
    const auto now = Clock::now();
    const auto built = domain::build_device_snapshot({1, {runtime, 1, 1, 1}, seq}, now, now,
        {{point, {domain::PointQuality::good, 17.0, now}}}, 1);
    check(built.snapshot != nullptr, "build snapshot");
    return built.snapshot;
}

void feed_test() {
    char pattern[] = "/tmp/sbk-cp2-feed-XXXXXX";
    const auto* name = ::mkdtemp(pattern);
    check(name != nullptr, "fixture runtime directory");
    const fs::path directory{name};
    const auto socket = directory / "history.sock";
    {
        history::FeedPublisher publisher(socket);
        check(!publisher.offer(*snapshot(1)), "missing Manager returns immediately");
        const history::FeedReceiver receiver(socket, ::geteuid());
        check(publisher.offer(*snapshot(2)), "send Runtime frame");
        history::FeedBatch received{};
        check(receiver.take(received) == history::FeedReceiver::Result::sample &&
            received.count == 1 && received.points[0].value == 17 && received.stamp.sequence == 2 &&
            received.points[0].key == point, "authenticated sample and binding");
        unsigned sent{};
        while (sent < 4096 && publisher.offer(*snapshot(3))) { ++sent; }
        check(sent < 4096, "backpressure is bounded");
    }
    {
        history::FeedPublisher publisher(socket);
        history::FeedReceiver receiver(socket, ::geteuid() == 0 ? 1U : 0U);
        check(publisher.offer(*snapshot(4)), "send unauthorized fixture");
        history::FeedBatch received{};
        check(receiver.take(received) == history::FeedReceiver::Result::rejected, "peer credentials checked");
    }
    fs::remove_all(directory);
    std::cout << "CP2 feed PASS\n";
}

int count_event(const fs::path& path, const char* query) {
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

void media_test() {
    using connector::OutboxResult;
    const fs::path sd{"/sd"};
    const fs::path data{"/data"};
    const fs::path socket{"/run/history/history.sock"};
    const std::array<std::uint8_t, 3> frame{1, 2, 3}, changed{1, 2, 4};
    const history::Series series{1, 1, point, 1};
    platform::linux::VolumeLocation sd_media{sd, "/dev/vdb"}, data_media{data, "/dev/vda"};
    anchor = clock_sample().monotonic_ms - 52'000;
    check(!fs::exists("/dev/vdb"), "SD is absent at boot");
    {
        manager::HistoryIngest manager({socket, ::geteuid(), sd_media, data_media, store, clock_sample});
        connector::TelemetryOutbox outbox(sd_media);
        history::FeedPublisher runtime(socket);
        check(outbox.put("cloud", 1, frame) == OutboxResult::unavailable, "missing SD rejects durable enqueue");
        check(runtime.offer(*snapshot(1)), "Runtime remains connected with missing SD");
        eventually([&] { return manager.status().dropped > 0 && fs::exists(data / "journal/events.db"); }, "degraded journal and feed");
        check(!manager.status().online && !fs::exists(sd / "history/history.db") && !fs::exists(sd / "outbox/delivery.db") &&
            !fs::exists(data / "history/history.db") && !fs::exists(data / "outbox/delivery.db"), "no fallback database");
        std::cout << "CP2 WITHOUT_SD PASS" << std::endl;
        eventually([] { return fs::exists("/dev/vdb"); }, "wait for QMP hotplug", 25s);
        check(::mount("/dev/vdb", sd.c_str(), "ext4", MS_RDONLY, nullptr) == 0, "attach read-only SD");
        check(outbox.put("cloud", 1, frame) == OutboxResult::unavailable, "read-only SD rejects writes");
        check(::umount(sd.c_str()) == 0, "unmount read-only SD");
        check(::mount("/dev/vdb", sd.c_str(), "ext4", 0, nullptr) == 0, "attach SD");
        eventually([&] { return manager.status().online; }, "Manager opens mounted SD");
        check(outbox.put("cloud", 1, frame) == OutboxResult::ok && outbox.put("cloud", 1, frame) == OutboxResult::ok &&
            outbox.put("cloud", 1, changed) == OutboxResult::conflict &&
            outbox.put("cloud", 2, changed) == OutboxResult::ok && outbox.put("scada", 1, frame) == OutboxResult::ok,
            "two destinations and content dedup");
        connector::OutboxMessage message;
        check(outbox.ack("cloud", 2) == OutboxResult::conflict && outbox.ack("cloud", 1) == OutboxResult::ok &&
            outbox.ack("cloud", 1) == OutboxResult::ok, "only head acknowledgment advances");
        for (std::uint64_t i = 2; i < 6; ++i) {
            check(runtime.offer(*snapshot(i)), "Runtime snapshot after attach");
            std::this_thread::sleep_for(80ms);
        }
        eventually([&] { return manager.status().accepted >= 4; }, "Manager accepts Runtime's points");
        eventually([&] { return manager.status().committed >= 1 && manager.status().gaps >= 1; }, "Manager minute and gap commit", 22s);
        check(::umount2(sd.c_str(), MNT_DETACH) == 0, "detach the mounted filesystem with open handles");
        eventually([&] { return !manager.status().online; }, "Manager fences detached mount");
        check(outbox.put("cloud", 3, frame) == OutboxResult::unavailable && !fs::exists(sd / "outbox/delivery.db"),
            "detached mount cannot create a fallback");
        check(::mount("/dev/vdb", sd.c_str(), "ext4", 0, nullptr) == 0, "reattach SD");
        eventually([&] { return manager.status().online; }, "Manager reopens original store");
        check(outbox.peek("cloud", message) == OutboxResult::ok && message.sequence == 2 &&
            message.payload == std::vector<std::uint8_t>{changed.begin(), changed.end()} &&
            outbox.peek("scada", message) == OutboxResult::ok && message.sequence == 1,
            "destination ACK and unacknowledged payload survive reattach");
        const auto [reader, error] = history::HistoryStore::open(sd / "history/history.db", store, history::OpenMode::read_only);
        check(reader != nullptr && error == history::Error::none, "read committed history after reattach");
        const auto page = reader->read(series, epoch, epoch + history::minute_ms * 2, 4);
        check(page.error == history::Error::none && page.rows.size() == 1 && page.rows[0].mean == 17 &&
            page.rows[0].covered_ms > 0, "snapshot aggregate and coverage persist");
    }
    check(count_event(data / "journal/events.db", "SELECT count(*) FROM op02_event") >= 3, "journal survives missing and attached SD");
    check(count_event(sd / "history/history.db", "SELECT count(*) FROM history_gaps") >= 1, "gap survives restart");
    std::cout << "CP2 REATTACH PASS" << std::endl;
}

}  // namespace

int main(int argc, char**) try {
    if (argc == 2) { media_test(); }
    else { feed_test(); }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "CP2 FAIL " << error.what() << '\n';
    return 1;
}
