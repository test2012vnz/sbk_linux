#include "mqtt_delivery.hpp"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::connector {
namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::uint64_t first_utc_ms = 946'684'800'000;
constexpr std::uint64_t last_utc_ms = 4'102'444'800'000;
constexpr std::size_t maximum_destinations = 4;
constexpr std::array<std::string_view, northbound::evn_metric_count> metrics{
    "active_out_kw", "production_kw", "previous_day_kwh", "reactive_out_kvar",
    "voltage_l1_v", "voltage_l2_v", "voltage_l3_v", "current_l1_a", "current_l2_a", "current_l3_a",
    "frequency_hz", "power_factor"};

struct Capture {
    northbound::EvnProjection sample;
    std::uint64_t utc_ms{};
    Clock::time_point received;
};

std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits{"0123456789abcdef"};
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto value : bytes) {
        result += digits[value >> 4];
        result += digits[value & 0xf];
    }
    return result;
}

std::string stream_key(const MqttDestination& value) {
    const auto route = Json::array({"sbk.evn.telemetry.v1", value.id, value.client.host, value.client.port,
        value.client.client_id, value.topic, value.period_seconds, "mqtt311/qos1/puback"}).dump();
    std::array<std::uint8_t, 32> digest{};
    unsigned length{};
    if (EVP_Digest(route.data(), route.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 || length != digest.size()) {
        throw std::runtime_error("mqtt_stream_identity");
    }
    return hex(digest);
}

std::string payload(const Capture& capture, std::string_view stream, std::uint64_t slot) {
    const auto& sample = capture.sample;
    Json values = Json::object();
    for (std::size_t i = 0; i < metrics.size(); ++i) {
        const auto& metric = sample.fields[i];
        auto quality = metric.quality;
        const bool known = metric.value && std::isfinite(*metric.value) && metric.oldest_sample_at &&
            *metric.oldest_sample_at <= capture.received &&
            capture.received - *metric.oldest_sample_at <= sample.capture.max_age;
        if (!known && quality == domain::PointQuality::good) { quality = domain::PointQuality::stale; }
        values[metrics[i]] = {{"quality", static_cast<unsigned>(quality)},
            {"value", quality == domain::PointQuality::good ? Json(*metric.value) : Json(nullptr)}};
    }
    return Json{{"schema", "sbk.evn.telemetry.v1"}, {"message_id", std::string(stream) + ":" + std::to_string(slot)},
        {"observed_utc_ms", capture.utc_ms}, {"runtime_epoch", hex(sample.capture.scope.runtime_epoch.bytes)},
        {"config_revision", sample.capture.scope.site_revision}, {"source_sequence", sample.capture.sequence},
        {"measurements", std::move(values)}}.dump();
}

struct Pending {
    OutboxMessage record;
    int mid{};
    bool confirmed{};
    Clock::time_point deadline;
};

struct Stream {
    MqttDestination destination;
    std::string key;
    std::unique_ptr<mqtt::Publisher> transport;
    std::optional<Pending> pending;
    std::uint64_t last_slot{};
    Clock::time_point due{}, next_enqueue{};
    std::chrono::milliseconds backoff{250};
};

std::vector<Stream> validate(std::vector<MqttDestination> values) {
    if (values.empty() || values.size() > maximum_destinations) {
        throw std::invalid_argument("mqtt_destination_count");
    }
    std::set<std::string> ids;
    std::set<std::string> clients;
    std::vector<Stream> result;
    result.reserve(values.size());
    for (auto& value : values) {
        if (value.id.empty() || value.id.size() > 48 || value.topic.empty() || value.topic.size() > 256 ||
            value.topic.find_first_of("+#") != std::string::npos || value.topic.find('\0') != std::string::npos ||
            value.client.host.empty() || value.client.host.size() > 253 || value.client.host.find('\0') != std::string::npos ||
            value.client.client_id.empty() || value.client.client_id.size() > 64 ||
            value.client.client_id.find('\0') != std::string::npos || value.client.port == 0 ||
            value.period_seconds < 1 || value.period_seconds > 3600 ||
            !ids.insert(value.id).second || !clients.insert(value.client.client_id).second) {
            throw std::invalid_argument("mqtt_destination");
        }
        auto key = stream_key(value);
        result.push_back(Stream{std::move(value), std::move(key), {}, {}, 0, {}, {}, 250ms});
    }
    return result;
}

}  // namespace

class MqttDelivery::Worker {
public:
    Worker(platform::linux::VolumeLocation media, std::vector<MqttDestination> destinations)
        : outbox_(std::move(media)), streams_(validate(std::move(destinations))),
          thread_([this](std::stop_token stop) { run(stop); }) {}

