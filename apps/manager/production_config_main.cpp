#include "config_branch_foreground.hpp"
#include "production_config_entry.hpp"
#include "production_wan_boot.hpp"
#include "time_policy_development.hpp"
#include "wan_workflow.hpp"

#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/platform/linux/config_branch_reader_note.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>

#include <charconv>
#include <cstdio>
#include <sys/stat.h>
#include <thread>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::manager;
using namespace std::chrono_literals;
namespace boot = development::branch_foreground;
namespace mc = ipc::manager_config;
namespace native = platform::linux;
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr auto wan_root_lifetime = 120s;

#ifndef SBK_EDGE_HORUS_WAN_BENCH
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
#endif

class ReadLease final : public AdmissionLease {
public:
    bool valid() const noexcept override { return true; }
};

class ServiceAuthority final : public OwnerAuthority {
public:
    explicit ServiceAuthority(std::shared_ptr<const AdmissionLease> root) : root_(std::move(root)) {}
    const AuthContext reader = boot::root_principal();
    const AuthContext site = boot::root_principal();
    const AuthContext network = boot::root_principal();

    std::optional<Authorization> authorize(const AuthContext& auth, const AuthorizationScope& scope) const override {
        if (auth.session == reader.session && scope.action == OwnerAction::read_view) {
            return Authorization{std::string(id_text(reader.session)), storage::ChangeSource::service, read_};
        }
        const bool site_session = scope.participant == Participant::site && auth.session == site.session;
        const bool network_session = scope.participant == Participant::network && auth.session == network.session;
        if (!root_ || !root_->valid() || (!site_session && !network_session)) { return {}; }
        switch (scope.action) {
            case OwnerAction::register_session:
            case OwnerAction::revoke_session:
            case OwnerAction::take_apply:
            case OwnerAction::receive_receipt:
                return Authorization{std::string(id_text(auth.session)), storage::ChangeSource::service, root_};
            default: return {};
        }
    }

private:
    const std::shared_ptr<const AdmissionLease> root_;
    const std::shared_ptr<const ReadLease> read_ = std::make_shared<const ReadLease>();
};

mc::ServerOptions ipc_settings(const Json& value, bool managed) {
    boot::require(value.is_object() && value.size() == 3, "ipc_config_invalid");
    const auto& peers = value.at("peers");
    boot::require(peers.is_object() && peers.size() == 3, "ipc_peers_invalid");
    mc::ServerOptions options;
    options.directory = boot::path(value.at("endpoint_directory"));
    options.secret_key = boot::path(value.at("secret_key_file"));
    options.peers = {
        {boot::path(peers.at("network_read")), "network_read", static_cast<unsigned>(mc::Role::network_reader)},
        {boot::path(peers.at("wan_write")), "wan_write", static_cast<unsigned>(mc::Role::wan_writer)},
        {boot::path(peers.at("network_owner")), "network_owner", static_cast<unsigned>(mc::Role::status_reader) |
            static_cast<unsigned>(mc::Role::network_reader) | (managed ? static_cast<unsigned>(mc::Role::network_owner) : 0U)},
    };
    options.build_id = "production-config-owner";
    options.enable_network_observation = true;
    options.enable_wan_operation = true;
    options.enable_network_policy_proof = managed;
    return options;
}

