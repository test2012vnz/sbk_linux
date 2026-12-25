#include <sbk_edge/update/confirmation_owner.hpp>
#include <sbk_edge/update/development/source_catalog.hpp>
#include <sbk_edge/update/development/installed_catalog.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include "catalog_main.hpp"
#include "lab_clock.hpp"
#include <sbk_edge/update/development/file_backend.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/platform/linux/confirmation_backend.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdio>
#include <poll.h>
#include <string>
#include <stdexcept>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::update;
using namespace sbk::edge::update::development;
using Json = nlohmann::json;
class LinuxClock final : public UpdateClock {
public:
    std::optional<ClockPair> now() const noexcept override {
        return sample_lab_clock([](clockid_t id, timespec* value) noexcept { return ::clock_gettime(id, value); });
    }
};
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    for (auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
Identity boot_identity() {
    const auto bytes = platform::read_regular_file("/proc/sys/kernel/random/boot_id", 64);
    if (!bytes.successful() || bytes.bytes.size() != 37 || bytes.bytes.back() != '\n') { throw std::runtime_error("boot_id"); }
    std::string compact;
    for (std::size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (bytes.bytes[i] != '-') { throw std::runtime_error("boot_id"); } }
        else { compact += bytes.bytes[i]; }
    }
    Identity out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
        const auto digit = [](char c) -> unsigned {
            if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
            if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); }
            throw std::runtime_error("boot_id");
        };
        out[i] = static_cast<std::uint8_t>(digit(compact[2*i]) * 16U + digit(compact[2*i+1]));
    }
    if (out == Identity{}) { throw std::runtime_error("boot_id"); } return out;
}
class Ids final : public UpdateOperationIds {
public:
    std::optional<Identity> next(const UpdateWindow& window) override {
        Identity out{}; std::size_t filled = 0;
        for (unsigned calls = 0; calls < 32 && filled < out.size(); ++calls) {
            if (!window.live()) { return {}; }
            const auto n = ::getrandom(out.data() + filled, out.size() - filled, GRND_NONBLOCK);
            if (n < 0) { if (errno == EINTR) { continue; } return {}; }
            if (!n) { return {}; } filled += static_cast<std::size_t>(n);
        }
        return filled == out.size() && out != Identity{} && window.live() ? std::optional{out} : std::nullopt;
    }
};
class LabBackend final : public UpdateBackend {
public:
    LabBackend(FileTrialBackend& inner, bool fault) : inner_(inner), fault_(fault) {}
    BackendObservation inspect(const UpdateWindow& w) override { return inner_.inspect(w); }
    BackendAction confirm(const TrialBinding& b, const Identity& id, const UpdateWindow& w) override {
        const auto result = inner_.confirm(b, id, w);
        if (fault_ && result == BackendAction::accepted) { ::_exit(86); } // Deliberate process fault AFTER durable model effect.
        return result;
    }
    BackendAction request_rollback(const TrialBinding& b, const Identity& id, const UpdateWindow& w) override { return inner_.request_rollback(b, id, w); }
private:
    FileTrialBackend& inner_; bool fault_;
};
std::unique_ptr<platform::DurableFiles> files(const char* root) {
    auto value = platform::linux::open_durable_files(root);
    if (!value.ok()) { throw std::runtime_error("update_lab_root"); } return std::move(value.files);
}
Json report(const ConfirmationReport& r) {
    const auto record = r.snapshot && r.snapshot->trial ? &*r.snapshot->trial : nullptr;
    return {{"event", "update_status"}, {"development_file_backend", true}, {"phase", static_cast<int>(r.phase)},
        {"reason", static_cast<int>(r.reason)}, {"health", static_cast<int>(r.health.decision)}, {"stable_ms", r.health.stable_ms},
        {"revision", r.snapshot ? r.snapshot->revision : 0}, {"journal_phase", record ? static_cast<int>(record->phase) : 0},
        {"operation", record ? hex(record->operation) : std::string(32, '0')}, {"confirm_calls", r.confirm_calls}, {"rollback_calls", r.rollback_calls}};
}
Json installed_report(const InstalledCatalogResult& captured, std::uint64_t sequence) {
    Json value{{"event", "update_installed_catalog"}, {"input_sequence", sequence}, {"ready", captured.assessment.has_value()},
        {"error", static_cast<int>(captured.error)}, {"detail", captured.detail}, {"source_native_error", static_cast<int>(captured.source_native_error)},
        {"source_stage", captured.source_stage}, {"target_decision", "unknown"},
        {"catalog_complete", false}, {"persisted_startup_verified", false}, {"install_authority", false}};
    if (!captured.assessment) { return value; }
    const auto& result = *captured.assessment;
    const auto& candidate = result.candidate->document();
    const auto& current = result.installed->current().release()->document();
    const auto& fallback = result.installed->fallback().release()->document();
    value["bootstrap_sha256"] = hex(result.bootstrap->sha256());
    value["releases"] = {{"candidate", candidate.manifest().release_id}, {"current", current.manifest().release_id}, {"fallback", fallback.manifest().release_id}};
    value["manifests"] = {{"candidate", hex(candidate.sha256())}, {"current", hex(current.sha256())}, {"fallback", hex(fallback.sha256())}};
    value["current_process_files_verified"] = true;
    value["startup_receipt_producer_verified"] = true;
    value["startup_files_match_receipts"] = true;
    value["control_and_retained_inventory"] = result.source.facts.config_storage_inventory;
    value["valid_until_ms"] = result.valid_until_ms;
    value["supervisor_sequence"] = std::to_string(result.source.supervisor->sequence());
    value["observed_abi"] = result.source.system->facts().abi;
    value["observed_libc"] = result.source.system->facts().libc;
    value["memtotal_kib"] = result.source.system->facts().memory.total_kib;
    value["storage_decision"] = static_cast<int>(result.readers.decision);
    value["storage_issues"] = Json::array();
    for (const auto& issue : result.readers.issues) {
        value["storage_issues"].push_back({{"reason", static_cast<int>(issue.reason)}, {"side", static_cast<int>(issue.side)},
            {"owner", issue.owner}, {"format", issue.format}});
    }
    value["startup_requirements"] = result.startup.size();
    value["basics"] = {{"abi", result.abi_matches}, {"libc", result.libc_matches}, {"memory", result.memory_meets_minimum},
        {"declarations", result.platform_declarations_match}, {"components", result.required_components_present},
        {"source_release", result.source_release_allowed}, {"fallback_release", result.fallback_release_allowed}, {"security_policy", result.security_policy_met}};
    if (!result.abi_matches || !result.libc_matches || !result.memory_meets_minimum || !result.platform_declarations_match ||
        !result.required_components_present || !result.source_release_allowed || !result.fallback_release_allowed ||
        !result.security_policy_met || result.readers.decision == StorageReaderDecision::incompatible) { value["target_decision"] = "incompatible"; }
    // No observed boot/layout/ISA/rootfs/counter proof yet. Positive basics never grant installation.
    return value;
}
int boot_confirmation_main(int argc, char** argv) {
    // This mode cannot own Root resources. Its inherited channel is supplied by
    // the privileged launcher; stdin is the separately trusted health source.
    if (argc < 4 || argc > 8 || ::geteuid() == 0 || ::getegid() == 0) { return 2; }
    bool enroll{}, budget_set{};
    ConfirmationOptions options;
    std::optional<Digest> fallback_source_plan;
    constexpr std::string_view budget_option = "--operation-budget-ms=";
    constexpr std::string_view fallback_option = "--fallback-source-plan=";
    for (int index = 4; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--enroll" && !enroll) { enroll = true; }
        else if (argument.starts_with(budget_option) && !budget_set) {
            const auto number = argument.substr(budget_option.size());
            const auto parsed_budget = std::from_chars(number.data(), number.data() + number.size(), options.operation_budget_ms);
            if (parsed_budget.ec != std::errc{} || parsed_budget.ptr != number.data() + number.size() ||
                options.operation_budget_ms < 10 || options.operation_budget_ms > 1000) { return 2; }
            budget_set = true;
        } else if (argument == "--require-full-confirm-window" && !options.require_full_confirm_window) {
            options.require_full_confirm_window = true;
        } else if (argument.starts_with(fallback_option) && !fallback_source_plan) {
            fallback_source_plan = decode_health_plan_digest(argument.substr(fallback_option.size()));
            if (!fallback_source_plan) { return 2; }
        } else { return 2; }
    }
    int descriptor{-1}; const std::string_view text(argv[2]);
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), descriptor);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || descriptor < 3) { return 2; }
    struct stat input_stat{};
    if (::fstat(STDIN_FILENO, &input_stat) || !S_ISFIFO(input_stat.st_mode)) { return 2; }
    platform::linux::ProcessSignalBridge signals; platform::linux::BoundedStdout output;
    LinuxClock clock; Ids ids;
    const auto current_window = [&] {
        const auto now = clock.now(); if (!now) { throw std::runtime_error("clock"); }
        return UpdateWindow{clock, *now, now->monotonic_ms + options.operation_budget_ms, 5, signals.cancellation()};
    };
    platform::linux::ConfirmationChannelBackend backend(descriptor, current_window());
    if (::close(descriptor)) { return 2; }
    const auto admitted = backend.inspect(current_window());
    if (!admitted.admitted || admitted.current_boot != backend.boot()) {
        std::fprintf(stderr, "boot confirmation admission failed: available=%d admitted=%d phase=%d\n",
            backend.available(), admitted.admitted, static_cast<int>(admitted.phase));
        return 4;
    }
    TrialJournal journal(files(argv[3]));
    ConfirmationOwner owner(journal, backend, clock, ids, options, signals.cancellation());
    ServiceHealthAdapter adapter(admitted.binding, admitted.policy, fallback_source_plan);
    const auto initial = enroll ? owner.enroll(true) : owner.resume();
    if (initial.phase != ConfirmationPhase::waiting_health && initial.phase != ConfirmationPhase::confirmed && initial.phase != ConfirmationPhase::not_applied) {
        std::fprintf(stderr, "boot confirmation journal failed: phase=%d reason=%d journal=%d available=%d\n",
            static_cast<int>(initial.phase), static_cast<int>(initial.reason), static_cast<int>(initial.journal_outcome), backend.available());
        return 4;
    }
    if (!output.write_line(Json{{"event", "update_ready"}, {"development_file_backend", false},
        {"development_confirmation_channel", true}, {"boot", hex(backend.boot())},
        {"storage_catalog_enabled", false}, {"install_authority", false}}.dump())) { return 5; }
    std::string input; input.reserve(16384); std::array<char, 4096> chunk{};
    Json previous; std::uint64_t sequence{};
    const auto publish = [&](bool force = false) {
        auto value = report(owner.report()); value["development_file_backend"] = false;
        value["development_confirmation_channel"] = true; value["install_authority"] = false;
        value["input_sequence"] = sequence;
        auto semantic = value; semantic.erase("stable_ms");
        if (!force && semantic == previous) { return true; }
        previous = std::move(semantic); return output.write_line(value.dump());
    };
    bool stopping{};
    while (!stopping && !signals.cancellation().stop_requested()) {
        signals.wait_until(std::chrono::steady_clock::now());
        if (signals.cancellation().stop_requested()) { break; }
        pollfd pipe{STDIN_FILENO, POLLIN, 0}; const auto ready = ::poll(&pipe, 1, 50);
        if (ready < 0 && errno != EINTR) { return 3; }
        if (ready > 0 && (pipe.revents & (POLLHUP | POLLERR | POLLNVAL))) { break; }
        if (ready > 0 && (pipe.revents & POLLIN)) {
            const auto count = ::read(STDIN_FILENO, chunk.data(), chunk.size());
            if (count < 0 && errno != EINTR && errno != EAGAIN) { return 3; }
            if (!count) { break; }
            for (std::ptrdiff_t i = 0; i < count; ++i) {
                const auto c = chunk[static_cast<std::size_t>(i)];
                if (c != '\n') { if (input.size() == 16384) { return 2; } input += c; continue; }
                if (sequence == UINT64_MAX) { return 2; } ++sequence;
                if (input == "quit") { stopping = true; input.clear(); break; }
                if (input == "status") { if (!publish(true)) { return 5; } }
                else {
                    if (owner.report().phase == ConfirmationPhase::needs_reconcile) { (void)owner.resume(); }
                    const auto now = clock.now(); if (!now) { return 4; }
                    const auto proof = adapter.capture(input, *now);
                    if (proof.proof) { (void)owner.observe(*proof.proof); } else { (void)owner.tick(); }
                    if (!publish(true)) { return 5; }
                }
                input.clear();
            }
        }
        signals.wait_until(std::chrono::steady_clock::now());
        if (!backend.available()) {
            if (!signals.cancellation().stop_requested()) { return 4; }
            return output.finish() && signals.finish() ? 0 : 5;
        }
        if (!stopping && !signals.cancellation().stop_requested()) { (void)owner.tick(); if (!publish()) { return 5; } }
    }
    return output.finish() && signals.finish() ? 0 : 5;
}
}
int main(int argc, char** argv) {
    ::umask(0177);
    try {
        if (argc >= 2 && std::string_view(argv[1]) == "--development-boot-confirmation") {
            try { return boot_confirmation_main(argc, argv); }
            catch (const std::exception& error) {
                std::fprintf(stderr, "boot confirmation startup failed: %s\n", error.what()); return 2;
            }
        }
        if (argc == 5 && std::string_view(argv[1]) == "--development-catalog") { return catalog_main(argv[2], argv[3], argv[4]); }
        if (argc == 5 && std::string_view(argv[1]) == "--development-catalog-archive") { return catalog_main(argv[2], argv[3], argv[4], true); }
        if (argc == 6 && std::string_view(argv[5]) == "--require-time-policy") {
            if (std::string_view(argv[1]) == "--development-catalog") { return catalog_main(argv[2], argv[3], argv[4], false, true); }
            if (std::string_view(argv[1]) == "--development-catalog-archive") { return catalog_main(argv[2], argv[3], argv[4], true, true); }
        }
        if (argc < 5 || argc > 11 || std::string_view(argv[1]) != "--development-file-backend") { return 2; }
        bool enroll = false, fault = false;
        const char* catalog_config = nullptr;
        const char* installed_bootstrap = nullptr;
        for (int i = 5; i < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--enroll" && !enroll) { enroll = true; }
            else if (flag == "--fault-after-effect" && !fault) { fault = true; }
            else if (flag == "--catalog-config" && !catalog_config && i + 1 < argc) { catalog_config = argv[++i]; }
            else if (flag == "--installed-bootstrap" && !installed_bootstrap && i + 1 < argc) { installed_bootstrap = argv[++i]; }
            else { return 2; }
        }
        platform::linux::ProcessSignalBridge signals;
        platform::linux::BoundedStdout output;
        const auto control = files(argv[2]); const auto bytes = control->read("admission.json", 4096);
        if (!bytes.ok()) { return 2; }
        const auto admitted = decode_lab_admission(bytes.bytes);
        const auto actual_boot = boot_identity(); LinuxClock clock; Ids ids;
        std::optional<ServiceContext> active;
        FileTrialBackend model(files(argv[4]), admitted, [&]() -> std::optional<LabPlatformContext> {
            if (!active) { return {}; } return LabPlatformContext{actual_boot, *active};
        });
        TrialJournal journal(files(argv[3])); LabBackend backend(model, fault);
        ConfirmationOwner owner(journal, backend, clock, ids, {}, signals.cancellation());
        ServiceHealthAdapter adapter(admitted.binding, admitted.policy);
        bool loaded = false;
        struct stat input_stat{};
        if (::fstat(STDIN_FILENO, &input_stat) || !S_ISFIFO(input_stat.st_mode)) { return 2; }
        auto current_window = [&] {
            const auto now = clock.now(); if (!now) { throw std::runtime_error("clock"); }
            return UpdateWindow{clock, *now, now->monotonic_ms + 500, admitted.policy.suspend_ms, signals.cancellation()};
        };
        std::unique_ptr<ManagerCatalogClient> catalog_client;
        std::unique_ptr<StorageSourceCollector> source_collector;
        std::unique_ptr<InstalledCatalog> installed_catalog;
        std::shared_ptr<const InstalledBootstrap> installed_trust;
        std::optional<StartupInventory> startup_inventory;
        if (catalog_config) {
            const auto input = platform::read_regular_file(catalog_config, 8192);
            if (!input.successful()) { return 2; }
            auto settings = parse_storage_catalog_settings(input.bytes); if (!settings) { return 2; }
            if (installed_bootstrap && settings->metadata.schema_version != 3) { return 2; }
            const auto hardware = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(settings->hardware);
            if (!hardware.valid() || hardware.profile->inventory().environment != domain::Environment::lab) { return 2; }
            ipc::ProfileHash digest{}; const auto& hash = hardware.profile->sha256();
            for (std::size_t i = 0; i < digest.size(); ++i) { digest[i] = static_cast<std::uint8_t>(std::stoul(hash.substr(i * 2, 2), nullptr, 16)); }
            catalog_client = std::make_unique<ManagerCatalogClient>(ipc::manager_config::ClientOptions{settings->endpoint,
                settings->keys / "catalog.secret", settings->keys / "catalog.public", settings->keys / "server.public", {}, {}}, digest,
                CatalogRequirements{true, true, true});
            const auto instance = ids.next(current_window()); if (!instance) { return 4; }
            source_collector = std::make_unique<StorageSourceCollector>(*catalog_client, journal, model, *control, admitted,
                *instance, actual_boot, std::move(settings->metadata), std::move(settings->startup));
        }
        if (installed_bootstrap) {
            if (!source_collector) { return 2; }
            auto loaded_bootstrap = load_installed_bootstrap(installed_bootstrap, current_window());
            if (!loaded_bootstrap.bootstrap) { return 2; }
            installed_trust = std::move(loaded_bootstrap.bootstrap);
            installed_catalog = std::make_unique<InstalledCatalog>(installed_trust, *source_collector);
        }
        Json ready_report{{"event", "update_ready"}, {"development_file_backend", true}, {"boot", hex(actual_boot)},
            {"storage_catalog_enabled", source_collector != nullptr}};
        if (installed_bootstrap) { ready_report["installed_catalog_enabled"] = true; }
        if (!output.write_line(ready_report.dump())) { return 5; }
        std::string input; input.reserve(16384); std::array<char, 4096> chunk{};
        Json previous; std::uint64_t input_sequence{};
        const auto publish = [&](bool force = false) {
            auto value = report(owner.report()); value["input_sequence"] = input_sequence;
            auto semantic = value; semantic.erase("stable_ms");
            if (!force && semantic == previous) { return true; }
            previous = std::move(semantic); return output.write_line(value.dump());
        };
        bool stopping = false;
        while (!stopping && !signals.cancellation().stop_requested()) {
            signals.wait_until(std::chrono::steady_clock::now());
            if (signals.cancellation().stop_requested()) { break; }
            pollfd pipe{STDIN_FILENO, POLLIN, 0}; const auto ready = ::poll(&pipe, 1, 50);
            if (ready < 0 && errno != EINTR) { return 3; }
            if (ready > 0 && (pipe.revents & (POLLHUP | POLLERR | POLLNVAL))) { break; }
            if (ready > 0 && (pipe.revents & (POLLIN | POLLHUP | POLLERR))) {
                const auto size = ::read(STDIN_FILENO, chunk.data(), chunk.size());
                if (size < 0) { if (errno != EINTR && errno != EAGAIN) { return 3; } }
                else if (!size) { break; } // A closed health source never reuses old health to confirm.
                else {
                    for (std::ptrdiff_t i = 0; i < size; ++i) {
                        const auto c = chunk[static_cast<std::size_t>(i)];
                        if (c != '\n') { if (input.size() == 16384) { return 2; } input += c; continue; }
                        if (input_sequence == UINT64_MAX) { return 2; } ++input_sequence;
                        if (input == "quit") { stopping = true; input.clear(); break; }
                        if (input == "status") { if (!publish(true)) { return 5; } }
                        else if (input.starts_with("installed-catalog")) {
                            InstalledCatalogResult captured;
                            const auto identity = parse_installed_request(input);
                            if (!identity) { captured.error = InstalledCatalogError::invalid_request; }
                            else if (!installed_catalog) { captured.error = InstalledCatalogError::bootstrap; }
                            else {
                                const auto phase = owner.report().phase;
                                if (phase != ConfirmationPhase::idle && phase != ConfirmationPhase::confirmed && phase != ConfirmationPhase::rolled_back) { captured.error = InstalledCatalogError::busy; }
                                else {
                                    const auto now = clock.now(); if (!now) { return 3; }
                                    captured = installed_catalog->assess(*identity, UpdateWindow{clock, *now, now->monotonic_ms + installed_trust->settings().prepare_timeout_ms,
                                        admitted.policy.suspend_ms, signals.cancellation()});
                                }
                            }
                            signals.wait_until(std::chrono::steady_clock::now());
                            if (signals.cancellation().stop_requested()) { stopping = true; break; }
                            if (!output.write_line(installed_report(captured, input_sequence).dump())) { return 5; }
                        }
                        else if (input == "manager-catalog") {
                            const auto captured = catalog_client ? catalog_client->capture(std::chrono::steady_clock::now() + std::chrono::milliseconds(500), signals.cancellation()) : CatalogReadResult{};
                            signals.wait_until(std::chrono::steady_clock::now());
                            if (signals.cancellation().stop_requested()) { stopping = true; break; }
                            auto value = manager_catalog_report(captured, input_sequence, CatalogRequirements{true, true, true});
                            value["event"] = "update_manager_catalog";
                            if (!output.write_line(value.dump())) { return 5; }
                        }
                        else if (input == "storage-catalog") {
                            const auto captured = source_collector && startup_inventory ? source_collector->capture(*startup_inventory, current_window()) : StorageSourceResult{};
                            signals.wait_until(std::chrono::steady_clock::now());
                            if (signals.cancellation().stop_requested()) { stopping = true; break; }
                            Json value{{"event", "update_source_catalog"}, {"input_sequence", input_sequence}, {"ready", captured.capture.has_value()},
                                {"error", static_cast<int>(captured.error)}, {"manager_failure", catalog_failure_name(captured.manager_failure)}, {"catalog_complete", false}, {"install_authority", false},
                                {"control_and_retained_inventory", false}, {"persisted_startup_verified", false}};
                            if (captured.capture) {
                                const auto& source = *captured.capture;
                                value["control_and_retained_inventory"] = source.facts.config_storage_inventory;
                                if (source.system && source.persisted_startup) {
                                    const auto& facts = source.system->facts();
                                    value["startup_files_match_receipts"] = true;
                                    value["linux_system"] = {{"boot", hex(facts.boot)}, {"kernel_release", facts.kernel_release}, {"kernel_machine", facts.kernel_machine},
                                        {"elf_machine", facts.elf_machine}, {"abi", facts.abi}, {"libc", facts.libc}, {"memtotal_kib", facts.memory.total_kib},
                                        {"time_namespace_device", facts.time_namespace_device}, {"time_namespace_inode", facts.time_namespace_inode},
                                        {"mount_namespace_device", facts.mount_namespace_device}, {"mount_namespace_inode", facts.mount_namespace_inode}};
                                    if (facts.memory.available_kib) { value["linux_system"]["memavailable_kib"] = *facts.memory.available_kib; }
                                }
                                if (source.supervisor) {
                                    value["startup_receipt_producer_verified"] = true;
                                    value["supervisor_pid"] = source.supervisor->publisher().pid;
                                    value["supervisor_birth"] = std::to_string(source.supervisor->publisher().start_ticks);
                                    value["supervisor_sequence"] = std::to_string(source.supervisor->sequence());
                                    value["supervised_processes"] = Json::array();
                                    for (const auto& process : source.supervisor->processes()) {
                                        const auto& image = process.image;
                                        Json encoded_image{{"device", std::to_string(image.device)}, {"inode", std::to_string(image.inode)},
                                            {"bytes", std::to_string(image.bytes)}, {"uid", image.uid}, {"gid", image.gid}, {"mode", image.mode}, {"links", image.links},
                                            {"modified", Json::array({std::to_string(image.modified_seconds), image.modified_nanoseconds})},
                                            {"changed", Json::array({std::to_string(image.changed_seconds), image.changed_nanoseconds})}};
                                        value["supervised_processes"].push_back({{"component", process.component}, {"pid", process.birth.pid}, {"birth", std::to_string(process.birth.start_ticks)},
                                            {"uid", process.uid}, {"gid", process.gid}, {"image", std::move(encoded_image)}});
                                    }
                                    value["linux_system"]["pid_namespace_device"] = source.system->facts().pid_namespace_device;
                                    value["linux_system"]["pid_namespace_inode"] = source.system->facts().pid_namespace_inode;
                                }
                                const auto remote = manager_catalog_report(CatalogReadResult{source.manager, CatalogReadFailure::none}, input_sequence, {true, true, true});
                                value["config_inventories"] = remote.at("owners"); value["time_inventory"] = remote.at("time_policy");
                                value["updater_instance"] = hex(source.updater); value["sequence"] = source.sequence;
                                value["boot"] = hex(source.boot); value["supervisor"] = hex(source.startup.supervisor);
                                value["manager_instance"] = hex(source.manager.manager);
                                value["captured_ms"] = source.captured_ms; value["valid_until_ms"] = source.valid_until_ms;
                                value["journal_sha256"] = hex(source.journal.record_sha256); value["backend_sha256"] = hex(source.backend.record_sha256);
                                value["admission_sha256"] = hex(source.admission_raw_sha256);
                                value["updater_config_sha256"] = source.updater_configuration.sha256;
                                value["startup_sources"] = Json::array();
                                for (const auto& item : source.startup.services) {
                                    value["startup_sources"].push_back({{"component", item.component}, {"pid", item.pid},
                                        {"schema_id", item.metadata.schema_id}, {"version", item.metadata.schema_version}, {"sha256", item.metadata.sha256}});
                                }
                                value["owners"] = Json::array(); value["startup"] = Json::array();
                                for (const auto& owner : source.facts.owners) {
                                    Json encoded{{"owner", owner.owner}, {"component", owner.component}, {"schema_id", owner.schema_id}, {"schema", owner.schema}, {"formats", Json::array()}};
                                    for (const auto& format : owner.formats) {
                                        Json row{{"id", format.id}};
                                        if (format.known_absent) { row["present"] = false; }
                                        else if (format.observed_range) { row["present"] = true; row["minimum"] = format.observed_range->minimum; row["maximum"] = format.observed_range->maximum; }
                                        else { row["version"] = format.version; }
                                        encoded["formats"].push_back(std::move(row));
                                    }
                                    value["owners"].push_back(std::move(encoded));
                                }
                                for (const auto& item : source.facts.startup) { value["startup"].push_back({{"component", item.component}, {"schema_id", item.schema_id}, {"version", item.version}}); }
                            }
                            if (!output.write_line(value.dump())) { return 5; }
                        }
                        else if (input == "storage-status") {
                            const auto expected = journal.current();
                            const auto inspected = expected ? journal.inspect(*expected, current_window()) : TrialJournalInspection{};
                            Json value{{"event", "update_storage"}, {"input_sequence", input_sequence}, {"boot", hex(actual_boot)},
                                {"ready", inspected.observation.has_value()}, {"outcome", static_cast<int>(inspected.outcome)},
                                {"file_error", static_cast<int>(inspected.file_error)}, {"catalog_complete", false}, {"install_authority", false}};
                            if (inspected.observation) {
                                const auto& observed = *inspected.observation;
                                value["format"] = "sbk.edge.ota-trial"; value["format_version"] = observed.format_version;
                                value["revision"] = observed.snapshot->revision; value["record_sha256"] = hex(observed.record_sha256);
                                value["sampled_ms"] = observed.sampled.monotonic_ms; value["boottime_ms"] = observed.sampled.boottime_ms;
                                value["valid_until_ms"] = observed.valid_until_ms;
                            }
                            if (!output.write_line(value.dump())) { return 5; }
                        }
                        else if (input == "rollback") { (void)owner.request_rollback(); if (!publish(true)) { return 5; } }
                        else if (input == "complete-rollback") { (void)model.complete_rollback(current_window()); (void)owner.resume(); if (!publish(true)) { return 5; } }
                        else {
                            startup_inventory = source_collector ? parse_startup_inventory(input) : std::nullopt;
                            active = startup_inventory ? std::optional(startup_inventory->context) : service_context(input);
                            if (!loaded && active && model.open(current_window(), enroll)) {
                                (void)(enroll ? owner.enroll(true) : owner.resume()); loaded = true;
                            } else if (loaded && owner.report().phase == ConfirmationPhase::needs_reconcile) { (void)owner.resume(); }
                            const auto now = clock.now(); if (!now) { return 4; }
                            const auto projection = adapter.capture(input, *now);
                            if (projection.proof) { (void)owner.observe(*projection.proof); } else { (void)owner.tick(); }
                            if (!publish(true)) { return 5; }
                        }
                        input.clear();
                    }
                }
            }
            signals.wait_until(std::chrono::steady_clock::now());
            if (!stopping && !signals.cancellation().stop_requested()) { (void)owner.tick(); if (!publish()) { return 5; } }
        }
        return output.finish() && signals.finish() ? 0 : 5;
    } catch (const std::exception&) { return 2; }
}
