#include "production_config_entry.hpp"
#include "config_branch_foreground.hpp"
#include "time_policy_development.hpp"

#include <sbk_edge/manager/config_backup_server.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>

#ifdef SBK_EDGE_ENABLE_OP03_FAULT_FIXTURE
#include <atomic>
#include "support/durable_test_support.hpp"
#endif

#include <cstdio>
#include <limits>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace sbk::edge::manager {
namespace {
namespace boot = development::branch_foreground;
namespace native = platform::linux;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

class BootstrapRead final : public OwnerAuthority, public AdmissionLease,
    public std::enable_shared_from_this<BootstrapRead> {
public:
    const AuthContext reader = boot::root_principal();
    bool valid() const noexcept override { return true; }
    std::optional<Authorization> authorize(const AuthContext& auth, const AuthorizationScope& scope) const override {
        if (auth.session != reader.session || scope.action != OwnerAction::read_view) { return {}; }
        return Authorization{std::string(id_text(reader.session)), storage::ChangeSource::service, shared_from_this()};
    }
};

bool binding_name(std::string_view value) {
    return !value.empty() && value.size() <= 32 && std::ranges::all_of(value, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

int run(const std::filesystem::path& file, const char*& phase) {
    boot::require(::geteuid() != 0 && ::getuid() == ::geteuid() && ::getgid() == ::getegid(), "op03_service_identity");
    boot::Clock clock;
    const auto now = clock.now();
    boot::require(now.has_value(), "op03_startup_clock");
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 30000, 5, {}};
    const auto contents = native::read_pinned_configuration({file.parent_path(), file.filename().string(), 0}, window);
    boot::require(contents.configuration != nullptr, "op03_startup_input");
    const auto settings = development::time_deployment::strict_json(contents.configuration->bytes());
    boot::require(settings.is_object() && settings.size() == 7 && settings.at("schema_version").is_number_unsigned() &&
        settings.at("schema_version") == 1, "op03_startup_schema");
    const auto board = parse_owner_id(settings.at("board_id").get<std::string>());
    const auto peer = boot::number<uid_t>(settings.at("web_uid"));
    const auto binding = settings.at("binding").get<std::string>();
    boot::require(board && peer > 0 && peer != ::geteuid() && peer != std::numeric_limits<uid_t>::max() &&
        binding_name(binding), "op03_startup_identity");
    const auto hardware_path = boot::path(settings.at("hardware_config"));
    const auto store_path = boot::path(settings.at("store"));
    const auto socket_path = boot::path(settings.at("socket"));
    boot::require(socket_path.parent_path() != store_path, "op03_store_socket_boundary");
    const auto hardware_input = native::read_pinned_configuration(
        {hardware_path.parent_path(), hardware_path.filename().string(), 0}, window);
    boot::require(hardware_input.configuration != nullptr, "op03_hardware_input");
    const auto hardware = config::HardwareConfigLoader{}.load_profile_text(hardware_input.configuration->bytes());
    boot::require(hardware.valid(), "op03_hardware_profile");
    phase = "store";
    auto opened = native::open_durable_files(store_path);
    boot::require(opened.ok(), "op03_open_store");
    native::ProcessSignalBridge signals;
    native::BoundedStdout output;
#ifdef SBK_EDGE_ENABLE_OP03_FAULT_FIXTURE
    std::atomic_bool fault_armed{};
    const auto marker = store_path.parent_path() / "op03-fixture-fault";
    if (std::filesystem::exists(marker)) {
        const auto fault = native::read_pinned_configuration({marker.parent_path(), marker.filename().string(), 0}, window);
        boot::require(fault.configuration != nullptr, "op03_fixture_fault_input");
        const std::string boundary(fault.configuration->bytes());
        boot::require(boundary == "document" || boundary == "binding-sync", "op03_fixture_fault_boundary");
        auto control = std::make_shared<file_test::FaultControl>();
        control->observe = [boundary, binding, &output, &fault_armed](auto method, auto path, bool after) {
            if (!after || !fault_armed.load()) { return; }
            const bool hit = boundary == "document"
                ? method == "write" && path.starts_with("staging/") && path.ends_with("site.json")
                : method == "sync" && path == "bindings";
            if (hit) {
                (void)output.write_line(nlohmann::json{{"event", "op03_fixture_boundary"}, {"boundary", boundary}, {"binding", binding}}.dump());
                for (;;) { ::pause(); }
            }
        };
        opened.files = std::make_unique<file_test::FaultFiles>(std::move(opened.files), std::move(control));
    }
#endif
    const auto reader = std::make_shared<BootstrapRead>();
    const auto authority = std::make_shared<ConfigBackupWebAuthority>(reader);
    OwnerOptions options;
    options.binding_id = binding;
    ConfigOwner owner(std::make_unique<storage::FileConfigStore>(std::move(opened.files)), hardware.profile,
        authority, std::make_shared<OwnerResources>(), std::move(options));
    boot::require(owner.start() == OwnerOutcome::accepted, "op03_owner_start");
    {
        const auto deadline = Clock::now() + 5s;
        ViewResult view;
        while (Clock::now() < deadline && !signals.cancellation().stop_requested()) {
            view = owner.acquire_view(reader->reader);
            if (view.lease || owner.diagnostics().worker_exited) { break; }
            std::this_thread::sleep_for(1ms);
        }
        boot::require(view.lease && view.lease.view().authoritative() &&
            view.lease.view().status().readiness == ConfigReadiness::ready &&
            view.lease.view().version() && view.lease.view().confirmed_version() &&
            !view.lease.view().network()->policy_v2, "op03_owner_not_authoritative");
    }
    phase = "socket";
#ifdef SBK_EDGE_ENABLE_OP03_FAULT_FIXTURE
    fault_armed.store(true);
#endif
    {
        ConfigBackupServer server({socket_path.string(), peer}, owner, authority, hardware.profile, *board);
        boot::require(output.write_line(R"({"event":"production_op03_listening"})"), "op03_startup_output");
        while (!signals.cancellation().stop_requested() && !owner.diagnostics().worker_exited) {
            signals.wait_until(Clock::now() + 250ms);
        }
    }
    owner.request_stop();
    const bool stopped = owner.wait_stopped(Clock::now() + 5s);
    const bool requested = signals.received_signal() != 0;
    return stopped && signals.finish() && requested ? 0 : 1;
}
}  // namespace

int run_op03_production(const char* config_path) {
    ::umask(0177);
    const char* phase = "config";
    try {
        return run(boot::path(std::string(config_path)), phase);
    } catch (...) {
        std::fprintf(stderr, "production OP03 failed at %s\n", phase);
        return 1;
    }
}
}  // namespace sbk::edge::manager
