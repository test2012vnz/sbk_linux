#include <sbk_edge/ipc/manager_config/consumer.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/manager/config_catalog_ipc.hpp>
#include <sbk_edge/manager/config_branch_ipc.hpp>
#include <sbk_edge/manager/archive_catalog_ipc.hpp>
#include <sbk_edge/manager/polling_owner.hpp>
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
#include <sbk_edge/manager/confirmed_journal_service.hpp>
#include <sbk_edge/manager/config_apply_alarm_source.hpp>
#include <sbk_edge/manager/journal_completion_observer.hpp>
#include <sbk_edge/manager/journal_reset_participant.hpp>
#include "observability/journal_reset_lab.hpp"
#endif
#include <sbk_edge/ipc/query.hpp>
#ifdef SBK_EDGE_ENABLE_MX05_LAB
#include <sbk_edge/manager/mx05_alarm_ipc.hpp>
#include <sbk_edge/manager/mx05_alarm_service.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>
#endif
#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/platform/linux/config_branch_reader_note.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include "manager/owner_fixture.hpp"
#include "development_reset.hpp"
#include "time_owner.hpp"
#include <sbk_edge/config/startup_metadata.hpp>
#include "time_policy_development.hpp"
#include "config_branch_foreground.hpp"
#include "wan_workflow.hpp"
#ifdef SBK_EDGE_HORUS_WAN_BENCH
#include "production_config_entry.hpp"
#endif
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
#include <sbk_edge/manager/history_ingest.hpp>
#endif
#include <iostream>
#include <sys/stat.h>
#include <poll.h>
#include <unistd.h>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;
namespace branch_startup = development::branch_foreground;
namespace native = platform::linux;
[[gnu::used, gnu::retain, gnu::section(".note.sbk.edge.config-branch"), gnu::aligned(4)]]
const auto config_branch_reader_note =
    native::make_sbk_edge_note(native::config_branch_reader_formats, native::config_branch_reader_note_type);
[[gnu::used, gnu::retain, gnu::section(".note.sbk.edge.installed-slot"), gnu::aligned(4)]]
const auto installed_slot_reader_note =
    native::make_sbk_edge_note(native::installed_slot_reader_formats, native::installed_slot_reader_note_type);
[[gnu::used, gnu::retain, gnu::section(".note.sbk.edge.branch-registry-v3"), gnu::aligned(4)]]
const auto branch_registry_v3_note =
    native::make_sbk_edge_note(native::config_branch_registry_v3_format, native::config_branch_registry_v3_note_type);
[[gnu::used, gnu::retain, gnu::section(".note.sbk.edge.branch-abandonment"), gnu::aligned(4)]]
const auto branch_abandonment_note =
    native::make_sbk_edge_note(native::branch_abandonment_reader_format, native::branch_abandonment_reader_note_type);
[[gnu::used, gnu::retain, gnu::section(".note.sbk.edge.horus-retained-evidence"), gnu::aligned(4)]]
const auto compact_horus_reader_note =
    native::make_sbk_edge_note(native::compact_horus_reader_format, native::compact_horus_reader_note_type);
