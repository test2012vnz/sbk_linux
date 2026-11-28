#include <sbk_edge/ipc/manager_config/consumer.hpp>
#include "transport_support.hpp"
#include <condition_variable>
#include <stdexcept>

namespace sbk::edge::ipc::manager_config {
struct ConsumerResources::State {
    std::atomic<bool> attached{};
    std::atomic<unsigned> views{};
};
ConsumerResources::ConsumerResources() : state_(std::make_shared<State>()) {}
ConsumerResources::~ConsumerResources() = default;
namespace {
using namespace support;
// Tracks the full conservative variable-data estimate for each retained projection.
ByteBudget& projection_budget() {
    static ByteBudget budget;
    return budget;
}
std::size_t projection_charge(const Desired& value) {
    std::size_t bytes = sizeof(Desired) + 64;
    if (std::holds_alternative<Site>(value.projection.payload)) {
        return bytes + 704; // All three site strings including capacity and terminators.
    }
    const auto& network = *ethernet(value.projection);
    if (std::holds_alternative<NetworkV2>(value.projection.payload)) { bytes += config::network_document_max_bytes; }
    return bytes + network.ports.capacity() * sizeof(Ethernet) + network.ports.size() * 420U;
}
struct Stored {
    transport::Credit credit;
    Desired value;
    Stored(Desired&& in, std::size_t size) : credit(projection_budget(), size * 2, true), value(std::move(in)) {}
};
bool usable(const OwnerStatus& value) {
    return value.lifecycle == Lifecycle::running && value.readiness == Readiness::ready && value.current.has_value();
}
}
class ConfigConsumer::Impl {
public:
    explicit Impl(ConsumerOptions value)
        : options(std::move(value)), resources(options.resources ? options.resources->state_ : std::make_shared<ConsumerResources::State>()),
          clock(options.connection.clock), client(connection_options(options)) {
        bool expected = false;
        if (!resources->attached.compare_exchange_strong(expected, true)) { throw std::runtime_error("manager_config_consumer_attached"); }
        try { thread = std::jthread([this](std::stop_token stop) { run(stop); }); }
        catch (...) { resources->attached = false; throw; }
    }
    ~Impl() { stop(); }
    void stop() noexcept {
        thread.request_stop(); wake.notify_all();
        if (thread.joinable()) {
            thread.join();
            client.stop();
            invalidate(ConsumerState::stopped);
            resources->attached = false;
        }
    }
    ConsumerView view() {
        std::shared_ptr<const Desired> pinned;
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            const auto now = clock.check();
            std::lock_guard lock(mutex);
            if (state != ConsumerState::observing) { return {state, {}}; }
            if (!now) { return {ConsumerState::desynced, {}}; }
            // The poll worker may have admitted a newer sample while the getter was sampling.
            if (*now < observed_at) { continue; }
            if (*now - observed_at >= 1'500'000'000LL - limits::age_guard_ns) {
                return {ConsumerState::desynced, {}};
            }
            pinned = current;
            break;
        }
        if (!pinned) { return {ConsumerState::desynced, {}}; }
        auto used = resources->views.load();
        do {
            if (used >= 4) { return {ConsumerState::observing, {}}; }
        } while (!resources->views.compare_exchange_weak(used, used + 1));
        const auto* raw = pinned.get();
        ConfigViewLease lease;
        lease.value_ = std::shared_ptr<const Desired>(raw, [retained = std::move(pinned), pool = resources](const Desired*) mutable {
            retained.reset();
            pool->views.fetch_sub(1);
        });
        return {ConsumerState::observing, std::move(lease)};
    }

private:
    ConsumerOptions options;
    std::shared_ptr<ConsumerResources::State> resources;
    transport::Clock clock;
    Client client;
    std::mutex mutex;
    std::condition_variable wake;
    std::shared_ptr<const Desired> current;
    ConsumerState state{ConsumerState::bootstrapping};
    std::int64_t observed_at{};
    std::jthread thread;