bool protected_journal_root(const std::filesystem::path& path) {
    struct stat entry{};
    if (::lstat(path.c_str(), &entry) || !S_ISDIR(entry.st_mode) || entry.st_uid != 0 ||
        (entry.st_mode & 07777) != 0755) { return false; }
    for (auto parent = path.parent_path(); parent != "/"; parent = parent.parent_path()) {
        if (::lstat(parent.c_str(), &entry) || !S_ISDIR(entry.st_mode) || entry.st_uid != 0 || (entry.st_mode & 0022)) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> lan_address(const OwnerView& view) {
    std::optional<std::string> result;
    for (const auto& port : view.network()->ethernet) {
        if (port.role != config::EthernetRole::lan) { continue; }
        if (result || !port.ipv4 || !port.ipv4->static_config) { return {}; }
        result = port.ipv4->static_config->address;
    }
    return result;
}

int run(const std::filesystem::path& file, std::shared_ptr<const boot::BrokerDescriptor> revocation, bool horus_bench) {
    boot::Clock bootstrap_clock;
    const auto now = bootstrap_clock.now();
    boot::require(now.has_value(), "bootstrap_clock_invalid");
    const update::UpdateWindow window{bootstrap_clock, *now, now->monotonic_ms + 30000, 5, {}};
    const auto input = native::read_pinned_configuration({file.parent_path(), file.filename().string(), 0}, window);
    boot::require(input.configuration != nullptr, "startup_input_invalid");
    const auto settings = development::time_deployment::strict_json(input.configuration->bytes());
    boot::require(settings.size() == 5 + settings.count("root_wan_archive") + settings.count("wan_journal_root") +
        settings.count("factory_wan_baseline_sha256") &&
        (!settings.contains("wan_journal_root") || settings.contains("root_wan_archive")) && settings.at("schema_version").is_number_unsigned() &&
        settings.at("schema_version") == 1, "startup_config_invalid");
    if (horus_bench) {
        boot::require(revocation && settings.contains("root_wan_archive") && settings.contains("wan_journal_root") &&
            settings.at("config_branches").at("boot_policy").at("backend") == "horus-emmc-misc-v1",
            "horus_wan_requires_managed_emmc");
    }
    const auto wan_root = settings.contains("wan_journal_root") ? boot::path(settings.at("wan_journal_root")) : std::filesystem::path{};
    std::optional<std::string> factory_baseline;
    if (settings.contains("factory_wan_baseline_sha256")) {
        const auto digest = settings.at("factory_wan_baseline_sha256").get<std::string>();
        boot::require(horus_bench && !wan_root.empty() && digest.size() == 64 &&
            digest.find_first_not_of("0123456789abcdef") == std::string::npos &&
            digest.find_first_not_of('0') != std::string::npos, "horus_wan_factory_digest");
        factory_baseline = digest;
    }
    const auto hardware_file = boot::path(settings.at("hardware_config"));
    const auto hardware_input = native::read_pinned_configuration(
        {hardware_file.parent_path(), hardware_file.filename().string(), 0}, window);
    boot::require(hardware_input.configuration != nullptr, "hardware_input_invalid");
    const auto hardware = config::HardwareConfigLoader{}.load_profile_text(hardware_input.configuration->bytes());
    boot::require(hardware.valid(), "hardware_profile_invalid");
    std::optional<production_wan::ConfirmedBoot> confirmed;
    boot::ObserveVerifiedBoot observe;
    if (settings.contains("root_wan_archive")) {
        boot::require(revocation && production_wan::root_present(*revocation), "root_wan_revocation_required");
        const auto archive = production_wan::archive(settings.at("root_wan_archive"));
        observe = [archive, &confirmed](const auto& policy, const auto& paths, const auto& trust, const auto& release, const auto& proof_window) {
            confirmed = production_wan::confirm(archive, policy, paths, trust, release, proof_window);
        };
    }
    auto handoff = boot::capture(settings.at("config_branches"), boot::path(settings.at("store")),
        bootstrap_clock, *input.configuration, window, nullptr, observe);
    const auto selection = handoff.boot.selection;
    const auto abandonment = handoff.boot_fence;
    auto selected = boot::open(std::move(handoff), hardware.profile->sha256());

    native::ProcessSignalBridge signals;
    native::BoundedStdout output;
    OwnerOptions owner_options;
    owner_options.binding_id = selected.version->binding_id;
    owner_options.allow_network_v2_lab = true; // Schema support alone confers no write authorization.
    std::shared_ptr<const production_wan::Lease> root_lease;
    Clock::time_point root_deadline{};
    if (confirmed && production_wan::root_present(*revocation)) {
        const auto& identity = selected.authority->identity();
        const auto& installed = confirmed->slot;
        const auto& slots = selection->selections().slots;
        const auto row = std::ranges::find(slots, identity.slot, &storage::ConfigBranchSlotSelection::slot);
        const auto registry = selected.branches->inspect({Clock::now() + 250ms, signals.cancellation()});
        const auto sample = bootstrap_clock.now();
        if (sample && registry.outcome == storage::StoreOutcome::loaded && registry.state && row != slots.end() &&
            installed.slot == identity.slot && installed.release_sha256 == identity.release_sha256 &&
            installed.generation == identity.install_generation && installed.operation_id == identity.install_operation_id &&
            installed.job_id == identity.job_id && row->branch_id == selected.branch_id &&
            ipc::development::health_identity(confirmed->media->facts().boot) == identity.boot_id &&
            registry.state->registry_id == selection->selections().registry_id && !registry.state->barrier &&
            (!registry.state->maintenance || registry.state->maintenance->release) &&
            registry.state->reset_epoch == row->reset_epoch && registry.state->reset_generation == row->reset_generation &&
            selected.branches->source_allowed(*registry.state, *selected.version) && selected.authority->valid()) {
            constexpr auto lease_ms = std::chrono::duration_cast<std::chrono::milliseconds>(wan_root_lifetime);
            root_deadline = Clock::now() + lease_ms;
            const update::UpdateWindow lease_window{bootstrap_clock, *sample, sample->monotonic_ms + lease_ms.count(), 5, signals.cancellation()};
            root_lease = std::make_shared<production_wan::Lease>(std::move(*confirmed), selected.authority,
                abandonment, revocation, lease_window);
            owner_options.cow_wan_write = CowWanWriteAdmission{selected.branch_id, selected.version->store_id,
                selected.version->binding_id, selected.version->config_epoch, root_lease};
        }
    }
    confirmed.reset();
    auto authority = std::make_shared<ServiceAuthority>(root_lease);
    std::shared_ptr<WanWorkflow> workflow;
    if (!wan_root.empty() && root_lease && root_lease->valid()) {
        boot::require(parse_owner_id(selected.branch_id).has_value(), "wan_journal_branch");
        boot::require(protected_journal_root(wan_root), "wan_journal_root_mode");
        workflow = std::make_shared<WanWorkflow>(wan_root / selected.branch_id, authority, hardware.profile,
            authority->reader, authority->site, true, WanWorkflowFence{root_lease, root_deadline, std::move(factory_baseline)});
    }
    owner_options.branches = std::move(selected.branches);
    auto owner = std::make_shared<ConfigOwner>(std::move(selected.store), hardware.profile,
        workflow ? workflow->authority() : authority,
        std::make_shared<OwnerResources>(), std::move(owner_options));

    auto server_options = ipc_settings(settings.at("ipc"), bool(workflow));
    server_options.handler = make_config_ipc_adapter({[owner] { return owner; }, hardware.profile,
        [authority, enabled = bool(workflow)](std::string_view principal, OwnerAction action) -> std::optional<AuthContext> {
            if (action == OwnerAction::read_view &&
                (principal == "network_read" || principal == "wan_write" || principal == "network_owner")) {
                return authority->reader;
            }
            if (enabled && principal == "network_owner" && (action == OwnerAction::register_session ||
                action == OwnerAction::revoke_session || action == OwnerAction::take_apply || action == OwnerAction::receive_receipt)) {
                return authority->network;
            }
            return {};
        }, [workflow](auto sample) { if (workflow) { workflow->observe(std::move(sample)); } },
        [workflow](const mc::WanOperationRequest& request, Clock::time_point deadline) -> std::optional<mc::Payload> {
            if (workflow) { return workflow->request(request, deadline); }
            return mc::WanOperationReply{request.operation, mc::WanOperationState::unavailable, {}, {}};
        }});
    mc::Server server(std::move(server_options));
    {
        struct RestoreMask { mode_t original; ~RestoreMask() { ::umask(original); } } mask{::umask(0177)};
        server.start();
    }
    boot::require(owner->start() == OwnerOutcome::accepted, "owner_start_failed");
    ViewResult initial;
    while (!signals.cancellation().stop_requested() && selected.authority->valid()) {
        initial = owner->acquire_view(authority->reader);
        if (initial.lease || owner->diagnostics().worker_exited) { break; }
        std::this_thread::sleep_for(1ms);
    }
    boot::require(initial.lease && initial.lease.view().authoritative() && initial.lease.view().version() &&
        *initial.lease.view().version() == *selected.version && selected.authority->valid(), "branch_owner_handoff_invalid");
    initial = {};
    selected.authority.reset();

    if (workflow) {
        const ParticipantSession site{Participant::site, boot::root_principal().session};
        OwnerRequest request;
        request.action = OwnerAction::register_session;
        request.auth = authority->site;
        request.operation_id = boot::root_principal().session;
        request.trace_id = request.operation_id;
        request.session = &site;
        request.deadline = Clock::now() + 1s;
        const auto admitted = owner->submit(request);
        boot::require(admitted.outcome == OwnerOutcome::accepted && admitted.handle.wait_until(request.deadline) &&
            admitted.handle.result()->outcome == OwnerOutcome::accepted, "wan_site_participant");
        workflow->start(owner, site);
    }
    if (root_lease && root_lease->valid()) {
        boot::require(output.write_line(R"({"event":"production_cow_wan_admission","root_lease":true})"), "status_output_failed");
    }
    boot::require(output.write_line(R"({"event":"production_config_listening","wan_write_ready":false})"), "status_output_failed");
    auto announce_at = Clock::time_point::min();
    while (!signals.cancellation().stop_requested() && !owner->diagnostics().worker_exited &&
        server.clock_failure() == ipc::ClockFailure::none && (!revocation || production_wan::root_present(*revocation)) &&
        (!root_lease || root_lease->valid())) {
        if (workflow && Clock::now() >= announce_at) {
            announce_at = Clock::now() + 500ms;
            const auto view = owner->acquire_view(authority->reader);
            if (view.lease && workflow->baseline_verified(view.lease.view())) {
                if (const auto address = lan_address(view.lease.view())) {
                    boot::require(output.write_line(Json{{"event", "production_wan_baseline_verified"}, {"lan_address", *address},
                        {"revision", view.lease.view().version()->revision}}.dump()), "status_output_failed");
                }
            }
        }
        signals.wait_until(Clock::now() + 250ms);
    }
    server.stop();
    if (workflow) { workflow->stop(); }
    owner->request_stop();
    const bool stopped = owner->wait_stopped(Clock::now() + 3s);
    const bool finished = signals.finish();
    return stopped && finished && signals.received_signal() != 0 ? 0 : 1;
}
}

int sbk::edge::manager::production_wan::run_config_owner(int argc, char** argv, bool horus_bench) {
    ::umask(0077);
    if ((argc != 3 && argc != 5) || std::string_view(argv[1]) != "--config" || ::getuid() != 0 || ::geteuid() != 0) {
        std::fputs("configuration startup requires a protected file and a root bootstrap\n", stderr);
        return 2;
    }
    try {
        std::shared_ptr<const boot::BrokerDescriptor> revocation;
        if (argc == 5) {
            const std::string_view raw(argv[4]);
            int fd{};
            const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), fd);
            boot::require(std::string_view(argv[3]) == "--wan-revocation-fd" && parsed.ec == std::errc{} &&
                parsed.ptr == raw.data() + raw.size(), "wan_revocation_argument");
            revocation = production_wan::revocation_descriptor(fd);
            boot::require(revocation != nullptr, "wan_revocation_descriptor");
        }
        return run(boot::path(std::string(argv[2])), std::move(revocation), horus_bench);
    } catch (...) {
        std::fputs("production ConfigOwner rejected startup\n", stderr);
        return 1;
    }
}

#ifndef SBK_EDGE_HORUS_WAN_BENCH
int main(int argc, char** argv) {
#ifdef SBK_EDGE_ENABLE_OP03_PRODUCTION
    if (argc == 3 && std::string_view(argv[1]) == "--op03-config") {
        return sbk::edge::manager::run_op03_production(argv[2]);
    }
#endif
#ifdef SBK_EDGE_ENABLE_MX05_PRODUCTION
    if (argc == 3 && std::string_view(argv[1]) == "--mx05-config") {
        return sbk::edge::manager::run_mx05_production(argv[2]);
    }
#endif
    return sbk::edge::manager::production_wan::run_config_owner(argc, argv, false);
}
#endif