constexpr auto status_reader = static_cast<unsigned>(mc::Role::status_reader);
constexpr auto site_reader = static_cast<unsigned>(mc::Role::site_reader);
constexpr auto network_owner = static_cast<unsigned>(mc::Role::network_owner);
void emit(const Json& value) { std::cout << value.dump() << std::endl; }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
std::int64_t mx05_ms(Clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}
Json mx05_occurrence(const observability::AlarmOccurrence& occurrence) {
    Json acknowledgment = nullptr;
    if (occurrence.acknowledgment) {
        acknowledgment = {{"actor", occurrence.acknowledgment->actor},
            {"mono_ms", occurrence.acknowledgment->acknowledged_mono_ms}};
    }
    return {{"id", occurrence.id}, {"rule_id", occurrence.rule}, {"rule_revision", occurrence.rule_revision},
        {"raised_mono_ms", occurrence.raised_mono_ms}, {"ack", std::move(acknowledgment)}};
}
const char* mx05_change(observability::AlarmChange change) {
    switch (change) {
        case observability::AlarmChange::raised: return "raised";
        case observability::AlarmChange::acknowledged: return "acknowledged";
        case observability::AlarmChange::cleared: return "cleared";
        case observability::AlarmChange::rule_replaced: return "rule_replaced";
        case observability::AlarmChange::rule_removed: return "rule_removed";
    }
    return "unknown";
}
const char* mx05_result(Mx05CommandResult result) {
    switch (result) {
        case Mx05CommandResult::accepted: return "accepted";
        case Mx05CommandResult::already_acknowledged: return "already_acknowledged";
        case Mx05CommandResult::forbidden: return "forbidden";
        case Mx05CommandResult::stale_manager: return "stale_manager";
        case Mx05CommandResult::occurrence_not_active: return "occurrence_not_active";
        case Mx05CommandResult::deadline_expired: return "deadline_expired";
        case Mx05CommandResult::busy: return "busy";
        case Mx05CommandResult::stopped: return "stopped";
        case Mx05CommandResult::storage_unavailable: return "storage_unavailable";
    }
    return "unknown";
}
Json mx05_status(const Mx05AlarmView& view) {
    Json reading = nullptr;
    if (view.reading) {
        const auto& item = *view.reading;
        reading = {{"quality", "good"}, {"production_kw", item.kilowatts}, {"sequence", item.capture.sequence},
            {"runtime_epoch", ipc::development::health_identity(item.capture.scope.runtime_epoch.bytes)},
            {"site_revision", item.capture.scope.site_revision}, {"oldest_mono_ms", mx05_ms(item.oldest)},
            {"newest_mono_ms", mx05_ms(item.newest)}, {"captured_mono_ms", mx05_ms(item.capture.captured_at)}};
    }
    Json event = nullptr;
    if (view.last_event) {
        event = {{"change", mx05_change(view.last_event->change)}, {"occurrence", mx05_occurrence(view.last_event->occurrence)},
            {"confirmed_mono_ms", view.last_event->confirmed_mono_ms}};
    }
    return {{"event", "mx05_status"}, {"manager_epoch", ipc::development::health_identity(view.manager_epoch.bytes)},
        {"running", view.running}, {"maintenance", view.maintenance}, {"reading", std::move(reading)},
        {"active", view.active ? mx05_occurrence(*view.active) : Json(nullptr)}, {"last_event", std::move(event)},
        {"raised", view.raised}, {"acknowledged", view.acknowledged}, {"cleared", view.cleared},
        {"queue_depth", view.queue_depth}, {"queue_peak", view.queue_peak}};
}
std::unique_ptr<Mx05AlarmService> start_mx05(const Json& value) {
    const auto expected_fields = 5U + (value.contains("web_actors") ? 1U : 0U) + (value.contains("store") ? 1U : 0U);
    if (!value.is_object() || value.size() != expected_fields) {
        throw std::invalid_argument("mx05_settings");
    }
    const auto path = [&](const char* key) {
        auto result = std::filesystem::path(value.at(key).get<std::string>());
        if (!result.is_absolute() || result.native().find('\0') != std::string::npos) { throw std::invalid_argument("mx05_path"); }
        return result;
    };
    const auto& input_actor = value.at("actor");
    std::optional<observability::AlarmActorId> actor;
    if (!input_actor.is_null()) {
        if (!input_actor.is_number_unsigned() || input_actor == 0 || input_actor > UINT32_MAX) {
            throw std::invalid_argument("mx05_actor");
        }
        actor = input_actor.get<observability::AlarmActorId>();
    }
    platform::SteadyClock clock;
    const auto identity = native::LinuxRuntimeEpochProvider{}.create({clock, clock.now() + 500ms});
    if (!identity.successful()) { throw std::runtime_error("mx05_epoch"); }
    const auto store = value.contains("store") ? std::optional{path("store")} : std::nullopt;
    return std::make_unique<Mx05AlarmService>(*identity.epoch, actor, make_mx05_telemetry_poll({path("endpoint_directory"),
        path("secret_key_file"), path("public_key_file"), path("server_key_file"), {}, false,
        ipc::ResourceProfile::low_memory_256_mib, true}), store);
}
Mx05AlarmIpc::Actors mx05_actors(const Json& settings) {
    const auto& input = settings.at("web_actors");
    if (!input.is_object() || input.size() > 16) { throw std::invalid_argument("mx05_web_actors"); }
    Mx05AlarmIpc::Actors actors;
    for (const auto& [account, value] : input.items()) {
        if (!value.is_number_unsigned() || value == 0 || value > UINT32_MAX) {
            throw std::invalid_argument("mx05_web_actor");
        }
        actors.emplace(account, value.get<observability::AlarmActorId>());
    }
    return actors;
}
bool mx05_command(Mx05AlarmService& service, std::string_view command) {
    if (command == "mx05-status") { emit(mx05_status(service.view())); return true; }
    const bool ack = command.starts_with("mx05-ack ");
    const bool maintenance = command.starts_with("mx05-maintenance ");
    if (!ack && !maintenance) { return false; }
    const char* result = "invalid";
    try {
        const auto value = Json::parse(command.substr(ack ? 9 : 17));
        if (value.is_object() && value.size() == (ack ? 4 : 2) && value.at("budget_ms").is_number_unsigned() &&
            value.at("budget_ms") <= 1000) {
            const auto deadline = Clock::now() + std::chrono::milliseconds{value.at("budget_ms").get<unsigned>()};
            if (ack && value.at("manager_epoch").is_string() && value.at("rule_id").is_number_unsigned() &&
                value.at("rule_id") <= UINT32_MAX && value.at("occurrence_id").is_number_unsigned()) {
                const auto identity = service.view().manager_epoch;
                const auto expected = ipc::development::health_identity(identity.bytes);
                const auto supplied = value.at("manager_epoch") == expected ? identity : domain::RuntimeEpoch{};
                result = mx05_result(service.acknowledge({supplied, value.at("rule_id").get<observability::AlarmRuleId>(),
                    value.at("occurrence_id").get<observability::AlarmOccurrenceId>()}, deadline));
            } else if (maintenance && value.at("enabled").is_boolean()) {
                result = mx05_result(service.set_maintenance(value.at("enabled").get<bool>(), deadline));
            }
        }
    } catch (const Json::exception&) { /* Invalid LAB command remains an error response. */ }
    emit({{"event", ack ? "mx05_ack" : "mx05_maintenance"}, {"result", result}});
    return true;
}
#endif
ipc::ProfileHash hardware_digest(const Harness& h) {
    const auto digest = h.hardware->sha256();
    ipc::ProfileHash value{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        value[i] = static_cast<std::uint8_t>(std::stoul(digest.substr(i * 2, 2), nullptr, 16));
    }
    return value;
}
mc::ClientOptions options(const std::filesystem::path& directory, const std::filesystem::path& keys, std::string_view name) {
    return {directory, keys / (std::string(name) + ".secret"), keys / (std::string(name) + ".public"), keys / "server.public", {}, {}};
}
template<class T> T await(mc::Client& client, mc::Payload request) {
    const auto end = Clock::now() + 5s;
    do {
        auto response = client.call(request, Clock::now() + 500ms);
        if (response.value) {
            if (auto* result = std::get_if<T>(&response.value->payload)) { return std::move(*result); }
            if (const auto* e = std::get_if<mc::Error>(&response.value->payload);
                e && e->code != ipc::ErrorCode::busy && e->code != ipc::ErrorCode::server_changed) {
                throw std::runtime_error("manager_lab_rpc_rejected");
            }
        }
        std::this_thread::sleep_for(50ms);
    } while (Clock::now() < end);
    throw std::runtime_error("manager_lab_rpc_deadline");
}
struct PollingPaths {
    std::filesystem::path store, catalog, factory;
    config::PollingFormat format{config::PollingFormat::v1};
};
class PollingRouter final : public mc::Handler {
public:
    explicit PollingRouter(std::shared_ptr<mc::Handler> original) : original_(std::move(original)) {}
    void set(std::shared_ptr<PollingConfigOwner> owner) { polling_.store(std::move(owner)); }
    void set_time(std::shared_ptr<development::TimeOwner> owner) { time_.store(std::move(owner)); }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
    void set_alarms(std::shared_ptr<Mx05AlarmIpc> owner) { alarms_.store(std::move(owner)); }
#endif
    std::shared_ptr<PollingConfigOwner> polling() const { return polling_.load(); }
    std::optional<mc::Payload> handle(const mc::RequestContext& context, const mc::Payload& value) override {
#ifdef SBK_EDGE_ENABLE_MX05_LAB
        if (std::holds_alternative<mc::GetAlarmView>(value) || std::holds_alternative<mc::AlarmAckRequest>(value)) {
            const auto owner = alarms_.load();
            return owner ? owner->handle(context, value) : std::optional<mc::Payload>{mc::Error{ipc::ErrorCode::view_unavailable}};
        }
#endif
        if (std::holds_alternative<mc::GetTimeStatus>(value)) {
            const auto owner = time_.load(); const auto view = owner ? owner->view() : nullptr;
            return view ? mc::Payload{mc::TimeStatus{*view}} : mc::Payload{mc::Error{ipc::ErrorCode::view_unavailable}};
        }
        if (std::holds_alternative<mc::GetPollingConfig>(value) || std::holds_alternative<mc::SubmitPollingReceipt>(value)) {
            const auto owner = polling_.load();
            return owner ? owner->handle(context, value) : std::optional<mc::Payload>{mc::Error{ipc::ErrorCode::view_unavailable}};
        }
        return original_->handle(context, value);
    }
    void tick(std::int64_t now) override {
        original_->tick(now);
        if (const auto owner = polling_.load()) { owner->tick(now); }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
        if (const auto owner = alarms_.load()) { owner->tick(now); }
#endif
    }
    void closed() noexcept override {
        original_->closed();
        if (const auto owner = polling_.load()) { owner->closed(); }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
        if (const auto owner = alarms_.load()) { owner->closed(); }
#endif
    }
private:
    std::shared_ptr<mc::Handler> original_;
    std::atomic<std::shared_ptr<PollingConfigOwner>> polling_;
    std::atomic<std::shared_ptr<development::TimeOwner>> time_;
#ifdef SBK_EDGE_ENABLE_MX05_LAB
    std::atomic<std::shared_ptr<Mx05AlarmIpc>> alarms_;
#endif
};
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
class HistoryJournalObserver final : public OwnerCompletionObserver {
public:
    const std::shared_ptr<std::atomic<std::uint64_t>> revision = std::make_shared<std::atomic<std::uint64_t>>(0);