    void offer(const northbound::EvnProjection& sample, std::uint64_t utc) noexcept {
        const auto now = Clock::now();
        if (utc < first_utc_ms || utc >= last_utc_ms || sample.capture.captured_at > now ||
            now - sample.capture.captured_at > sample.capture.max_age) { return; }
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock) { ++dropped_; return; }
        latest_ = Capture{sample, utc, now};
    }

    MqttDeliveryStatus status() const noexcept {
        return {queued_.load(), acknowledged_.load(), unavailable_.load(), full_.load(), dropped_.load(), faults_.load()};
    }

private:
    void backoff(Stream& stream, Clock::time_point now) {
        stream.pending.reset();
        stream.transport.reset();
        stream.due = now + stream.backoff;
        stream.backoff = std::min(stream.backoff * 2, std::chrono::milliseconds(16s));
    }

    void enqueue(Stream& stream, const Capture& capture, Clock::time_point now) {
        if (now < stream.next_enqueue || now - capture.received > 2s) { return; }
        const auto slot = capture.utc_ms / (1000ULL * stream.destination.period_seconds);
        if (slot <= stream.last_slot) { return; }
        const auto body = payload(capture, stream.key, slot);
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(body.data());
        const auto outcome = outbox_.put(stream.key, slot, {bytes, body.size()});
        stream.next_enqueue = now + 250ms;
        switch (outcome) {
        case OutboxResult::ok: ++queued_; stream.last_slot = slot; break;
        case OutboxResult::unavailable: ++unavailable_; break;
        case OutboxResult::full: ++full_; stream.last_slot = slot; break;
        // After restart a capture slot may already have been committed with different bytes.
        // Its original payload remains authoritative.
        case OutboxResult::conflict: stream.last_slot = slot; break;
        default: ++faults_; break;
        }
    }

    void send(Stream& stream, Clock::time_point now) {
        if (now < stream.due) { return; }
        stream.due = now + 100ms;
        if (stream.pending) {
            auto& pending = *stream.pending;
            if (!pending.confirmed) { pending.confirmed = stream.transport->take_puback() == pending.mid; }
            if (pending.confirmed) {
                const auto result = outbox_.ack(stream.key, pending.record);
                if (result == OutboxResult::ok) {
                    ++acknowledged_;
                    stream.pending.reset();
                    stream.backoff = 250ms;
                    return;
                }
                if (result == OutboxResult::conflict) { backoff(stream, now); return; }
            }
            if (now >= pending.deadline) { backoff(stream, now); }
            return;
        }
        OutboxMessage head;
        const auto state = outbox_.peek(stream.key, head);
        if (state != OutboxResult::ok) {
            if (state != OutboxResult::empty && state != OutboxResult::unavailable) { ++faults_; }
            stream.due = now + 250ms;
            return;
        }
        if (!stream.transport) {
            stream.transport = std::make_unique<mqtt::Publisher>(stream.destination.client);
        }
        if (!stream.transport->connected()) { return; }
        (void)stream.transport->take_puback();
        const auto mid = stream.transport->publish(stream.destination.topic, head.payload);
        if (mid) { stream.pending = Pending{std::move(head), *mid, false, now + 20s}; }
        else { backoff(stream, now); }
    }

    void run(std::stop_token stop) noexcept {
        while (!stop.stop_requested()) {
            std::optional<Capture> capture;
            {
                std::lock_guard lock(mutex_);
                capture = latest_;
            }
            const auto now = Clock::now();
            for (auto& stream : streams_) {
                try {
                    if (capture) { enqueue(stream, *capture, now); }
                    send(stream, now);
                } catch (...) {
                    ++faults_;
                    backoff(stream, now);
                }
            }
            std::this_thread::sleep_for(50ms);
        }
    }

    TelemetryOutbox outbox_;
    std::vector<Stream> streams_;
    std::mutex mutex_;
    std::optional<Capture> latest_;
    std::atomic<std::uint64_t> queued_{}, acknowledged_{}, unavailable_{}, full_{}, dropped_{}, faults_{};
    std::jthread thread_;
};

MqttDelivery::MqttDelivery(platform::linux::VolumeLocation media, std::vector<MqttDestination> destinations)
    : worker_(std::make_unique<Worker>(std::move(media), std::move(destinations))) {}
MqttDelivery::~MqttDelivery() = default;
void MqttDelivery::offer(const northbound::EvnProjection& sample, std::uint64_t utc) noexcept { worker_->offer(sample, utc); }
MqttDeliveryStatus MqttDelivery::status() const noexcept { return worker_->status(); }

}  // namespace sbk::edge::connector
