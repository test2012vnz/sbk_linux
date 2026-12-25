#include "mqtt_delivery.hpp"
#include <sbk_edge/manager/history_ingest.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <sys/mount.h>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>

using namespace sbk::edge;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
using Clock = std::chrono::steady_clock;
using connector::OutboxResult;
platform::linux::VolumeLocation media{"/sd", "/dev/vdb"};
constexpr std::uint64_t start_utc = 1'800'000'000'000;
std::int64_t clock_anchor{};

void check(bool state, const char* error) {
    if (!state) { throw std::runtime_error(error); }
}

template<class Step>
void until(Step step, const char* label, std::chrono::seconds duration = 15s) {
    const auto deadline = Clock::now() + duration;
    while (Clock::now() < deadline) {
        if (step()) { return; }
        std::this_thread::sleep_for(100ms);
    }
    throw std::runtime_error(label);
}

northbound::EvnProjection projection() {
    northbound::EvnProjection value{};
    const auto now = Clock::now();
    value.capture = {{{{1}}, 1}, 3, now, 2s, 1s};
    value.fields[0] = {domain::PointQuality::good, 17, now, now};
    return value;
}

std::vector<connector::MqttDestination> destinations(const fs::path& certificates, unsigned port, std::string host) {
    std::vector<connector::MqttDestination> result;
    for (const std::string id : {"primary", "secondary"}) {
        result.push_back({id, "bench/horus/" + id, {host, static_cast<std::uint16_t>(port), "horus-" + id,
            certificates / "ca.pem", certificates / "client.pem", certificates / "client.key"}, 1});
    }
    return result;
}