    void observe(const OwnerResult& result) noexcept override {
        if (result.action == OwnerAction::confirm && result.outcome == OwnerOutcome::saved &&
            result.store_outcome == storage::StoreOutcome::saved && result.store_state == storage::StoreState::ready &&
            result.version) {
            std::uint64_t empty = 0;
            (void)revision->compare_exchange_strong(empty, result.version->revision);
        }
    }
};
#endif
void serve(const std::filesystem::path& directory, const std::filesystem::path& keys, const std::filesystem::path& root,
           const std::filesystem::path& network_fixture = {}, const std::filesystem::path& fixtures = {},
           bool v2 = false, ipc::ResourceProfile profile = ipc::ResourceProfile::standard,
           std::optional<PollingPaths> polling_paths = {}, bool foreground = false, const std::filesystem::path& maintenance_file = {},
           bool health_reporting = false, const std::filesystem::path& time_policy = {}, bool catalog_ipc = false,
           const std::filesystem::path& archive_connector = {}, std::optional<development::time_deployment::Paths> time_paths = {},
           std::optional<config::StartupMetadata> startup = {}, std::optional<branch_startup::Handoff> branch_handoff = {},
           std::optional<branch_startup::RootHandoff> branch_root = {}, const std::filesystem::path& op02_directory = {},
           const std::filesystem::path& op02_cut_directory = {}, const Json& mx05_settings = nullptr,
           const std::filesystem::path& network_reader_key = {}, const std::filesystem::path& wan_key = {},
           const std::filesystem::path& wan_journal = {}, bool wan_schema2 = false, const Json& storage_media = nullptr) {
#ifdef SBK_EDGE_ENABLE_MX05_LAB
    std::shared_ptr<Mx05AlarmService> mx05;
    if (!mx05_settings.is_null() && (!foreground || !polling_paths || branch_handoff || branch_root)) {
        throw std::invalid_argument("mx05_lab_scope");
    }
#else
    if (!mx05_settings.is_null()) { throw std::invalid_argument("mx05_lab_disabled"); }
#endif
    const bool polling_v2 = polling_paths && polling_paths->format == config::PollingFormat::v2_lab;
    if (polling_v2 && (!foreground || branch_handoff || branch_root || !maintenance_file.empty() || catalog_ipc ||
        !polling_paths->store.is_absolute() || polling_paths->store.filename() != "polling-v2")) {
        throw std::invalid_argument("manager_polling_v2_lab_scope");
    }
    std::unique_ptr<platform::linux::ProcessSignalBridge> signals;
    if (foreground) { signals = std::make_unique<platform::linux::ProcessSignalBridge>(); }
    std::shared_ptr<OwnerCompletionObserver> completion_observer;
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
    std::shared_ptr<HistoryJournalObserver> history_journal;
    if (!storage_media.is_null()) {
        history_journal = std::make_shared<HistoryJournalObserver>();
        completion_observer = history_journal;
    }
#endif
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
    std::shared_ptr<ConfirmedJournalService> op02;
    std::shared_ptr<JournalCompletionObserver> op02_observer;
    std::shared_ptr<JournalResetParticipant> op02_reset;
    if (!op02_directory.empty()) {
        if (!op02_directory.is_absolute()) { throw std::invalid_argument("manager_op02_directory"); }
        if (!maintenance_file.empty() && polling_paths) {
            op02_reset = development::make_journal_reset_lab(op02_directory, op02_cut_directory);
        } else {
            op02 = std::make_shared<ConfirmedJournalService>();
            (void)op02->start(op02_directory);
        }
    }
    const auto op02_service = [&] { return op02_reset ? op02_reset->service() : op02; };
#else
    if (!op02_directory.empty() || !op02_cut_directory.empty()) { throw std::invalid_argument("manager_op02_disabled"); }
#endif
    const auto capacity = profile == ipc::ResourceProfile::low_memory_256_mib
        ? config::HardwareCapacityProfile::low_memory_256_mib : config::HardwareCapacityProfile::standard;
    auto h = fixtures.empty() ? std::make_shared<Harness>(root) : std::make_shared<Harness>(root, fixtures, capacity);
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
    if (op02 || op02_reset) { h->authority->confirm_allowed.store(true); }
#endif
    std::optional<ConfigBranchStartupResult> selected;
    if (branch_handoff) {
        selected = branch_startup::open(std::move(*branch_handoff), h->hardware->sha256());
        h->branches = selected->branches;
#ifdef SBK_EDGE_HORUS_WAN_BENCH
        // The retained release can read either schema. Writes still need the managed entry and Root lease.
        h->allow_network_v2_lab = true;
#endif
    }
    std::shared_ptr<manager::linux::ConfigBranchBrokerAuthority> broker_authority;
    if (branch_root) {
        branch_startup::require(selected.has_value(),"manager_branch_writer_requires_native_startup");
        broker_authority=std::make_shared<manager::linux::ConfigBranchBrokerAuthority>(
            branch_root->principal,branch_root->actor,h->authority);
    }
    if (!network_fixture.empty()) { h->network = Json::parse(file_test::get(network_fixture)); }
    if (v2) {
        h->network = Json::parse(file_test::get(fixtures / "network-enabled.json"));
        h->allow_network_v2_lab = true;
        h->authority->network_v2_compatible.store(true);
        h->authority->network_recovery_allowed.store(true);
        h->authority->confirm_allowed.store(true);
    }
    if (wan_schema2) {
        if (wan_key.empty() || wan_journal.empty() || h->network.value("schema_version", 0) != 2) {
            throw std::invalid_argument("manager_wan_schema2_scope");
        }
        h->allow_network_v2_lab = true;
        h->authority->network_v2_compatible.store(true);
        if (!foreground) { h->authority->confirm_allowed.store(true); }
    }
    h->real_identities = true;
    std::shared_ptr<WanWorkflow> wan;
    if (!wan_key.empty() || !wan_journal.empty()) {
        if (!wan_key.is_absolute() || !wan_journal.is_absolute() || !network_reader_key.is_absolute() ||
            wan_key.native().find('\0') != std::string::npos || wan_journal.native().find('\0') != std::string::npos ||
            selected || branch_root || v2 || polling_v2) { throw std::invalid_argument("manager_wan_scope"); }
        wan = std::make_shared<WanWorkflow>(wan_journal, h->authority, h->hardware, admin(), peer(Participant::site), wan_schema2);
    }
    const auto owner_ready = std::make_shared<std::atomic_bool>(false);
    auto adapter = make_config_ipc_adapter({[h, owner_ready] {
        return owner_ready->load() ? std::shared_ptr<ConfigOwner>(h, h->owner.get()) : std::shared_ptr<ConfigOwner>{};
    }, h->hardware,
        [](std::string_view principal, OwnerAction action) -> std::optional<AuthContext> {
            if (action == OwnerAction::read_view &&
                (principal == "observer" || principal == "network" || principal == "network-web" || principal == "wan-web")) { return admin(); }
            if (principal != "network") { return {}; }
            if (action == OwnerAction::register_session || action == OwnerAction::revoke_session) { return admin(); }
            if (action == OwnerAction::take_apply || action == OwnerAction::receive_receipt) { return peer(Participant::network); }
            return {};
        },
        [wan](auto sample) { if (wan) { wan->observe(std::move(sample)); } },
        [wan](const mc::WanOperationRequest& value, Clock::time_point deadline) -> std::optional<mc::Payload> {
            if (!wan) { return mc::Error{ipc::ErrorCode::unsupported_operation}; }
            return wan->request(value, deadline);
        }});
    std::shared_ptr<PollingConfigOwner> polling;
    std::shared_ptr<PollingRouter> router;
    std::shared_ptr<development::GatewayResetEnvironment> reset_environment;
    std::shared_ptr<development::TimeOwner> time_owner;
    mc::ServerOptions server_options{directory, keys / "server.secret", {{keys / "observer.public", "observer", status_reader | site_reader},
        {keys / "network.public", "network", status_reader | network_owner}}, adapter, {}, "manager-lab", {}, profile};
    if (!network_reader_key.empty()) {
        if (!network_reader_key.is_absolute() || network_reader_key.native().find('\0') != std::string::npos) {
            throw std::invalid_argument("manager_network_reader_key");
        }
        server_options.peers.push_back({network_reader_key, "network-web", static_cast<unsigned>(mc::Role::network_reader)});
        server_options.enable_network_observation = true;
    }
    if (wan) {
        server_options.peers.push_back({wan_key, "wan-web", static_cast<unsigned>(mc::Role::wan_writer)});
        server_options.enable_wan_operation = true;
        server_options.enable_network_policy_proof = wan_schema2;
    }
    if (polling_paths) {
        router = std::make_shared<PollingRouter>(adapter);
        server_options.handler = router;
        server_options.enable_polling = true;
        server_options.require_polling_v2 = polling_v2;
        server_options.peers.push_back({keys / "runtime.public", "runtime", static_cast<unsigned>(mc::Role::runtime_owner)});
    }
    if (!time_policy.empty() || time_paths) {
        if (!time_policy.empty() && time_paths) { throw std::invalid_argument("manager_time_input"); }
        time_owner = time_paths ? development::time_deployment::make_owner(std::move(*time_paths), h->hardware) :
            std::make_shared<development::TimeOwner>(time_policy, *h->hardware);
        if (!router) { router = std::make_shared<PollingRouter>(adapter); server_options.handler = router; }
        router->set_time(time_owner); server_options.enable_time = true;
        server_options.peers.push_back({keys / "time-reader.public", "time-reader", static_cast<unsigned>(mc::Role::time_reader)});
    }
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
    if (op02 || op02_reset) {
        const auto clock = time_owner
            ? JournalCompletionObserver::ClockSource{std::shared_ptr<const development::TimeOwner>{time_owner}}
            : JournalCompletionObserver::ClockSource{TrustLabVmClock{}};
        op02_observer = op02_reset ? std::make_shared<JournalCompletionObserver>(op02_reset, clock)
            : std::make_shared<JournalCompletionObserver>(op02, clock);
        completion_observer = op02_observer;
    }
#endif
    if (catalog_ipc) {
        if (!router || !polling_paths) { throw std::runtime_error("manager_catalog_requires_polling"); }
        ConfigCatalogIpcOptions catalog_options{[h, owner_ready] {
            return owner_ready->load() ? std::shared_ptr<ConfigOwner>(h, h->owner.get()) : std::shared_ptr<ConfigOwner>{};
        }, [router] { return router->polling(); },
            [](std::string_view principal, mc::CatalogOwner) -> std::optional<AuthContext> {
                return principal == "catalog" ? std::optional(admin()) : std::nullopt; // Explicit LAB authority only.
            }, h->hardware, server_options.handler};
        if (time_paths) {
            catalog_options.time = [time_owner] { return time_owner; };
            const auto lease = development::time_deployment::admission();
            catalog_options.authorize_time = [lease](std::string_view principal) -> std::shared_ptr<const AdmissionLease> {
                return principal == "catalog" ? lease : nullptr; // Trusted LAB composition only.
            };
            server_options.enable_time_policy_catalog = true;
        }
        server_options.handler = make_config_catalog_ipc_adapter(std::move(catalog_options));
        server_options.enable_config_catalog = true;
        server_options.enable_storage_inventory = true;
        server_options.peers.push_back({keys / "catalog.public", "catalog", static_cast<unsigned>(mc::Role::catalog_reader)});
    }
    if (!archive_connector.empty()) {
        if (!archive_connector.is_absolute() || archive_connector.native().find('\0') != std::string::npos || !catalog_ipc || !time_owner) { throw std::invalid_argument("archive_catalog_binding"); }
        const auto bytes = platform::read_regular_file(archive_connector, 8192);
        if (!bytes.successful()) { throw std::invalid_argument("archive_catalog_connector"); }
        const auto config = Json::parse(bytes.bytes);
        if (!config.at("schema_version").is_number_integer() || config.at("schema_version") != 1) { throw std::invalid_argument("archive_catalog_schema"); }
        const auto& listener = config.at("iec104"); const auto& identity = listener.at("archive").at("identity");
        if (!identity.is_array() || identity.size() != 16 || !listener.at("common_address").is_number_integer() ||
            listener.at("common_address") < 1 || listener.at("common_address") >= 65535) { throw std::invalid_argument("archive_catalog_station"); }
        ipc::Uuid station{};
        for (std::size_t i = 0; i < station.size(); ++i) {
            if (!identity[i].is_number_integer() || identity[i] < 0 || identity[i] > 255) { throw std::invalid_argument("archive_catalog_station"); }
            station[i] = identity[i].get<std::uint8_t>();
        }
        server_options.handler = make_archive_catalog_ipc_adapter({hardware_digest(*h), station, listener.at("common_address").get<std::uint32_t>(),
            "connector-catalog", [](std::string_view p) { return p == "connector-catalog"; },
            [](std::string_view p) { return p == "catalog"; }, {}, server_options.handler});
        server_options.enable_archive_catalog = true;
        server_options.peers.push_back({keys / "connector-catalog.public", "connector-catalog",
            static_cast<unsigned>(mc::Role::time_reader) | static_cast<unsigned>(mc::Role::archive_publisher)});
    }
    if (branch_root) {
        server_options.handler=make_config_branch_ipc_adapter({[h,owner_ready] {
            return owner_ready->load() ? std::shared_ptr<ConfigOwner>(h,h->owner.get()) : std::shared_ptr<ConfigOwner>{};
        },[principal=branch_root->principal,writer=branch_root->scope.has_value()](std::string_view name,OwnerAction action)->std::optional<AuthContext>{
            if(name=="root-branch"&&(writer||action==OwnerAction::query_branch_maintenance)){return principal;}
            if(!writer&&name=="root-prepared"&&action==OwnerAction::query_branch){return principal;}
            return {};
        },server_options.handler});
        server_options.enable_config_branches=true;
        server_options.enable_source_maintenance=true;
        const auto branch_role=static_cast<unsigned>(mc::Role::branch_operator);
        const auto maintenance_role=static_cast<unsigned>(mc::Role::source_maintenance_operator);
        server_options.peers.push_back({branch_root->peer_key,"root-branch",branch_role|maintenance_role});
        if(!branch_root->scope){server_options.peers.push_back({branch_root->prepared_peer_key,"root-prepared",branch_role});}
    }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
    const bool mx05_web = mx05_settings.contains("web_actors");
    if (mx05_web) {
        server_options.enable_mx05_alarms = true;
        server_options.peers.push_back({keys / "mx05-web.public", std::string(mx05_web_principal),
            static_cast<unsigned>(mc::Role::alarm_reader) | static_cast<unsigned>(mc::Role::alarm_acknowledger)});
    }
#endif
    mc::Server server(std::move(server_options));
    std::jthread root_worker;
    const auto start_server = [&server] {
        // Complete the socket-only umask window before starting store workers.
        struct RestoreMask { mode_t original; ~RestoreMask() { ::umask(original); } } mask{::umask(0177)};
        server.start();
    };
    if (!selected) { start_server(); }
    if (time_owner) { time_owner->start(); }
    if (polling_paths) {
        auto opened = platform::linux::open_durable_files(polling_paths->store);
        if (!opened.ok()) { throw std::runtime_error("manager_polling_store"); }
        storage::StoreLimits limits;
        limits.generation_bytes = config::polling_generation_max_bytes;
        // FileConfigStore writes indented JSON. The 16 KiB logical and IPC limits still apply.
        limits.document_bytes = polling_v2 ? limits.generation_bytes : config::polling_document_max_bytes;
        limits.quota_bytes = 2 * 1024 * 1024;
        limits.free_space_floor_bytes = 64 * 1024;
        limits.retained_generations = 4;
        limits.operation_records = 32;
        std::optional<std::string> factory;
        if (!polling_paths->factory.empty()) { factory = file_test::get(polling_paths->factory); }
        polling = std::make_shared<PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(std::move(opened.files), limits),
            h->hardware, std::make_shared<const config::PollingProfileCatalog>(polling_paths->catalog), std::move(factory),
            !maintenance_file.empty() && std::filesystem::exists(maintenance_file), polling_paths->format);
        router->set(polling);
        if (!maintenance_file.empty()) {
            auto site = h->site; site["site_id"] = nullptr;
            const auto site_text = site.dump(), network_text = h->network.dump();
            const std::array inputs{config::SiteConfigInput{"site.json", site_text}, config::SiteConfigInput{"network.json", network_text}};
            const auto defaults = config::SiteConfigLoader{}.load(inputs, h->hardware);
            if (!defaults.valid()) { throw std::runtime_error("manager_reset_defaults"); }
            reset_environment = std::make_shared<development::GatewayResetEnvironment>(polling, defaults.bundle, maintenance_file
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
                , op02_reset
#endif
            );
            h->reset_environment = reset_environment;
        }
    }
    if (selected) {
        branch_startup::require(selected->authority->valid(), "manager_branch_handoff_expired");
        h->make_owner(std::move(selected->store), selected->version->binding_id, broker_authority, completion_observer);
    } else {
        h->make_owner({}, "local", wan ? wan->authority() : nullptr, completion_observer);
        owner_ready->store(true);
    }
    h->start();
    const auto startup_deadline = Clock::now() + 2s;
    auto initial = h->view();
    while (!initial.lease && Clock::now() < startup_deadline) {
        std::this_thread::sleep_for(1ms);
        initial = h->view();
    }
    if (!initial.lease) { throw std::runtime_error("manager_lab_owner_view"); }
    const auto readiness = initial.lease.view().status().readiness;
    if (selected) {
        const auto& view = initial.lease.view();
        branch_startup::require(view.authoritative() && view.version() && *view.version() == *selected->version &&
            selected->authority->valid(), "manager_branch_owner_handoff");
    }
    initial = {};
    if (selected) {
        selected->authority.reset();
        owner_ready->store(true);
        start_server();
    } else if (readiness == ConfigReadiness::uninitialized && h->provision().outcome != OwnerOutcome::saved) {
        throw std::runtime_error("manager_lab_provision");
    }
    if (reset_environment && h->status().reset.phase != ResetRunPhase::idle && h->status().reset.phase != ResetRunPhase::completed) {
        const auto until = Clock::now() + 15s;
        while (h->status().reset.phase != ResetRunPhase::completed && Clock::now() < until) { std::this_thread::sleep_for(10ms); }
        if (h->status().reset.phase != ResetRunPhase::completed) { throw std::runtime_error("manager_reset_pending"); }
    }
    if (reset_environment && reset_environment->refresh()) {
        const auto status = h->status().reset;
        const bool completed = reset_environment->completed_for(status);
        const bool aborted = reset_environment->aborted_for(status);
        if (completed || aborted) {
            polling->finish_attempt(completed ? ResetDisposition::completed : ResetDisposition::aborted_before_intent);
            const auto until = Clock::now() + 2s;
            while (!polling->current() && Clock::now() < until) { std::this_thread::sleep_for(1ms); }
            if (!polling->current()) { throw std::runtime_error("manager_polling_reset_publication"); }
            const auto current = polling->current();
            emit({{"event", "factory_reset"}, {"outcome", completed ? "completed" : "aborted"}, {"token", reset_environment->token()},
                {"site_epoch", h->version().config_epoch}, {"polling_epoch", current->version.config_epoch},
                {"polling_revision", current->version.revision}});
        }
    }
    const ParticipantSession local_site{Participant::site, id(700)};
    auto register_site = h->request(OwnerAction::register_session, 702); register_site.session = &local_site;
    if (h->call(register_site).outcome != OwnerOutcome::accepted) { throw std::runtime_error("manager_lab_site_session"); }
    if (wan) { wan->start(h->owner, local_site); }
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
    std::unique_ptr<HistoryIngest> history_ingest;
    if (!storage_media.is_null()) {
        const auto view = h->view();
        if (!view.lease || !view.lease.view().storage() || !view.lease.view().version() ||
            !storage_media.is_object() || storage_media.size() != 4 ||
            !storage_media.at("runtime_uid").is_number_unsigned()) {
            throw std::invalid_argument("manager_storage_media");
        }
        const auto physical = [&](config::StorageVolume volume) {
            const auto& entry = storage_media.at(volume == config::StorageVolume::sd_data ? "sd_data" : "emmc_userdata");
            if (!entry.is_object() || entry.size() != 2) { throw std::invalid_argument("manager_storage_volume"); }
            return platform::linux::VolumeLocation{branch_startup::path(entry.at("mount")),
                branch_startup::path(entry.at("device"))};
        };
        const auto policy = *view.lease.view().storage();
        const auto uid = storage_media.at("runtime_uid").get<std::uint64_t>();
        if (uid == 0 || uid >= std::numeric_limits<uid_t>::max() || !op02_directory.empty()) {
            throw std::invalid_argument("manager_storage_owner");
        }
        history_ingest = std::make_unique<HistoryIngest>(HistoryIngestOptions{
            branch_startup::path(storage_media.at("socket")), static_cast<uid_t>(uid), physical(policy.history),
            physical(policy.journal), view.lease.view().version()->store_id, history_clock, history_journal->revision});
    }