    static ClientOptions connection_options(const ConsumerOptions& value) {
        if (value.ethernet_ids.size() > 64 || (value.projection != ProjectionKind::site && value.projection != ProjectionKind::network)) {
            throw std::invalid_argument("manager_config_consumer_options");
        }
        auto options = value.connection;
        for (const auto feature : {features[0], value.projection == ProjectionKind::site ? features[1] : features[2]}) {
            if (std::find(options.required_features.begin(), options.required_features.end(), feature) == options.required_features.end()) {
                options.required_features.emplace_back(feature);
            }
        }
        return options;
    }
    void invalidate(ConsumerState next) {
        std::lock_guard lock(mutex);
        current.reset(); state = next;
    }
    void run(std::stop_token stop) noexcept {
        std::optional<Uuid> server;
        std::optional<OwnerStatus> last;
        try {
            while (!stop.stop_requested()) {
                const auto next = Steady::now() + 750ms;
                auto reply = client.call(GetOwnerStatus{}, Steady::now() + 500ms, true);
                const auto received = clock.check();
                const auto* stamp = reply.value ? std::get_if<OwnerStatus>(&reply.value->payload) : nullptr;
                if (!received) { invalidate(ConsumerState::desynced); break; }
                if (!stamp) {
                    if (reply.value && std::holds_alternative<Unavailable>(reply.value->payload)) {
                        invalidate(ConsumerState::maintenance);
                    } else if (reply.value && std::holds_alternative<Error>(reply.value->payload)) {
                        const auto code = std::get<Error>(reply.value->payload).code;
                        invalidate(code == ErrorCode::unsupported_feature || code == ErrorCode::unsupported_version ||
                            code == ErrorCode::forbidden ? ConsumerState::unsupported : ConsumerState::desynced);
                    } else if (reply.error == CodecError::unsupported_feature || reply.error == CodecError::unsupported_version) {
                        invalidate(ConsumerState::unsupported);
                    } else {
                        std::lock_guard lock(mutex);
                        if (!current || *received - observed_at >= 1'500'000'000LL - limits::age_guard_ns) {
                            current.reset(); state = ConsumerState::desynced;
                        }
                    }
                } else if (!usable(*stamp)) {
                    invalidate(ConsumerState::maintenance);
                } else {
                    const auto id = reply.value->header.server_instance;
                    const bool same_owner = id == server && last && last->instance == stamp->instance;
                    if (same_owner && stamp->revision < last->revision) {
                        invalidate(ConsumerState::desynced);
                    } else {
                        bool have;
                        {
                            std::lock_guard lock(mutex);
                            have = same_owner && current && current->owner.current == stamp->current;
                            if (have) { observed_at = *received; state = ConsumerState::observing; }
                        }
                        if (!have) {
                            invalidate(ConsumerState::bootstrapping);
                            auto answer = client.call(GetDesired{options.projection, stamp->current}, Steady::now() + 500ms, true);
                            auto* desired = answer.value ? std::get_if<Desired>(&answer.value->payload) : nullptr;
                            const auto observed = clock.check();
                            if (observed && desired && answer.value->header.server_instance == id && desired->owner.instance == stamp->instance &&
                                desired->owner.revision >= stamp->revision && desired->owner.current == stamp->current &&
                                kind(desired->projection) == options.projection &&
                                matches_inventory(desired->projection, options.hardware, options.ethernet_ids)) {
                                auto stored = std::make_shared<Stored>(std::move(*desired), projection_charge(*desired));
                                if (stored->credit) {
                                    const auto* view = &stored->value;
                                    std::lock_guard lock(mutex);
                                    current = std::shared_ptr<const Desired>(std::move(stored), view);
                                    state = ConsumerState::observing; observed_at = *observed;
                                }
                            } else { invalidate(ConsumerState::desynced); }
                        }
                        server = id;
                        last = *stamp;
                    }
                }
                std::unique_lock lock(mutex);
                wake.wait_until(lock, next, [&] { return stop.stop_requested(); });
            }
        } catch (...) { invalidate(ConsumerState::desynced); }
        if (stop.stop_requested()) { invalidate(ConsumerState::stopped); }
    }
};
ConfigConsumer::ConfigConsumer(ConsumerOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
ConfigConsumer::~ConfigConsumer() = default;
ConsumerView ConfigConsumer::view() { return impl_->view(); }
void ConfigConsumer::stop() noexcept { impl_->stop(); }
}