void quotas() {
    connector::TelemetryOutbox outbox(media, {14'848, 128 * 1024, 64});
    const std::array<std::uint8_t, 64 * 1024> data{1, 2, 3};
    check(outbox.put("quota-one", 1, data) == OutboxResult::ok && outbox.put("quota-one", 2, data) == OutboxResult::ok &&
        outbox.put("quota-one", 3, data) == OutboxResult::full && outbox.put("quota-two", 1, data) == OutboxResult::ok,
        "per-destination queue quota and independence");
    connector::OutboxMessage head;
    check(outbox.peek("quota-one", head) == OutboxResult::ok && outbox.ack("quota-one", head) == OutboxResult::ok &&
        outbox.put("quota-one", 3, data) == OutboxResult::ok, "ACK reclaims quota");
    check(outbox.peek("quota-one", head) == OutboxResult::ok, "pending head");
    // Allocate on the fixture media only, leaving less than the write reserve.
    struct statvfs usage{};
    check(::statvfs("/sd/outbox", &usage) == 0, "SD statvfs");
    const auto free = static_cast<std::uint64_t>(usage.f_bavail) * usage.f_frsize;
    check(free > 2 * 1024 * 1024, "fixture SD free space");
    const auto fd = ::open("/sd/outbox/pressure", O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    check(fd >= 0, "open disposable SD pressure file");
    const auto allocated = ::posix_fallocate(fd, 0, static_cast<off_t>(free - 512 * 1024));
    ::close(fd);
    check(allocated == 0, "allocate disposable SD pressure");
    const auto write = outbox.put("quota-three", 1, data);
    const auto ack = outbox.ack("quota-one", head);
    fs::remove("/sd/outbox/pressure");
    check(write == OutboxResult::full && ack == OutboxResult::ok, "disk full preserves ACK headroom");
    std::uintmax_t bytes = 0;
    for (const auto suffix : {"", "-wal", "-shm"}) {
        std::error_code error;
        const auto size = fs::file_size("/sd/outbox/delivery.db" + std::string(suffix), error);
        if (!error) { bytes += size; }
    }
    check(bytes <= 64 * 1024 * 1024, "combined DB/WAL/SHM limit");
    std::cout << "NB02 QUOTA PASS bytes=" << bytes << std::endl;
}

manager::HistoryClock history_time() noexcept {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    return {now, static_cast<std::int64_t>(start_utc) + now - clock_anchor};
}

void load(const std::vector<connector::MqttDestination>& settings) {
    using domain::PointId;
    domain::RuntimeEpoch runtime{{1}};
    constexpr std::size_t points_per_snapshot = 30;
    constexpr std::size_t devices = 5;
    constexpr unsigned frames_per_second = 20;
    constexpr unsigned duration_seconds = 60;
    std::vector<domain::PointKey> points{
#define SBK_EDGE_POINT(name, id, key, unit, max_instances) {PointId::name, (max_instances) == 0 ? 0U : 1U},
#include <sbk_edge/domain/point_catalog.def>
#undef SBK_EDGE_POINT
    };
    check(points.size() >= points_per_snapshot, "catalog points for load");
    points.resize(points_per_snapshot);
    const fs::path sock{"/run/history/load.sock"};
    clock_anchor = history_time().monotonic_ms;
    manager::HistoryIngest writer({sock, 0, media, {"/data", "/dev/vda"}, "nb02-test-history", history_time});
    history::FeedPublisher publisher(sock);
    connector::MqttDelivery delivery(media, settings);
    until([&] { return writer.status().online; }, "history opens SD under MQTT workload");
    const auto begin = Clock::now();
    std::size_t producer_dropped{};
    for (unsigned tick = 0; tick < duration_seconds * frames_per_second; ++tick) {
        std::this_thread::sleep_until(begin + 50ms * tick);
        for (std::uint32_t device = 1; device <= devices; ++device) {
            const auto now = Clock::now();
            std::vector<domain::PointSample> batch;
            batch.reserve(points_per_snapshot);
            for (const auto point : points) { batch.push_back({point, {domain::PointQuality::good, 17, now}}); }
            const auto snapshot = domain::build_device_snapshot({1, {runtime, device, 1, 1}, tick + 1},
                now, now, std::move(batch), points_per_snapshot);
            check(snapshot.snapshot != nullptr, "load snapshot");
            if (!publisher.offer(*snapshot.snapshot)) { producer_dropped += points_per_snapshot; }
        }
        delivery.offer(projection(), start_utc + 5000 + static_cast<std::uint64_t>(tick) * 50);
    }
    until([&] { return writer.status().committed != 0; }, "history minute committed under load");
    const auto history_stats = writer.status();
    const auto mqtt_stats = delivery.status();
    constexpr auto offered = devices * points_per_snapshot * frames_per_second * duration_seconds;
    check(producer_dropped == 0 && history_stats.accepted == offered && history_stats.dropped == 0 &&
        mqtt_stats.broker_acked >= duration_seconds, "simultaneous history load and MQTT delivery");
    std::cout << "NB02 LOAD PASS offered=" << offered << " accepted=" << history_stats.accepted
        << " history_dropped=" << history_stats.dropped << " broker_acked=" << mqtt_stats.broker_acked << std::endl;
}

void guest(unsigned port) {
    const auto settings = destinations("/credentials", port, "10.0.2.2");
    {
        connector::MqttDelivery delivery(media, settings);
        check(!fs::exists(media.device), "SD absent at boot");
        until([&] { delivery.offer(projection(), start_utc); return delivery.status().unavailable > 0; }, "missing SD");
        check(!fs::exists("/sd/outbox/delivery.db"), "no fallback outbox");
        std::cout << "CP2 WITHOUT_SD PASS" << std::endl;
        until([] { return fs::exists(media.device); }, "QMP SD hotplug", 25s);
        check(::mount(media.device.c_str(), media.mount.c_str(), "ext4", 0, nullptr) == 0, "mount SD");
        until([&] { delivery.offer(projection(), start_utc); return delivery.status().broker_acked >= 2; },
            "first TLS deliveries to two topics");
        const auto status = delivery.status();
        check(status.queued == 2, "dedup one capture per destination");
    }
    std::cout << "NB01 TWO_TLS_DESTINATIONS PASS" << std::endl;
    check(std::system("/bin/ip link set eth0 down") == 0, "isolate guest MQTT network");
    {
        connector::MqttDelivery delivery(media, settings);
        until([&] { delivery.offer(projection(), start_utc + 1000); return delivery.status().queued >= 2; }, "offline durable enqueue");
        check(delivery.status().broker_acked == 0, "not acknowledged offline");
    }
    check(::umount(media.mount.c_str()) == 0, "unmount SD with committed backlog");
    {
        connector::TelemetryOutbox outbox(media, {14'848, 128 * 1024, 64});
        connector::OutboxMessage pending;
        check(outbox.peek("primary", pending) == OutboxResult::unavailable, "detached SD keeps backlog unavailable");
    }
    check(::mount(media.device.c_str(), media.mount.c_str(), "ext4", 0, nullptr) == 0, "remount SD with backlog");
    check(std::system("/bin/ip link set eth0 up") == 0, "restore guest MQTT network");
    {
        connector::MqttDelivery delivery(media, settings);
        until([&] { return delivery.status().broker_acked >= 2; }, "send original backlog after process restart", 20s);
        check(delivery.status().queued == 0, "resumed without offering another sample");
    }
    quotas();
    std::cout << "NB02 BACKLOG_RESTART PASS" << std::endl;
    load(settings);
}

}  // namespace

int main(int argc, char** argv) try {
    check(argc == 2 || argc == 3, "port and optional SD device required");
    if (argc == 3) { media.device = argv[2]; }
    guest(static_cast<unsigned>(std::stoul(argv[1])));
    return 0;
} catch (const std::exception& error) {
    std::cerr << "CP2 FAIL " << error.what() << std::endl;
    return 1;
}