#else
    if (!storage_media.is_null()) { throw std::invalid_argument("manager_storage_disabled"); }
#endif
    Json listening{{"event", "listening"}};
    if (startup) { listening["startup"] = {{"schema_id", startup->schema_id}, {"schema_version", startup->schema_version}, {"sha256", startup->sha256}}; }
    if (selected) {
        const auto& version = *selected->version;
        listening["config_branch"] = {{"branch_id", selected->branch_id}, {"version", {
            {"store_id", version.store_id}, {"binding_id", version.binding_id}, {"config_epoch", version.config_epoch},
            {"revision", std::to_string(version.revision)}, {"generation_id", version.generation_id}}}};
    }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
    if (!mx05_settings.is_null()) { mx05 = start_mx05(mx05_settings); }
    if (mx05_web) { router->set_alarms(std::make_shared<Mx05AlarmIpc>(mx05, mx05_actors(mx05_settings))); }
#endif
    emit(std::move(listening));
    if (branch_root && branch_root->socket) {
        root_worker=std::jthread([handoff=std::move(*branch_root),broker_authority](std::stop_token stop) mutable {
            if(handoff.preflight_ready&&update::request_root_job_preflight(handoff.socket->get(),handoff.root,
                Clock::now()+30s,stop)!=update::RootJobBrokerError::none){return;}
            const auto deadline=Clock::now()+4s;
            const auto accepted=handoff.scope ? update::request_root_branch_write_lease(handoff.socket->get(),handoff.root,
                std::move(*handoff.scope),deadline,stop) : update::request_root_job_lease(handoff.socket->get(),handoff.root,
                handoff.activation_plan_sha256,deadline,stop);
            handoff.socket.reset();
            handoff.plan_input.reset();
            if (!accepted.lease) { return; }
            if (handoff.scope) { (void)broker_authority->attach(accepted.lease); return; }
            while (!stop.stop_requested() && accepted.lease->valid()) { std::this_thread::sleep_for(20ms); }
        });
    }
    std::string command;
    development::time_deployment::CommandInput input;
    bool input_closed = false;
    unsigned next_operation = v2 ? 800U + static_cast<unsigned>(h->version().revision % 1000U) * 1000U : 800U;
    auto health_due = Clock::now();
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
    auto alarm_due = Clock::now();
