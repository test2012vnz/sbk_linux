#include <sbk_edge/runtime/polling_apply.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <algorithm>
#include <stdexcept>

namespace sbk::edge::runtime {
namespace {
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
mc::ClientOptions options(mc::ClientOptions value, config::PollingFormat format) {
    value.offer_polling = true;
    value.required_features.emplace_back(mc::polling_v1);
    if (format == config::PollingFormat::v2_lab) {
        value.offer_polling_v2 = true;
        value.required_features.emplace_back(mc::polling_v2);
    }
    return value;
}
bool matches(const ipc::ProfileHash& hash, const domain::HardwareProfile& hardware) {
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (const auto byte : hash) { hex.push_back(digits[byte >> 4U]); hex.push_back(digits[byte & 15U]); }
    return hex == hardware.sha256();
}
}
class PollingApply::Impl {
public:
    std::shared_ptr<const domain::HardwareProfile> hardware;
    domain::RuntimeEpoch epoch;
    std::shared_ptr<const config::PollingProfileCatalog> catalog;
    std::vector<config::PollingPortBinding> bindings;
    const config::PollingFormat format;
    mc::Client client;
    DevicePolling::SnapshotSink snapshot_sink;
    std::unique_ptr<DevicePolling> polling;
    std::optional<mc::Version> active;
    std::optional<mc::Version> desired;
    std::optional<mc::DeliveryKey> handled;
    std::optional<mc::PollingConfig> target;
    std::optional<mc::SubmitReceipt> receipt;
    Clock::time_point due{};
    Report state;
    Clock::time_point last_response{}, last_config{};
    bool authority_current{}, acknowledged{};

    Impl(std::shared_ptr<const domain::HardwareProfile> hw, domain::RuntimeEpoch instance,
        std::shared_ptr<const config::PollingProfileCatalog> profiles, std::vector<config::PollingPortBinding> ports,
        mc::ClientOptions connection, config::PollingFormat selected, DevicePolling::SnapshotSink sink)
        : hardware(std::move(hw)), epoch(instance), catalog(std::move(profiles)), bindings(std::move(ports)),
          format(selected), client(options(std::move(connection), selected)), snapshot_sink(std::move(sink)) {}

    void open(const mc::PollingConfig& config, EvnTelemetrySlot& slot) {
        if (!matches(config.hardware, *hardware) || config.key.version.binding != config::polling_binding(format)) {
            throw std::runtime_error("polling_hardware_or_binding_mismatch");
        }
        const auto resolved = config::resolve_polling_document(config.document, *hardware, *catalog, bindings, config.key.version.revision, format);
        slot.clear();
        polling.reset();
        polling = std::make_unique<DevicePolling>(*hardware, epoch, std::string_view(resolved), *catalog, format, snapshot_sink);
        active = config.key.version;
        state.active_revision = active->revision;
        state.config_epoch = active->epoch;
        state.config_generation = active->generation;
    }
    bool apply(EvnTelemetrySlot& slot) {
        if (active == target->key.version && polling && !polling->report().failed) { return true; }
        try { open(*target, slot); return true; }
        catch (const std::exception&) {
            ++state.failures;
            if (!polling) {
                const auto result = client.call(mc::GetPollingConfig{epoch.bytes, true}, Clock::now() + 500ms);
                if (result.value) { last_response = Clock::now(); }
                if (result.value) {
                    if (const auto* confirmed = std::get_if<mc::PollingConfig>(&result.value->payload)) {
                        try { open(*confirmed, slot); ++state.recoveries; }
                        catch (const std::exception&) { slot.clear(); polling.reset(); active.reset(); state.active_revision = 0; }
                    }
                }
            }
            return false;
        }
    }
    bool retire_expired(EvnTelemetrySlot& slot) {
        if (!receipt || std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count() < receipt->key.deadline_ns) {
            return false;
        }
        slot.clear(); polling.reset(); active.reset(); receipt.reset(); target.reset();
        state.active_revision = 0;
        state.restart_required = true;
        return true;
    }
    void tick(EvnTelemetrySlot& slot) {
        if (polling) { (void)polling->capture(slot); state.worker_failed = polling->report().failed; }
        if (Clock::now() < due || state.restart_required) { return; }
        due = Clock::now() + (receipt ? 100ms : 500ms);
        if (receipt) {
            if (retire_expired(slot)) { return; }
            const auto result = client.call(mc::SubmitPollingReceipt{*receipt}, Clock::now() + 500ms);
            if (result.value) { last_response = Clock::now(); }
            if (retire_expired(slot)) { return; }
            if (!result.value) { return; }
            if (const auto* ack = std::get_if<mc::PollingReceiptAck>(&result.value->payload)) {
                if (ack->receipt != *receipt) { return; }
                if (receipt->outcome == mc::Outcome::accepted) {
                    const auto success = apply(slot);
                    receipt = mc::SubmitReceipt{target->key, 2, success ? mc::Outcome::applied : mc::Outcome::failed};
                } else {
                    handled = target->key;
                    acknowledged = receipt->outcome == mc::Outcome::applied;
                    if (acknowledged) { ++state.applied; }
                    receipt.reset(); target.reset();
                }
            } else { receipt.reset(); target.reset(); }
            return;
        }
        const auto result = client.call(mc::GetPollingConfig{epoch.bytes, false}, Clock::now() + 500ms);
        authority_current = false;
        if (!result.value) { return; }
        last_response = Clock::now();
        const auto* config = std::get_if<mc::PollingConfig>(&result.value->payload);
        if (!config || config->key.version.binding != config::polling_binding(format)) { return; }
        desired = config->key.version; last_config = Clock::now(); authority_current = true;
        state.desired_revision = config->key.version.revision;
        if (handled && *handled == config->key) { return; }
        acknowledged = false;
        if (active && *active != config->key.version) {
            slot.clear(); polling.reset(); state.restart_required = true; return;
        }
        target = *config;
        receipt = mc::SubmitReceipt{config->key, 1, mc::Outcome::accepted};
    }
    Report report() const noexcept {
        auto result = state;
        const auto now = Clock::now();
        result.manager_connected = last_response != Clock::time_point{} && now - last_response <= 2s;
        result.polling_running = polling && !state.worker_failed && !state.restart_required;
        result.config_current = result.manager_connected && result.polling_running && acknowledged && authority_current &&
            now - last_config <= 2s && active && desired && *active == *desired && !receipt;
        return result;
    }
};
PollingApply::PollingApply(std::shared_ptr<const domain::HardwareProfile> hardware, domain::RuntimeEpoch epoch,
    std::shared_ptr<const config::PollingProfileCatalog> catalog, std::vector<config::PollingPortBinding> bindings,
    mc::ClientOptions options, config::PollingFormat format, DevicePolling::SnapshotSink sink)
    : impl_(std::make_unique<Impl>(std::move(hardware), epoch, std::move(catalog), std::move(bindings), std::move(options),
        format, std::move(sink))) {}
PollingApply::~PollingApply() = default;
void PollingApply::tick(EvnTelemetrySlot& slot) { impl_->tick(slot); }
void PollingApply::stop(EvnTelemetrySlot& slot) noexcept { slot.clear(); impl_->polling.reset(); impl_->client.stop(); }
PollingApply::Report PollingApply::report() const noexcept { return impl_->report(); }
std::vector<DevicePolling::Observation> PollingApply::lab_observations() const {
    return impl_->polling ? impl_->polling->lab_observations() : std::vector<DevicePolling::Observation>{};
}
}  // namespace sbk::edge::runtime
