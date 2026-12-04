#include <sbk_edge/ipc/manager_config/consumer.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/manager/config_catalog_ipc.hpp>
#include <sbk_edge/manager/archive_catalog_ipc.hpp>
#include <sbk_edge/manager/polling_owner.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include "manager/owner_fixture.hpp"
#include "development_reset.hpp"
#include "time_owner.hpp"
#include <sbk_edge/config/startup_metadata.hpp>
#include "time_policy_development.hpp"
#include <iostream>
#include <sys/stat.h>
#include <poll.h>
#include <unistd.h>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;
constexpr auto status_reader = static_cast<unsigned>(mc::Role::status_reader);
constexpr auto site_reader = static_cast<unsigned>(mc::Role::site_reader);
constexpr auto network_owner = static_cast<unsigned>(mc::Role::network_owner);
void emit(const Json& value) { std::cout << value.dump() << std::endl; }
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
struct PollingPaths { std::filesystem::path store, catalog, factory; };
class PollingRouter final : public mc::Handler {
public:
    explicit PollingRouter(std::shared_ptr<mc::Handler> original) : original_(std::move(original)) {}
    void set(std::shared_ptr<PollingConfigOwner> owner) { polling_.store(std::move(owner)); }
    void set_time(std::shared_ptr<development::TimeOwner> owner) { time_.store(std::move(owner)); }
    std::shared_ptr<PollingConfigOwner> polling() const { return polling_.load(); }
    std::optional<mc::Payload> handle(const mc::RequestContext& context, const mc::Payload& value) override {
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
    void tick(std::int64_t now) override { original_->tick(now); if (const auto owner = polling_.load()) { owner->tick(now); } }
    void closed() noexcept override { original_->closed(); if (const auto owner = polling_.load()) { owner->closed(); } }
private:
    std::shared_ptr<mc::Handler> original_;
    std::atomic<std::shared_ptr<PollingConfigOwner>> polling_;
    std::atomic<std::shared_ptr<development::TimeOwner>> time_;
};
void serve(const std::filesystem::path& directory, const std::filesystem::path& keys, const std::filesystem::path& root,
           const std::filesystem::path& network_fixture = {}, const std::filesystem::path& fixtures = {},
           bool v2 = false, ipc::ResourceProfile profile = ipc::ResourceProfile::standard,
           std::optional<PollingPaths> polling_paths = {}, bool foreground = false, const std::filesystem::path& maintenance_file = {},
           bool health_reporting = false, const std::filesystem::path& time_policy = {}, bool catalog_ipc = false,
           const std::filesystem::path& archive_connector = {}, std::optional<development::time_deployment::Paths> time_paths = {},
           std::optional<config::StartupMetadata> startup = {}) {
    std::unique_ptr<platform::linux::ProcessSignalBridge> signals;
    if (foreground) { signals = std::make_unique<platform::linux::ProcessSignalBridge>(); }
    const auto capacity = profile == ipc::ResourceProfile::low_memory_256_mib
        ? config::HardwareCapacityProfile::low_memory_256_mib : config::HardwareCapacityProfile::standard;
    auto h = fixtures.empty() ? std::make_shared<Harness>(root) : std::make_shared<Harness>(root, fixtures, capacity);
    if (!network_fixture.empty()) { h->network = Json::parse(file_test::get(network_fixture)); }
    if (v2) {
        h->network = Json::parse(file_test::get(fixtures / "network-enabled.json"));
        h->allow_network_v2_lab = true;
        h->authority->network_v2_compatible.store(true);
        h->authority->network_recovery_allowed.store(true);
        h->authority->confirm_allowed.store(true);
    }
    h->real_identities = true;
    const auto owner_ready = std::make_shared<std::atomic_bool>(false);
    auto adapter = make_config_ipc_adapter({[h, owner_ready] {
        return owner_ready->load() ? std::shared_ptr<ConfigOwner>(h, h->owner.get()) : std::shared_ptr<ConfigOwner>{};
    }, h->hardware,
        [](std::string_view principal, OwnerAction action) -> std::optional<AuthContext> {
            if (action == OwnerAction::read_view && (principal == "observer" || principal == "network")) { return admin(); }
            if (principal != "network") { return {}; }
            if (action == OwnerAction::register_session || action == OwnerAction::revoke_session) { return admin(); }
            if (action == OwnerAction::take_apply || action == OwnerAction::receive_receipt) { return peer(Participant::network); }
            return {};
        }});
    std::shared_ptr<PollingConfigOwner> polling;
    std::shared_ptr<PollingRouter> router;
    std::shared_ptr<development::GatewayResetEnvironment> reset_environment;
    std::shared_ptr<development::TimeOwner> time_owner;
    mc::ServerOptions server_options{directory, keys / "server.secret", {{keys / "observer.public", "observer", status_reader | site_reader},
        {keys / "network.public", "network", status_reader | network_owner}}, adapter, {}, "manager-lab", {}, profile};
    if (polling_paths) {
        router = std::make_shared<PollingRouter>(adapter);
        server_options.handler = router;
        server_options.enable_polling = true;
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
    mc::Server server(std::move(server_options));
    {
        // Complete the socket-only umask window before starting store workers.
        struct RestoreMask { mode_t original; ~RestoreMask() { ::umask(original); } } mask{::umask(0177)};
        server.start();
    }
    if (time_owner) { time_owner->start(); }
    if (polling_paths) {
        auto opened = platform::linux::open_durable_files(polling_paths->store);
        if (!opened.ok()) { throw std::runtime_error("manager_polling_store"); }
        storage::StoreLimits limits;
        limits.document_bytes = config::polling_document_max_bytes;
        limits.generation_bytes = 32 * 1024;
        limits.quota_bytes = 2 * 1024 * 1024;
        limits.free_space_floor_bytes = 64 * 1024;
        limits.retained_generations = 4;
        limits.operation_records = 32;
        std::optional<std::string> factory;
        if (!polling_paths->factory.empty()) { factory = file_test::get(polling_paths->factory); }
        polling = std::make_shared<PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(std::move(opened.files), limits),
            h->hardware, std::make_shared<const config::PollingProfileCatalog>(polling_paths->catalog), std::move(factory),
            !maintenance_file.empty() && std::filesystem::exists(maintenance_file));
        router->set(polling);
        if (!maintenance_file.empty()) {
            auto site = h->site; site["site_id"] = nullptr;
            const auto site_text = site.dump(), network_text = h->network.dump();
            const std::array inputs{config::SiteConfigInput{"site.json", site_text}, config::SiteConfigInput{"network.json", network_text}};
            const auto defaults = config::SiteConfigLoader{}.load(inputs, h->hardware);
            if (!defaults.valid()) { throw std::runtime_error("manager_reset_defaults"); }
            reset_environment = std::make_shared<development::GatewayResetEnvironment>(polling, defaults.bundle, maintenance_file);
            h->reset_environment = reset_environment;
        }
    }
    h->make_owner();
    owner_ready->store(true);
    h->start();
    const auto startup_deadline = Clock::now() + 2s;
    auto initial = h->view();
    while (!initial.lease && Clock::now() < startup_deadline) {
        std::this_thread::sleep_for(1ms);
        initial = h->view();
    }
    if (!initial.lease) { throw std::runtime_error("manager_lab_owner_view"); }
    const auto readiness = initial.lease.view().status().readiness;
    initial = {};
    if (readiness == ConfigReadiness::uninitialized && h->provision().outcome != OwnerOutcome::saved) {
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
    Json listening{{"event", "listening"}};
    if (startup) { listening["startup"] = {{"schema_id", startup->schema_id}, {"schema_version", startup->schema_version}, {"sha256", startup->sha256}}; }
    emit(std::move(listening));
    std::string command;
    development::time_deployment::CommandInput input;
    bool input_closed = false;
    unsigned next_operation = v2 ? 800U + static_cast<unsigned>(h->version().revision % 1000U) * 1000U : 800U;
    auto health_due = Clock::now();
    std::uint64_t health_sequence{};
    for (;;) {
        if (foreground) {
            if (signals->cancellation().stop_requested()) { break; }
            if (health_reporting && Clock::now() >= health_due) {
                bool owner_available{}, reset_idle{};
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
        const auto read = input.next(command, foreground ? 100 : -1);
        if (read == development::time_deployment::CommandInput::Result::waiting) { continue; }
        if (read == development::time_deployment::CommandInput::Result::invalid) { throw std::invalid_argument("manager_lab_command"); }
        if (read == development::time_deployment::CommandInput::Result::eof) {
            if (foreground) { input_closed = true; continue; }
            break;
        }
        if (command == "quit") { break; }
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
            emit({{"event", "polling_saved"}, {"saved", result.outcome == storage::StoreOutcome::saved || result.outcome == storage::StoreOutcome::no_change},
                {"conflict", result.outcome == storage::StoreOutcome::conflict}, {"revision", updated ? updated->version.revision : 0}});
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
        } else if (v2 && (command == "confirm" || command == "recover")) {
            const auto status = h->view();
            if (!status.lease || !status.lease.view().version()) { throw std::runtime_error("manager_lab_status"); }
            const auto& view = status.lease.view();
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
    server.stop();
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
void network(const std::filesystem::path& directory, const std::filesystem::path& keys) {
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
    const mc::SubmitReceipt applied{delivery->key, 2, mc::Outcome::applied};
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
        if (argc == 3 && mode == "keys") {
            for (const auto name : {"server", "observer", "network", "unknown"}) { ipc::create_lab_keypair(argv[2], name); }
            return 0;
        }
        if (argc == 3 && mode == "runtime-key") { ipc::create_lab_keypair(argv[2], "runtime"); return 0; }
        if (argc == 3 && mode == "time-key") { ipc::create_lab_keypair(argv[2], "time-reader"); return 0; }
        if (argc == 3 && mode == "catalog-key") { ipc::create_lab_keypair(argv[2], "catalog"); return 0; }
        if (argc == 3 && mode == "archive-key") { ipc::create_lab_keypair(argv[2], "connector-catalog"); return 0; }
        if (argc == 10 && mode == "serve-256mib-polling") {
            serve(argv[2], argv[3], argv[4], argv[5], argv[6], false, ipc::ResourceProfile::low_memory_256_mib,
                PollingPaths{argv[7], argv[8], argv[9]});
            return 0;
        }
        if (argc == 3 && mode == "run-config") {
            std::optional<config::StartupMetadata> startup;
            const auto config = [&] {
                const auto input = platform::read_regular_file(argv[2], sbk::edge::config::startup_document_max_bytes);
                if (!input.successful()) { throw std::invalid_argument("manager_startup_input"); }
                auto parsed = development::time_deployment::strict_json(input.bytes);
                if (!parsed.at("schema_version").is_number_integer()) { throw std::invalid_argument("manager_startup_version"); }
                startup = sbk::edge::config::describe_startup(input.bytes, "sbk.manager.run-config", parsed.at("schema_version").get<std::uint32_t>());
                if (!startup) { throw std::invalid_argument("manager_startup_metadata"); }
                return parsed;
            }();
            auto time_paths = development::time_deployment::parse_paths(config);
            std::filesystem::path archive_connector;
            if (config.contains("archive_catalog")) {
                const auto& value = config.at("archive_catalog");
                if (!value.is_object() || value.size() != 1) { return 2; }
                archive_connector = value.at("connector_config").get<std::string>();
                if (archive_connector.empty()) { return 2; }
            }
            serve(config.at("endpoint").get<std::string>(), config.at("keys").get<std::string>(), config.at("store").get<std::string>(),
                config.at("network").get<std::string>(), config.at("fixtures").get<std::string>(), false,
                ipc::ResourceProfile::low_memory_256_mib,
                PollingPaths{config.at("polling_store").get<std::string>(), config.at("catalog").get<std::string>(),
                    config.value("polling_factory", std::string{})}, true, config.value("maintenance_file", std::string{}),
                config.value("health_reporting", false), config.value("time_policy", std::string{}), config.value("catalog_ipc", false), archive_connector, std::move(time_paths), std::move(startup));
            return 0;
        }
        if (argc == 5 && mode == "serve") { serve(argv[2], argv[3], argv[4]); return 0; }
        if (argc == 6 && mode == "serve") { serve(argv[2], argv[3], argv[4], argv[5]); return 0; }
        if (argc == 6 && mode == "serve-v2") { serve(argv[2], argv[3], argv[4], {}, argv[5], true); return 0; }
        if (argc == 7 && mode == "serve-256mib") {
            if (!*argv[6]) { throw std::runtime_error("manager_lab_fixture_directory_required"); }
            serve(argv[2], argv[3], argv[4], argv[5], argv[6], false, ipc::ResourceProfile::low_memory_256_mib);
            return 0;
        }
        if (argc == 4 && mode == "observe") { observe(argv[2], argv[3]); return 0; }
        if (argc == 4 && mode == "network") { network(argv[2], argv[3]); return 0; }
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
        return 2;
    } catch (const std::exception& e) {
        emit({{"event", "lab_failure"}, {"reason", e.what()}});
        return 3;
    }
}