#endif
    std::uint64_t health_sequence{};
    for (;;) {
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        if (op02_observer && Clock::now() >= alarm_due) {
            try {
                const auto view = h->view();
                const auto* current = view.lease ? &view.lease.view() : nullptr;
                if (op02_reset && current) { op02_reset->admit_view(*current); }
                if (const auto journal = op02_service()) {
                    const auto clock = op02_observer->sample_clock();
                    const auto sample = ConfigApplyAlarmSource::capture(current ? &current->status() : nullptr,
                        current ? current->version() : nullptr, current && current->authoritative(),
                        clock.monotonic_ms, clock.utc_ms);
                    (void)journal->try_offer_alarm(sample);
                }
            } catch (...) {
                // Diagnostic projection cannot change ConfigOwner's outcome.
            }
            alarm_due = Clock::now() + 100ms;
        }
#endif
        if (foreground) {
            if (signals->cancellation().stop_requested()) { break; }
            if (health_reporting && Clock::now() >= health_due) {
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
                if (history_ingest) {
                    const auto status = history_ingest->status();
                    emit({{"event", "history_storage"}, {"online", status.online}, {"accepted", status.accepted},
                        {"dropped", status.dropped}, {"committed", status.committed}, {"gaps", status.gaps}});
                }
#endif
                bool owner_available{}, reset_idle{};
                std::string held_source_plan;
                std::string generation = "unavailable";
                Json site_scope = Json::object();
                {
                    const auto view = h->view();
                    if (view.lease) {
                        const auto& current = view.lease.view();
                        const auto& status = current.status();
                        owner_available = current.authoritative() && status.lifecycle == OwnerLifecycle::running &&
                            status.readiness == ConfigReadiness::ready && !status.worker_exited;
                        reset_idle = status.reset.phase == ResetRunPhase::idle || status.reset.phase == ResetRunPhase::completed;
                        if (current.authoritative() && status.lifecycle==OwnerLifecycle::running && !status.worker_exited &&
                            status.readiness==ConfigReadiness::maintenance && status.source_maintenance && reset_idle) {
                            held_source_plan=status.held_source_plan_sha256;
                        }
                        if (current.version()) {
                            const auto& version = *current.version();
                            generation = version.config_epoch + ":" + version.generation_id;
                            site_scope = {{"site_epoch", version.config_epoch}, {"site_generation", version.generation_id},
                                          {"site_revision", version.revision}};
                        }
                    }
                }
                const auto current = polling ? polling->current() : nullptr;
                if (current) { generation += ":" + current->version.config_epoch + ":" + current->version.generation_id; }
                Json checks{{"owner_available", owner_available}, {"polling_available", current != nullptr}, {"reset_idle", reset_idle}};
                Json scope = current ? Json{{"config_epoch", current->version.config_epoch}, {"config_generation", current->version.generation_id},
                                           {"revision", current->version.revision}} : Json::object();
                scope.update(site_scope);
                if (!held_source_plan.empty()) { scope["held_source_plan"] = std::move(held_source_plan); }
                scope["hardware_sha256"] = h->hardware->sha256();
                if (time_owner) {
                    const auto policy = time_owner->policy_status();
                    if (policy->managed) {
                        checks["time_policy_applied"] = policy->phase == development::TimePolicyPhase::ready && policy->applied_version == policy->persisted_version;
                        if (policy->applied_version) {
                            const auto& version = *policy->applied_version;
                            scope["time_policy_store"] = version.store_id; scope["time_policy_epoch"] = version.config_epoch;
                            scope["time_policy_generation"] = version.generation_id; scope["time_policy_revision"] = version.revision;
                        }
                        if (policy->persisted_version) { generation += ":" + policy->persisted_version->generation_id; }
                    }
                    const auto stamp = time_owner->view();
                    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
                    checks["time_valid"] = stamp && time::project_utc(*stamp, now_ms).has_value();
                    if (stamp) {
                        scope["time_epoch"] = stamp->epoch; scope["time_generation"] = stamp->generation;
                        generation += ":" + stamp->epoch + ":" + std::to_string(stamp->generation);
                    }
                }
                emit(ipc::development::health_report("manager", health_sequence, generation, std::move(checks), std::move(scope)));
                health_due = Clock::now() + 1s;
            }
            if (input_closed) { (void)::poll(nullptr, 0, 100); continue; }
        }
        const auto read = input.next(command, foreground || !op02_directory.empty() ? 100 : -1);
        if (read == development::time_deployment::CommandInput::Result::waiting) { continue; }
        if (read == development::time_deployment::CommandInput::Result::invalid) { throw std::invalid_argument("manager_lab_command"); }
        if (read == development::time_deployment::CommandInput::Result::eof) {
            if (foreground) { input_closed = true; continue; }
            break;
        }
        if (command == "quit") { break; }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
        if (mx05 && mx05_command(*mx05, command)) { continue; }
#endif
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        if (op02_observer && command == "op02-status") {
            const auto journal = op02_service();
            const auto state = journal ? journal->status() : JournalServiceStatus{};
            emit({{"event", "op02_status"}, {"state", static_cast<unsigned>(state.state)},
                  {"error", static_cast<unsigned>(state.error)}, {"written", state.written},
                  {"alarms_written", state.alarms_written}, {"alarm_coalesced", state.alarm_coalesced},
                  {"deferred", state.deferred}, {"dropped", state.dropped}, {"pending", state.pending}});
            continue;
        }
#endif
        if (time_owner) {
            if (auto response = development::time_deployment::command(*time_owner, command, signals ? signals->cancellation() : std::stop_token{})) {
                emit(*response); continue;
            }
        }
        if (time_owner && command.starts_with("time-fixture ")) {
            emit({{"event", "time_fixture"}, {"accepted", time_owner->fixture_command(command.substr(13))}});
            continue;
        }
        if (time_owner && command == "time-status") {
            const auto view = time_owner->view();
            emit({{"event", "time_status"}, {"status", view ? Json::parse(time::encode_snapshot(*view)) : Json(nullptr)},
                {"ipc_clock_failure", ipc::clock_failure_name(server.clock_failure())}});
            continue;
        }
        if (polling && command.starts_with("save-polling ")) {
            const auto request = Json::parse(command.substr(13));
            const auto current = polling->current();
            auto expected = current ? std::optional(current->version) : std::nullopt;
            if (expected && expected->revision != request.at("expected_revision").get<std::uint64_t>()) { --expected->revision; }
            const auto candidate = file_test::get(request.at("path").get<std::string>());
            const auto result = polling->save(candidate, expected).get();
            const auto updated = polling->current();
            Json response{{"event", "polling_saved"}, {"saved", result.outcome == storage::StoreOutcome::saved || result.outcome == storage::StoreOutcome::no_change},
                {"conflict", result.outcome == storage::StoreOutcome::conflict}, {"revision", updated ? updated->version.revision : 0}};
            if (polling_v2) {
                response["store_outcome"] = static_cast<unsigned>(result.outcome);
                response["file_error"] = static_cast<unsigned>(result.file_error);
            }
            emit(response);
        } else if (reset_environment && command == "factory-reset") {
            if (!reset_environment->refresh() || !reset_environment->reset_permitted()) { emit({{"event", "factory_reset"}, {"outcome", "denied"}}); continue; }
            const auto active = h->view();
            if (!active.lease || !active.lease.view().version()) {
                emit({{"event", "factory_reset"}, {"outcome", "pending"}, {"token", reset_environment->token()}}); continue;
            }
            const auto expected = *active.lease.view().version();
            const auto operation = *parse_owner_id(reset_environment->token());
            auto submitted = h->owner->factory_reset({admin(), operation, operation, &expected, Clock::now() + 10s});
            if (submitted.outcome != OwnerOutcome::accepted || !submitted.handle.wait_until(Clock::now() + 12s)) {
                emit({{"event", "factory_reset"}, {"outcome", "pending"}, {"token", reset_environment->token()}}); continue;
            }
            const auto result = *submitted.handle.result();
            if (result.outcome == OwnerOutcome::reset_completed) {
                const auto registered = h->call(register_site);
                if (registered.outcome != OwnerOutcome::accepted) { throw std::runtime_error("manager_reset_site_register"); }
                const auto until = Clock::now() + 2s;
                while (!polling->current() && Clock::now() < until) { std::this_thread::sleep_for(1ms); }
                if (!polling->current()) { throw std::runtime_error("manager_polling_reset_publication"); }
            }
            const auto current = polling->current();
            const auto view = h->view();
            emit({{"event", "factory_reset"}, {"outcome", result.outcome == OwnerOutcome::reset_completed ? "completed" :
                result.reset.phase == ResetRunPhase::idle ? "aborted" : "pending"}, {"token", reset_environment->token()},
                {"owner_outcome", static_cast<unsigned>(result.outcome)}, {"reason", static_cast<unsigned>(result.reset.reason)},
                {"persisted", static_cast<unsigned>(result.reset.persisted)}, {"purged", result.reset.purged},
                {"site_epoch", view.lease && view.lease.view().version() ? view.lease.view().version()->config_epoch : std::string{}}, {"polling_epoch", current ? current->version.config_epoch : std::string{}},
                {"polling_revision", current ? current->version.revision : 0}});
        } else if (polling && command == "polling-status") {
            const auto current = polling->current();
            emit({{"event", "polling_status"}, {"revision", current ? current->version.revision : 0},
                {"epoch", current ? current->version.config_epoch : std::string{}}, {"phase", static_cast<unsigned>(polling->phase())}});
        } else if (command == "apply") {
            const auto started = h->apply_start(next_operation++);
            if (started.outcome == OwnerOutcome::accepted) {
                const auto lease = h->owner->take_apply(peer(Participant::site), local_site);
                if (!lease || !lease.envelope().site() || h->receipt(lease.envelope()).outcome != OwnerOutcome::accepted) {
                    throw std::runtime_error("manager_lab_site_apply");
                }
            }
            Json event{{"event", "apply"}, {"accepted", started.outcome == OwnerOutcome::accepted}};
            if (v2) {
                event["outcome"] = static_cast<unsigned>(started.outcome);
                event["reason"] = static_cast<unsigned>(h->status().apply_reason);
                event["retryable"] = started.outcome == OwnerOutcome::unavailable || started.outcome == OwnerOutcome::busy;
            }
            emit(event);
        } else if (command == "status") {
            const auto status = h->view();
            if (!status.lease || !status.lease.view().version()) { throw std::runtime_error("manager_lab_status"); }
            const auto& view = status.lease.view();
            const auto* confirmed = view.confirmed_version();
            Json event{{"event", "status"}, {"applied", view.status().apply_phase == ApplyPhase::applied},
                {"failed", view.status().apply_phase == ApplyPhase::failed}, {"revision", view.version()->revision},
                {"confirmed", confirmed && *confirmed == *view.version()}};
            if (v2) {
                event["applying"] = view.status().apply_phase == ApplyPhase::applying;
                event["confirmed_revision"] = confirmed ? confirmed->revision : 0;
                if (const auto* site = view.site()) { event["site_name"] = site->display_name; }
            }
            emit(event);
        } else if (((v2 || !op02_directory.empty()) && (command == "confirm" || command == "recover")) ||
                   (wan_schema2 && command == "confirm")) {
            const auto status = h->view();
            if (!status.lease || !status.lease.view().version()) { throw std::runtime_error("manager_lab_status"); }
            const auto& view = status.lease.view();
            if (wan_schema2 && (!wan || !wan->baseline_verified(view))) {
                emit({{"event", command}, {"saved", false}, {"revision", view.version()->revision}});
                continue;
            }
            auto request = h->request(command == "confirm" ? OwnerAction::confirm : OwnerAction::recover_network, next_operation++);
            request.expected = view.version();
            request.apply_id = view.status().apply_id;
            if (command == "recover") {
                request.recovery_source = view.confirmed_version();
                if (!request.recovery_source) { emit({{"event", "recover"}, {"saved", false}}); continue; }
            }
            const auto result = h->call(request);
            emit({{"event", command}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (v2 && (command == "save-disabled" || command == "save-candidate" || command == "save-expanded")) {
            const auto fixture = command == "save-candidate" ? "network-enabled.json" : "network-disabled.json";
            h->network = Json::parse(file_test::get(fixtures / fixture));
            if (command == "save-candidate") { h->network["ipsec"]["trust_ref"] = "unprovisioned_ca"; }
            if (command == "save-expanded") { h->network["firewall"]["protected_destinations"].push_back("203.0.113.64/26"); }
            const auto result = h->wait(h->save_async("VP02 current site", h->version(), next_operation++));
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (command == "save-fixture" && !network_fixture.empty()) {
            const auto previous = h->network;
            h->network = Json::parse(file_test::get(network_fixture));
            const auto result = h->wait(h->save_async(h->site["display_name"].get<std::string>(), h->version(), next_operation++));
            if (result.outcome != OwnerOutcome::saved) { h->network = previous; }
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (command == "save-network") {
            const auto previous = h->network;
            for (auto& port : h->network["ethernet"]) {
                if (port["port_id"] == "eth_lan") { port["ipv4"]["address"] = "192.168.10.2"; }
            }
            const auto result = h->wait(h->save_async(h->site["display_name"].get<std::string>(), h->version(), 704));
            if (result.outcome != OwnerOutcome::saved) { h->network = previous; }
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (command.starts_with("save ")) {
            const auto result = h->wait(h->save_async(command.substr(5), h->version(), 703));
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}});
        }
    }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
    if (mx05) { mx05->stop(); }
#endif
    server.stop();
    if (wan) { wan->stop(); }
    h->stop();
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
    if (op02) { (void)op02->stop(500ms); }
#endif
}
void observe(const std::filesystem::path& directory, const std::filesystem::path& keys) {
    Harness fixture;
    mc::ConfigConsumer observer({options(directory, keys, "observer"), mc::ProjectionKind::site, hardware_digest(fixture), {}, {}});
    bool stale = false;
    std::optional<ipc::Uuid> instance;
    const auto end = Clock::now() + 12s;
    do {
        auto view = observer.view();
        if (view.lease) {
            const auto& owner = view.lease.view().owner;
            if (!instance) { emit({{"event", "site"}, {"revision", owner.current->revision}}); instance = owner.instance; }
            else if (stale && owner.instance != instance) {
                emit({{"event", "reconnected"}, {"revision", owner.current->revision}}); return;
            }
        } else if (instance && !stale) { emit({{"event", "stale"}}); stale = true; }
        std::this_thread::sleep_for(25ms);
    } while (Clock::now() < end);
    throw std::runtime_error("manager_lab_observer_deadline");
}
void network(const std::filesystem::path& directory, const std::filesystem::path& keys, bool fail_apply = false) {
    Harness fixture;
    std::vector<std::string> ports;
    for (const auto& port : fixture.hardware->inventory().ethernet_ports) { ports.push_back(port.id); }
    mc::Client client(options(directory, keys, "network"));
    const auto session = await<mc::ParticipantSession>(client, mc::OpenParticipant{});
    if (await<mc::ParticipantSession>(client, mc::OpenParticipant{}) != session) { throw std::runtime_error("manager_lab_session_retry"); }
    emit({{"event", "registered"}});
    std::optional<mc::Delivery> delivery;
    const auto end = Clock::now() + 5s;
    do {
        auto response = await<mc::ApplyDelivery>(client, mc::GetApply{session});
        delivery = std::move(response.delivery);
        if (!delivery) { std::this_thread::sleep_for(50ms); }
    } while (!delivery && Clock::now() < end);
    if (!delivery || !mc::matches_inventory(delivery->projection, hardware_digest(fixture), ports)) {
        throw std::runtime_error("manager_lab_delivery");
    }
    const auto again = await<mc::ApplyDelivery>(client, mc::GetApply{session});
    if (!again.delivery || again.delivery->key != delivery->key) { throw std::runtime_error("manager_lab_delivery_retry"); }
    const mc::SubmitReceipt accepted{delivery->key, 1, mc::Outcome::accepted};
    if (await<mc::ReceiptAck>(client, accepted).receipt != accepted) { throw std::runtime_error("manager_lab_accept"); }
    auto altered = accepted; altered.outcome = mc::Outcome::failed;
    const auto denied = await<mc::Error>(client, altered);
    if (denied.reason != mc::Reason::receipt_conflict) { throw std::runtime_error("manager_lab_receipt_conflict"); }
    const mc::SubmitReceipt applied{delivery->key, 2, fail_apply ? mc::Outcome::failed : mc::Outcome::applied};
    if (await<mc::ReceiptAck>(client, applied).receipt != applied ||
        await<mc::ReceiptAck>(client, applied).receipt != applied) { throw std::runtime_error("manager_lab_receipt_retry"); }
    emit({{"event", "receipt"}, {"registered", true}});
    std::string command;
    if (!std::getline(std::cin, command) || command != "close") { throw std::runtime_error("manager_lab_close_command"); }
    if (await<mc::CloseAck>(client, mc::CloseParticipant{session}).session != session) { throw std::runtime_error("manager_lab_close"); }
    emit({{"event", "closed"}});
}
}
int main(int argc, char** argv) {
    ::umask(0077);
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
#ifdef SBK_EDGE_HORUS_WAN_BENCH
        if (mode == "--config") {
            return sbk::edge::manager::production_wan::run_config_owner(argc, argv, true);
        }
#endif
        if (argc == 3 && mode == "keys") {
            for (const auto name : {"server", "observer", "network", "unknown"}) { ipc::create_lab_keypair(argv[2], name); }
            return 0;
        }
        if (argc == 3 && mode == "runtime-key") { ipc::create_lab_keypair(argv[2], "runtime"); return 0; }
        if (argc == 3 && mode == "network-reader-key") { ipc::create_lab_keypair(argv[2], "network-web"); return 0; }
        if (argc == 3 && mode == "wan-writer-key") { ipc::create_lab_keypair(argv[2], "wan-web"); return 0; }
#ifdef SBK_EDGE_ENABLE_MX05_LAB
        if (argc == 3 && mode == "mx05-web-key") { ipc::create_lab_keypair(argv[2], mx05_web_principal); return 0; }
#endif
        if (argc == 3 && mode == "time-key") { ipc::create_lab_keypair(argv[2], "time-reader"); return 0; }
        if (argc == 3 && mode == "catalog-key") { ipc::create_lab_keypair(argv[2], "catalog"); return 0; }
        if (argc == 3 && mode == "archive-key") { ipc::create_lab_keypair(argv[2], "connector-catalog"); return 0; }
        if (argc == 3 && mode == "horus-curve-keys") {
            if (::geteuid() != 0) { return 2; }
            for (const auto name : {"manager", "observer", "network", "runtime-to-manager", "catalog", "time-reader", "connector-to-manager",
                                    "source", "prepared", "runtime", "monitor", "connector-to-runtime"}) {
                ipc::create_lab_keypair(argv[2], name);
            }
            return 0;
        }
        if (argc == 10 && mode == "serve-256mib-polling") {
            serve(argv[2], argv[3], argv[4], argv[5], argv[6], false, ipc::ResourceProfile::low_memory_256_mib,
                PollingPaths{argv[7], argv[8], argv[9]});
            return 0;
        }
        if (argc == 3 && (mode == "run-config" || mode == "run-config-cow")) {
            const bool cow = mode == "run-config-cow";
            branch_startup::Clock branch_clock;
            std::optional<branch_startup::Handoff> handoff;
            std::optional<branch_startup::RootHandoff> root;
            std::optional<config::StartupMetadata> startup;
            const auto config = [&] {
                const auto parse = [&startup](std::string_view bytes) {
                    auto parsed = development::time_deployment::strict_json(bytes);
                    if (!parsed.at("schema_version").is_number_integer()) { throw std::invalid_argument("manager_startup_version"); }
                    startup = sbk::edge::config::describe_startup(bytes, "sbk.manager.run-config", parsed.at("schema_version").get<std::uint32_t>());
                    if (!startup) { throw std::invalid_argument("manager_startup_metadata"); }
                    return parsed;
                };
                if (!cow) {
                    const auto input = platform::read_regular_file(argv[2], sbk::edge::config::startup_document_max_bytes);
                    if (!input.successful()) { throw std::invalid_argument("manager_startup_input"); }
                    auto parsed = parse(input.bytes);
                    if (parsed.contains("config_branches")||parsed.contains("root_writer")||parsed.contains("root_activation")||parsed.contains("root_install")) {
                        throw std::invalid_argument("manager_branch_mode_required");
                    }
                    return parsed;
                }
                branch_startup::require(::getuid() == 0 && ::geteuid() == 0, "manager_branch_root_required");
                const auto file = branch_startup::path(std::string(argv[2]));
                const auto now = branch_clock.now();
                branch_startup::require(now.has_value(), "manager_branch_clock");
                const update::UpdateWindow window{branch_clock, *now, now->monotonic_ms + 30000, 5, {}};
                const auto protected_input = platform::linux::read_pinned_configuration(
                    {file.parent_path(), file.filename().string(), 0}, window);
                branch_startup::require(protected_input.configuration != nullptr, "manager_branch_startup_input");
                auto parsed = parse(protected_input.configuration->bytes());
                branch_startup::require(parsed.at("schema_version") == 1||parsed.at("schema_version") == 2,
                    "manager_branch_startup_version");
                const auto root_modes=parsed.count("root_writer")+parsed.count("root_activation")+parsed.count("root_install");
                branch_startup::require(root_modes<=1,"manager_branch_root_mode_conflict");
                if (parsed.contains("root_writer")) { root=branch_startup::writer(parsed.at("root_writer"),window); }
                if (parsed.contains("root_activation")) { root=branch_startup::activation(parsed.at("root_activation"),window); }
                if (parsed.contains("root_install")) { root=branch_startup::installation(parsed.at("root_install"),window); }
                handoff = branch_startup::capture(parsed.at("config_branches"), branch_startup::path(parsed.at("store")),
                    branch_clock, *protected_input.configuration, window, root ? &*root : nullptr);
                return parsed;
            }();
            const auto polling_version = config.value("polling_version", Json(1));
            if (!polling_version.is_number_integer() || (polling_version != 1 && polling_version != 2) ||
                (cow && polling_version == 2)) { return 2; }
            auto time_paths = development::time_deployment::parse_paths(config);
            std::filesystem::path archive_connector;
            if (config.contains("archive_catalog")) {
                const auto& value = config.at("archive_catalog");
                if (!value.is_object() || value.size() != 1) { return 2; }
                archive_connector = value.at("connector_config").get<std::string>();
                if (archive_connector.empty()) { return 2; }
            }
            const auto writer = config.value("wan_write", Json::object());
            if (!writer.is_object() || (!writer.empty() && (writer.size() != 2U + writer.count("schema2") ||
                (writer.contains("schema2") && !writer.at("schema2").is_boolean()) || !writer.contains("public_key_file") ||
                !writer.contains("journal_directory") || cow))) { return 2; }
            serve(config.at("endpoint").get<std::string>(), config.at("keys").get<std::string>(), config.at("store").get<std::string>(),
                config.at("network").get<std::string>(), config.at("fixtures").get<std::string>(), false,
                ipc::ResourceProfile::low_memory_256_mib,
                PollingPaths{config.at("polling_store").get<std::string>(), config.at("catalog").get<std::string>(),
                    config.value("polling_factory", std::string{}),
                    polling_version == 2 ? config::PollingFormat::v2_lab : config::PollingFormat::v1},
                true, config.value("maintenance_file", std::string{}),
                config.value("health_reporting", false), config.value("time_policy", std::string{}), config.value("catalog_ipc", false), archive_connector,
                std::move(time_paths), std::move(startup), std::move(handoff), std::move(root), {}, {},
                config.value("mx05", Json(nullptr)), config.value("network_reader_public_key_file", std::string{}),
                writer.value("public_key_file", std::string{}), writer.value("journal_directory", std::string{}),
                writer.value("schema2", false), config.value("storage_media", Json(nullptr)));
            return 0;
        }
        if (argc == 9 && mode == "serve-wan") {
            serve(argv[2], argv[3], argv[4], argv[8], {}, false, ipc::ResourceProfile::standard,
                {}, false, {}, false, {}, false, {}, {}, {}, {}, {}, {}, {}, nullptr, argv[5], argv[6], argv[7]);
            return 0;
        }
        if (argc == 10 && mode == "serve-wan-v2") {
            serve(argv[2], argv[3], argv[4], argv[8], argv[9], false, ipc::ResourceProfile::standard,
                {}, false, {}, false, {}, false, {}, {}, {}, {}, {}, {}, {}, nullptr, argv[5], argv[6], argv[7], true);
            return 0;
        }
        if (argc >= 6 && argc <= 8 && mode == "serve-network-read") {
            serve(argv[2], argv[3], argv[4], argc == 8 ? argv[7] : "", argc >= 7 ? argv[6] : "", false, ipc::ResourceProfile::standard,
                {}, false, {}, false, {}, false, {}, {}, {}, {}, {}, {}, {}, nullptr, argv[5]);
            return 0;
        }
        if (argc == 5 && mode == "serve") { serve(argv[2], argv[3], argv[4]); return 0; }
        if (argc == 6 && mode == "serve") { serve(argv[2], argv[3], argv[4], argv[5]); return 0; }
        if (argc == 6 && mode == "serve-v2") { serve(argv[2], argv[3], argv[4], {}, argv[5], true); return 0; }
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        if (argc == 7 && mode == "serve-observability") {
            serve(argv[2], argv[3], argv[4], {}, argv[5], false, ipc::ResourceProfile::standard,
                  {}, false, {}, false, {}, false, {}, {}, {}, {}, {}, argv[6]);
            return 0;
        }
        if (argc == 8 && mode == "serve-observability-time" && *argv[7]) {
            serve(argv[2], argv[3], argv[4], {}, argv[5], false, ipc::ResourceProfile::standard,
                  {}, false, {}, false, argv[7], false, {}, {}, {}, {}, {}, argv[6]);
            return 0;
        }
        if ((argc == 11 || argc == 12) && mode == "serve-observability-reset" && *argv[6] && *argv[10]) {
            serve(argv[2], argv[3], argv[4], {}, argv[5], false, ipc::ResourceProfile::standard,
                  PollingPaths{argv[7], argv[8], argv[9]}, false, argv[10], false, {}, false,
                  {}, {}, {}, {}, {}, argv[6], argc == 12 ? argv[11] : "");
            return 0;
        }
#endif
        if (argc == 7 && mode == "serve-256mib") {
            if (!*argv[6]) { throw std::runtime_error("manager_lab_fixture_directory_required"); }
            serve(argv[2], argv[3], argv[4], argv[5], argv[6], false, ipc::ResourceProfile::low_memory_256_mib);
            return 0;
        }
        if (argc == 4 && mode == "observe") { observe(argv[2], argv[3]); return 0; }
        if (argc == 4 && mode == "network") { network(argv[2], argv[3]); return 0; }
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        if (argc == 4 && mode == "network-failed") { network(argv[2], argv[3], true); return 0; }
#endif
        if (argc == 4 && mode == "unknown") {
            mc::Client client(options(argv[2], argv[3], "unknown"));
            const auto reply = client.call(mc::GetOwnerStatus{}, Clock::now() + 500ms);
            if (reply.value || reply.error != ipc::CodecError::deadline_expired) { return 4; }
            emit({{"event", "auth_timeout"}});
            return 0;
        }
        if (argc == 4 && mode == "denied") {
            mc::Client client(options(argv[2], argv[3], "observer"));
            const auto reply = await<mc::Error>(client, mc::GetDesired{mc::ProjectionKind::network, {}});
            if (reply.code != ipc::ErrorCode::forbidden) { return 4; }
            emit({{"event", "forbidden"}});
            return 0;
        }
        if (argc == 4 && mode == "probe-network-reader") {
            auto reader_options = options(argv[2], argv[3], "network-web");
            reader_options.offer_network_observation = true;
            mc::Client client(std::move(reader_options));
            const auto desired = await<mc::Desired>(client, mc::GetDesired{mc::ProjectionKind::network, {}});
            const auto read = await<mc::NetworkObservationView>(client, mc::GetNetworkObservation{*desired.owner.current});
            if (read.snapshot) { return 4; }
            const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
            const mc::NetworkObservation sample{*desired.owner.current, desired.projection.hardware, 1, now, {}, {}};
            for (const mc::Payload& request : {mc::Payload{mc::GetDesired{mc::ProjectionKind::site, {}}},
                    mc::Payload{mc::GetOwnerStatus{}}, mc::Payload{mc::OpenParticipant{}},
                    mc::Payload{mc::PublishNetworkObservation{{desired.owner.instance, desired.owner.instance}, sample}}}) {
                if (await<mc::Error>(client, request).code != ipc::ErrorCode::forbidden) { return 4; }
            }
            return 0;
        }
        return 2;
    } catch (const std::exception& e) {
        emit({{"event", "lab_failure"}, {"reason", e.what()}});
        return 3;
    }
}
